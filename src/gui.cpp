// language: C++, file: gui.cpp, target: Windows 11 x64
// Custom-drawn window: one accent, four surfaces, no common controls. Every
// widget is a rectangle this file paints and hit-tests, so the look stays
// consistent across Windows versions.
#include "gui.h"
#include "inject.h"
#include "theme.h"

#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <dwmapi.h>

#include <algorithm>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comdlg32.lib")

namespace
{
    constexpr wchar_t k_window_class[] = L"suger.loader.window";
    constexpr wchar_t k_window_title[] = L"suger loader";
    constexpr UINT k_msg_log = WM_APP + 11;
    constexpr UINT k_msg_done = WM_APP + 12;

    enum hit_id : int
    {
        hit_none = 0,
        hit_search,
        hit_refresh,
        hit_filter,
        hit_list,
        hit_path,
        hit_browse,
        hit_mode_manual,
        hit_mode_lib,
        hit_wipe,
        hit_tls,
        hit_inject,
        hit_elevate,
        hit_pin
    };

    struct log_line
    {
        std::wstring clock;
        log_level level = log_level::info;
        std::wstring text;
    };

    struct state
    {
        HWND hwnd = nullptr;
        std::vector<process_row> all;
        std::vector<int> view;
        DWORD sel_pid = 0;
        int list_scroll = 0;
        int log_scroll = 0;
        std::wstring search;
        std::wstring dll;
        int focus = 0;  // 0 none, 1 search, 2 payload path
        int hover = hit_none;
        int pressed = hit_none;
        bool mode_manual = true;
        bool wipe_headers = true;
        bool run_tls = true;
        bool injecting = false;
        bool admin = false;
        bool follow = true;
        bool windowed_only = true;
        int dpi = 96;
        std::vector<log_line> log;
        std::thread worker;
        std::wstring inject_name; // process the running injection was aimed at
        // process name (lowercased) -> dll path, remembered between sessions
        std::map<std::wstring, std::wstring> bindings;
    };

    state g;

    HFONT f_title = nullptr;
    HFONT f_body = nullptr;
    HFONT f_small = nullptr;
    HFONT f_mono = nullptr;
    HFONT f_button = nullptr;

    int S(int value) { return MulDiv(value, g.dpi, 96); }

    struct layout
    {
        RECT header{};
        RECT search{};
        RECT refresh{};
        RECT filter{};
        RECT list{};
        RECT path{};
        RECT browse{};
        RECT seg{};
        RECT wipe{};
        RECT tls{};
        RECT inject{};
        RECT elevate{};
        RECT pin{};
        RECT log{};
        RECT footer{};
        RECT right{};
    };

    // ---------------------------------------------------------------- drawing

    void fill(HDC dc, RECT r, COLORREF colour)
    {
        HBRUSH brush = CreateSolidBrush(colour);
        FillRect(dc, &r, brush);
        DeleteObject(brush);
    }

    void box(HDC dc, RECT r, COLORREF fill_colour, COLORREF border_colour, int radius)
    {
        HBRUSH brush = CreateSolidBrush(fill_colour);
        HPEN pen = CreatePen(PS_SOLID, 1, border_colour);
        HGDIOBJ old_brush = SelectObject(dc, brush);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        if (radius > 0)
            RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
        else
            Rectangle(dc, r.left, r.top, r.right, r.bottom);
        SelectObject(dc, old_brush);
        SelectObject(dc, old_pen);
        DeleteObject(brush);
        DeleteObject(pen);
    }

    void hline(HDC dc, int x1, int y, int x2, COLORREF colour)
    {
        RECT r{x1, y, x2, y + 1};
        fill(dc, r, colour);
    }

    void vline(HDC dc, int x, int y1, int y2, COLORREF colour)
    {
        RECT r{x, y1, x + 1, y2};
        fill(dc, r, colour);
    }

    void text_at(HDC dc, HFONT font, const std::wstring& s, RECT r, COLORREF colour, UINT flags)
    {
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, colour);
        HGDIOBJ old = SelectObject(dc, font);
        DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, flags | DT_NOPREFIX);
        SelectObject(dc, old);
    }

    int text_width(HDC dc, HFONT font, const std::wstring& s)
    {
        HGDIOBJ old = SelectObject(dc, font);
        SIZE size{};
        GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &size);
        SelectObject(dc, old);
        return size.cx;
    }

    void caption(HDC dc, const std::wstring& s, int x, int y)
    {
        RECT r{x, y, x + 400, y + S(14)};
        text_at(dc, f_small, s, r, theme::text_faint, DT_LEFT | DT_SINGLELINE);
    }

    HFONT make_font(int px, int weight, const wchar_t* face)
    {
        LOGFONTW lf{};
        lf.lfHeight = -S(px);
        lf.lfWeight = weight;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        lf.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
        lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);
        return CreateFontIndirectW(&lf);
    }

    void release_fonts()
    {
        for (HFONT* f : {&f_title, &f_body, &f_small, &f_mono, &f_button})
        {
            if (*f)
                DeleteObject(*f);
            *f = nullptr;
        }
    }

    void build_fonts()
    {
        release_fonts();
        f_title = make_font(19, FW_SEMIBOLD, L"Segoe UI");
        f_body = make_font(13, FW_NORMAL, L"Segoe UI");
        f_small = make_font(10, FW_NORMAL, L"Segoe UI");
        f_mono = make_font(11, FW_NORMAL, L"Consolas");
        f_button = make_font(12, FW_SEMIBOLD, L"Segoe UI");
    }

    // ----------------------------------------------------------------- layout

    layout compute_layout(HWND hwnd)
    {
        RECT client{};
        GetClientRect(hwnd, &client);

        const int width = client.right;
        const int height = client.bottom;
        const int pad = S(20);
        const int header_h = S(58);
        const int footer_h = S(60);
        const int log_h = S(112);
        const int input_h = S(32);
        const int right_w = S(318);

        // RECT carries left/top/right/bottom; every widget is described by
        // origin and size, so build it in one place.
        auto rect = [](int x, int y, int w, int h)
        {
            RECT r{x, y, x + w, y + h};
            return r;
        };

        layout L;
        L.header = rect(0, 0, width, header_h);
        L.footer = rect(0, height - footer_h, width, footer_h);

        const int top = header_h + S(16);
        const int left_w = (std::max)(S(300), width - pad * 2 - right_w - S(18));

        L.search = rect(pad, top + S(20), left_w - S(76) - S(8) - S(92), input_h);
        L.filter = rect(pad + left_w - S(76) - S(8) - S(92) + S(8), top + S(20), S(92), input_h);
        L.refresh = rect(pad + left_w - S(68), top + S(20), S(68), input_h);

        L.log = rect(pad, height - footer_h - S(14) - log_h, width - pad * 2, log_h);

        const int list_top = top + S(20) + input_h + S(10);
        const int list_bottom = L.log.top - S(12);
        L.list = rect(pad, list_top, left_w, (std::max)(S(80), list_bottom - list_top));

        const int rx = width - pad - right_w;
        L.right = rect(rx, top, right_w, L.log.top - S(12) - top);

        L.path = rect(rx, top + S(20), right_w - S(44), input_h);
        L.browse = rect(rx + right_w - S(36), top + S(20), S(36), input_h);
        L.seg = rect(rx, L.path.bottom + S(22), right_w, input_h);
        L.wipe = rect(rx, L.seg.bottom + S(16), right_w, S(22));
        L.tls = rect(rx, L.wipe.bottom + S(8), right_w, S(22));

        // Sits beside the TARGET caption, right-aligned with the panel.
        L.pin = rect(rx + right_w - S(84), L.tls.bottom + S(18) + S(44) + S(15), S(84), S(20));

        L.inject = rect(width - pad - S(150), height - footer_h + (footer_h - S(38)) / 2, S(150),
                        S(38));
        L.elevate = rect(L.inject.left - S(16) - S(88),
                         height - footer_h + (footer_h - S(22)) / 2, S(88), S(22));

        return L;
    }

    int hit_test(const layout& L, POINT p)
    {
        auto inside = [&](const RECT& r)
        { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; };

        if (inside(L.inject))
            return hit_inject;
        if (!g.admin && inside(L.elevate))
            return hit_elevate;
        if (inside(L.pin))
            return hit_pin;
        if (inside(L.search))
            return hit_search;
        if (inside(L.refresh))
            return hit_refresh;
        if (inside(L.filter))
            return hit_filter;
        if (inside(L.browse))
            return hit_browse;
        if (inside(L.path))
            return hit_path;
        if (inside(L.list))
            return hit_list;
        if (inside(L.seg))
            return p.x < L.seg.left + (L.seg.right - L.seg.left) / 2 ? hit_mode_manual
                                                                   : hit_mode_lib;
        if (inside(L.wipe))
            return hit_wipe;
        if (inside(L.tls))
            return hit_tls;
        return hit_none;
    }

    // ------------------------------------------------------------------ state

    int selected_index()
    {
        if (g.sel_pid == 0)
            return -1;
        for (size_t i = 0; i < g.all.size(); ++i)
            if (g.all[i].pid == g.sel_pid)
                return static_cast<int>(i);
        return -1;
    }

    void rebuild_view()
    {
        g.view.clear();
        const std::wstring query = lower_w(g.search);
        for (size_t i = 0; i < g.all.size(); ++i)
        {
            const process_row& row = g.all[i];
            if (g.windowed_only && !row.has_window)
                continue;
            if (query.empty())
            {
                g.view.push_back(static_cast<int>(i));
                continue;
            }
            if (lower_w(row.name).find(query) != std::wstring::npos)
            {
                g.view.push_back(static_cast<int>(i));
                continue;
            }
            if (std::to_wstring(row.pid).find(g.search) != std::wstring::npos)
                g.view.push_back(static_cast<int>(i));
        }

        const int rows = (std::max)(1, (int)g.view.size());
        const int max_scroll = (std::max)(0, rows - 1);
        if (g.list_scroll > max_scroll)
            g.list_scroll = max_scroll;
        if (g.list_scroll < 0)
            g.list_scroll = 0;
    }

    std::wstring clock_text()
    {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t buffer[16]{};
        swprintf_s(buffer, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
        return buffer;
    }

    // ------------------------------------------------------------- bindings

    std::wstring bindings_file()
    {
        wchar_t appdata[MAX_PATH * 2]{};
        if (!GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH * 2))
            return path::join(path::exe_dir(), L"templates.ini");

        const std::wstring dir = path::join(appdata, L"suger-loader");
        CreateDirectoryW(dir.c_str(), nullptr);
        return path::join(dir, L"templates.ini");
    }

    void load_bindings()
    {
        g.bindings.clear();
        const std::wstring file = bindings_file();

        std::vector<wchar_t> buffer(32768);
        const DWORD used = GetPrivateProfileSectionW(L"bindings", buffer.data(),
                                                     static_cast<DWORD>(buffer.size()), file.c_str());
        if (!used)
            return;

        for (const wchar_t* p = buffer.data(); *p; p += wcslen(p) + 1)
        {
            const std::wstring entry = p;
            const size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0)
                continue;
            g.bindings[lower_w(entry.substr(0, eq))] = entry.substr(eq + 1);
        }
    }

    const std::wstring* binding_for(const std::wstring& process_name)
    {
        auto it = g.bindings.find(lower_w(process_name));
        return it == g.bindings.end() ? nullptr : &it->second;
    }

    // Paths arrive relative from argv and absolute from the store; compare the
    // resolved forms so "payload.dll" and its full path read as the same module.
    bool same_module(const std::wstring& a, const std::wstring& b)
    {
        if (a.empty() || b.empty())
            return false;
        return _wcsicmp(path::absolute(a).c_str(), path::absolute(b).c_str()) == 0;
    }

    void write_binding(const std::wstring& process_name, const std::wstring& dll)
    {
        if (process_name.empty())
            return;

        // Store an absolute path: the binding has to resolve from any working
        // directory on the next launch, not just the one it was recorded in.
        const std::wstring value = dll.empty() ? std::wstring() : path::absolute(dll);

        const std::wstring file = bindings_file();
        if (value.empty())
        {
            g.bindings.erase(lower_w(process_name));
            WritePrivateProfileStringW(L"bindings", process_name.c_str(), nullptr, file.c_str());
            return;
        }

        g.bindings[lower_w(process_name)] = value;
        WritePrivateProfileStringW(L"bindings", process_name.c_str(), value.c_str(), file.c_str());
    }

    void append_log(log_level level, const std::wstring& text, bool post = false)
    {
        log_line line;
        line.clock = clock_text();
        line.level = level;
        line.text = text;
        g.log.push_back(std::move(line));
        if (g.log.size() > 600)
            g.log.erase(g.log.begin(), g.log.begin() + 200);
        if (g.follow)
            g.log_scroll = 0;
        if (post && g.hwnd)
            InvalidateRect(g.hwnd, nullptr, FALSE);
    }

    struct payload_info
    {
        std::wstring path;
        std::wstring error;
        std::wstring name;
        std::wstring summary;
        size_t bytes = 0;
        bool ok = false;
    };

    // Header validation is a file read, and the path field is edited one
    // character at a time. Key the cache on path plus file stamp so a repaint
    // never touches the disk twice for the same file, and a half-typed path
    // that does not exist costs one failed CreateFile, nothing more.
    const payload_info& payload()
    {
        static payload_info cache;
        static FILETIME cached_stamp{};

        FILETIME stamp{};
        bool have_file = false;
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!g.dll.empty() && GetFileAttributesExW(g.dll.c_str(), GetFileExInfoStandard, &info))
        {
            stamp = info.ftLastWriteTime;
            have_file = true;
        }

        if (cache.path == g.dll)
        {
            const bool stamp_same = !have_file || CompareFileTime(&cached_stamp, &stamp) == 0;
            if (stamp_same)
                return cache;
        }

        cache = payload_info{};
        cache.path = g.dll;
        if (g.dll.empty())
            return cache;

        if (!have_file)
            cache.error = L"file not found: " + g.dll;
        else
            cache.ok = engine::inspect(g.dll, cache.error, cache.name, cache.bytes, cache.summary);

        cached_stamp = stamp;
        return cache;
    }

    void set_payload(const std::wstring& path, bool announce)
    {
        g.dll = path;
        if (path.empty())
            return;

        const payload_info& info = payload();
        if (!announce)
            return;

        if (info.ok)
            append_log(log_level::ok, L"payload accepted: " + info.name + L"  " + info.summary);
        else
            append_log(log_level::err, info.error);
    }

    void refresh_processes(bool announce)
    {
        std::vector<process_row> rows;
        if (!engine::enumerate(rows))
        {
            append_log(log_level::err, L"process enumeration failed - try running elevated");
            return;
        }
        const size_t before = g.all.size();
        g.all = std::move(rows);
        rebuild_view();
        if (announce)
        {
            append_log(log_level::info, std::to_wstring(g.all.size()) + L" processes" +
                                            (before ? L"" : L""));
        }

        // Drop a selection that exited between refreshes.
        if (g.sel_pid && selected_index() < 0)
            g.sel_pid = 0;
    }

    std::wstring selected_name()
    {
        int idx = selected_index();
        return idx < 0 ? std::wstring() : g.all[idx].name;
    }

    // ---------------------------------------------------------------- threads

    void start_injection()
    {
        if (g.injecting)
            return;

        const int idx = selected_index();
        if (idx < 0)
        {
            append_log(log_level::err, L"no target process selected");
            return;
        }
        if (g.dll.empty())
        {
            append_log(log_level::err, L"no payload dll selected");
            return;
        }

        const payload_info& info = payload();
        if (!info.ok)
        {
            append_log(log_level::err, info.error);
            return;
        }

        if (g.worker.joinable())
            g.worker.join();

        inject_options opt;
        opt.pid = g.all[idx].pid;
        opt.dll_path = g.dll;
        opt.manual = g.mode_manual;
        opt.wipe_headers = g.wipe_headers;
        opt.run_tls = g.run_tls;

        append_log(log_level::info, L"injecting " + info.name + L" into " + g.all[idx].name + L" (" +
                                        std::to_wstring(opt.pid) + L")");
        g.injecting = true;
        g.follow = true;
        g.inject_name = g.all[idx].name;

        HWND hwnd = g.hwnd;
        g.worker = std::thread([hwnd, opt]
        {
            bool ok = engine::run(opt, [hwnd](log_level level, const std::wstring& text)
            {
                PostMessageW(hwnd, k_msg_log, static_cast<WPARAM>(level),
                             reinterpret_cast<LPARAM>(new std::wstring(text)));
            });
            PostMessageW(hwnd, k_msg_done, ok ? 1 : 0, 0);
        });
    }

    // ------------------------------------------------------------------ paint

    void paint_header(HDC dc, const layout& L)
    {
        // Identity mark: one accent block, then the wordmark.
        RECT mark{S(20), (L.header.bottom - S(12)) / 2, S(20) + S(12),
                  (L.header.bottom - S(12)) / 2 + S(12)};
        box(dc, mark, theme::accent, theme::accent, S(3));

        RECT wordmark = L.header;
        wordmark.left = mark.right + S(12);
        wordmark.right = wordmark.left + S(240);
        text_at(dc, f_title, L"SUGER", wordmark, theme::text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT second = wordmark;
        second.left += text_width(dc, f_title, L"SUGER") + S(8);
        text_at(dc, f_title, L"LOADER", second, theme::text_faint,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        std::wstring right = L"UNIVERSAL  \u00B7  X64";
        RECT rr = L.header;
        rr.right = L.header.right - S(20);
        rr.left = rr.right - S(200);
        text_at(dc, f_small, right, rr, theme::text_faint,
                DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        hline(dc, 0, L.header.bottom - 1, L.header.right, theme::line);
    }

    void paint_process_panel(HDC dc, const layout& L)
    {
        caption(dc, L"PROCESS", L.search.left, L.search.top - S(18));

        const bool search_focus = g.focus == 1;
        box(dc, L.search, theme::surface, search_focus ? theme::accent : theme::line, S(6));

        const int padding = S(10);
        RECT text_rect = L.search;
        text_rect.left += padding;
        text_rect.right -= padding;

        if (g.search.empty())
        {
            text_at(dc, f_body, L"filter by name or pid", text_rect, theme::text_faint,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        else
        {
            text_at(dc, f_body, g.search, text_rect, theme::text,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        if (search_focus)
        {
            const int caret_x = L.search.left + padding +
                                text_width(dc, f_body, g.search);
            if (caret_x < L.search.right - S(4))
                fill(dc, RECT{caret_x + 1, L.search.top + S(8), caret_x + 2,
                              L.search.bottom - S(8)},
                     theme::accent);
        }

        const bool refresh_hover = g.hover == hit_refresh;
        box(dc, L.refresh, refresh_hover ? theme::surface_hover : theme::surface, theme::line,
            S(6));
        RECT rt = L.refresh;
        text_at(dc, f_small, L"REFRESH", rt,
                refresh_hover ? theme::text : theme::text_dim,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // On-screen filter: accent border and text when it is holding.
        const bool filter_hover = g.hover == hit_filter;
        box(dc, L.filter,
            g.windowed_only ? theme::accent_soft
                            : (filter_hover ? theme::surface_hover : theme::surface),
            g.windowed_only ? theme::accent_deep : theme::line, S(6));
        text_at(dc, f_small, g.windowed_only ? L"WINDOWED" : L"ALL", L.filter,
                g.windowed_only ? theme::text : (filter_hover ? theme::text : theme::text_dim),
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        box(dc, L.list, theme::surface, theme::line, S(6));

        RECT inner = L.list;
        inner.left += 1;
        inner.right -= 1;
        inner.top += 1;
        inner.bottom -= 1;

        const int row_h = S(34);
        const int visible = (inner.bottom - inner.top) / row_h;
        const int max_scroll = (std::max)(0, static_cast<int>(g.view.size()) - visible);
        if (g.list_scroll > max_scroll)
            g.list_scroll = max_scroll;

        POINT cursor{};
        GetCursorPos(&cursor);
        ScreenToClient(g.hwnd, &cursor);
        const bool cursor_in_list = cursor.x >= L.list.left && cursor.x < L.list.right &&
                                    cursor.y >= L.list.top && cursor.y < L.list.bottom;

        if (g.view.empty())
        {
            RECT empty = inner;
            text_at(dc, f_body,
                    g.windowed_only ? L"no windowed process matches - switch to ALL"
                                    : L"no matching process",
                    empty, theme::text_faint, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }

        HRGN clip = CreateRectRgn(inner.left, inner.top, inner.right, inner.bottom);
        SelectClipRgn(dc, clip);

        const int start = g.list_scroll;
        const int end = (std::min)(static_cast<int>(g.view.size()), start + visible + 1);
        for (int i = start; i < end; ++i)
        {
            const process_row& row = g.all[g.view[i]];
            RECT item{inner.left, inner.top + (i - start) * row_h, inner.right,
                      inner.top + (i - start) * row_h + row_h};

            const bool selected = row.pid == g.sel_pid;
            const bool hovered = cursor_in_list && cursor.y >= item.top && cursor.y < item.bottom;

            if (selected)
                fill(dc, item, theme::accent_soft);
            else if (hovered)
                fill(dc, item, theme::surface_hover);

            if (selected)
                fill(dc, RECT{item.left, item.top + S(6), item.left + S(2), item.bottom - S(6)},
                     theme::accent);

            RECT name_rect = item;
            name_rect.left += S(12);
            name_rect.right = item.right - S(96);
            text_at(dc, f_body, row.name, name_rect,
                    selected ? theme::text : (row.x64 ? theme::text : theme::text_dim),
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            if (!row.x64)
            {
                RECT tag = item;
                tag.right -= S(88);
                tag.left = tag.right - S(34);
                text_at(dc, f_small, L"x86", tag, theme::warn,
                        DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }

            // A bound process carries a dot: one click loads its payload.
            if (binding_for(row.name))
            {
                const int dot = S(5);
                const int cy = (item.top + item.bottom) / 2;
                fill(dc, RECT{item.right - S(100), cy - dot / 2, item.right - S(100) + dot,
                              cy - dot / 2 + dot},
                     selected ? theme::accent : theme::accent_deep);
            }

            RECT pid_rect = item;
            pid_rect.right -= S(12);
            pid_rect.left = pid_rect.right - S(80);
            text_at(dc, f_mono, std::to_wstring(row.pid), pid_rect,
                    selected ? theme::text_dim : theme::text_faint,
                    DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

            if (i + 1 < end)
                hline(dc, item.left + S(12), item.bottom - 1, item.right - S(12),
                      theme::line_soft);
        }

        SelectClipRgn(dc, nullptr);
        DeleteObject(clip);

        if (max_scroll > 0)
        {
            const int track_top = inner.top + S(6);
            const int track_bottom = inner.bottom - S(6);
            const int track_h = track_bottom - track_top;
            const int thumb_h = (std::max)(S(24), track_h * visible /
                                                       static_cast<int>(g.view.size()));
            const int span = track_h - thumb_h;
            const int pos = max_scroll > 0 ? span * g.list_scroll / max_scroll : 0;
            RECT thumb{inner.right - S(5), track_top + pos, inner.right - S(3),
                       track_top + pos + thumb_h};
            fill(dc, thumb, theme::text_faint);
        }
    }

    void paint_options(HDC dc, const layout& L)
    {
        // Segmented mode control.
        box(dc, L.seg, theme::surface, theme::line, S(6));
        const int mid = L.seg.left + (L.seg.right - L.seg.left) / 2;

        RECT left_half{L.seg.left + 2, L.seg.top + 2, mid - 1, L.seg.bottom - 2};
        RECT right_half{mid + 1, L.seg.top + 2, L.seg.right - 2, L.seg.bottom - 2};

        if (g.mode_manual)
        {
            box(dc, left_half, theme::surface_hi, theme::accent_deep, S(5));
            fill(dc, RECT{left_half.left + S(6), left_half.bottom - S(2),
                          left_half.right - S(6), left_half.bottom},
                 theme::accent);
        }
        else
        {
            box(dc, right_half, theme::surface_hi, theme::accent_deep, S(5));
            fill(dc, RECT{right_half.left + S(6), right_half.bottom - S(2),
                          right_half.right - S(6), right_half.bottom},
                 theme::accent);
        }

        text_at(dc, f_small, L"MANUAL MAP", left_half,
                g.mode_manual ? theme::text : theme::text_faint,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        text_at(dc, f_small, L"LOAD LIBRARY", right_half,
                g.mode_manual ? theme::text_faint : theme::text,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        auto check = [&](const RECT& row, bool on, const std::wstring& name, bool enabled)
        {
            RECT mark{row.left, row.top + (row.bottom - row.top - S(14)) / 2, row.left + S(14),
                      row.top + (row.bottom - row.top - S(14)) / 2 + S(14)};
            box(dc, mark, on ? theme::accent : theme::surface,
                on ? theme::accent : theme::line, S(3));
            if (on)
            {
                HPEN pen = CreatePen(PS_SOLID, S(2), RGB(0x0B, 0x0C, 0x0E));
                HGDIOBJ old = SelectObject(dc, pen);
                MoveToEx(dc, mark.left + S(3), mark.top + S(7), nullptr);
                LineTo(dc, mark.left + S(6), mark.top + S(10));
                LineTo(dc, mark.left + S(11), mark.top + S(4));
                SelectObject(dc, old);
                DeleteObject(pen);
            }
            RECT label_rect = row;
            label_rect.left = mark.right + S(9);
            text_at(dc, f_body, name, label_rect,
                    enabled ? theme::text_dim : theme::text_faint,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        };

        check(L.wipe, g.wipe_headers, L"erase PE headers", g.mode_manual);
        check(L.tls, g.run_tls, L"run TLS callbacks", g.mode_manual);
    }

    void paint_payload_panel(HDC dc, const layout& L)
    {
        caption(dc, L"PAYLOAD", L.path.left, L.path.top - S(18));

        const bool path_focus = g.focus == 2;
        box(dc, L.path, theme::surface, path_focus ? theme::accent : theme::line, S(6));

        const std::wstring shown = g.dll.empty() ? std::wstring(L"choose a dll, or drop one here")
                                                 : path::file_name(g.dll);
        RECT text_rect = L.path;
        text_rect.left += S(10);
        text_rect.right -= S(10);
        text_at(dc, f_body, shown, text_rect,
                g.dll.empty() ? theme::text_faint : theme::text,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_PATH_ELLIPSIS);

        if (path_focus)
        {
            const int caret_x = L.path.left + S(10) + text_width(dc, f_body, shown);
            if (caret_x < L.path.right - S(4))
                fill(dc, RECT{caret_x + 1, L.path.top + S(8), caret_x + 2, L.path.bottom - S(8)},
                     theme::accent);
        }

        const bool browse_hover = g.hover == hit_browse;
        box(dc, L.browse, browse_hover ? theme::surface_hover : theme::surface, theme::line, S(6));
        text_at(dc, f_body, L"\x2026", L.browse, browse_hover ? theme::text : theme::text_dim,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        caption(dc, L"MODE", L.seg.left, L.seg.top - S(16));
        paint_options(dc, L);

        // Payload facts, or the validation error.
        RECT info_rect = L.right;
        info_rect.top = L.tls.bottom + S(18);
        info_rect.bottom = L.log.top - S(12);

        const payload_info& info = payload();

        if (!g.dll.empty() && info.ok)
        {
            // The path field already shows the file name; the facts below it
            // stay structural so nothing is said twice.
            RECT line1 = info_rect;
            line1.bottom = line1.top + S(18);
            text_at(dc, f_small, info.summary, line1, theme::text_dim,
                    DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        else if (!g.dll.empty())
        {
            RECT line1 = info_rect;
            line1.bottom = line1.top + S(40);
            text_at(dc, f_small, info.error, line1, theme::err,
                    DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
        }

        // Target readout: the one fact worth double-checking before INJECT.
        const int target_y = info_rect.top + S(44);
        caption(dc, L"TARGET", L.right.left, target_y);

        const int idx = selected_index();

        if (idx < 0)
        {
            RECT empty = L.right;
            empty.top = target_y + S(18);
            empty.bottom = empty.top + S(18);
            text_at(dc, f_body, L"nothing selected", empty, theme::text_faint,
                    DT_LEFT | DT_SINGLELINE);
        }
        else
        {
            const process_row& row = g.all[idx];

            RECT name_rect = L.right;
            name_rect.top = target_y + S(18);
            name_rect.bottom = name_rect.top + S(18);
            text_at(dc, f_body, row.name, name_rect, theme::text,
                    DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

            RECT meta_rect = L.right;
            meta_rect.top = name_rect.bottom;
            meta_rect.bottom = meta_rect.top + S(16);
            const std::wstring meta = L"pid " + std::to_wstring(row.pid) + L"  \u00B7  " +
                                      (row.x64 ? L"x64" : L"x86  \u00B7  x64 needs a 64-bit host");
            text_at(dc, f_small, meta, meta_rect, row.x64 ? theme::text_dim : theme::warn,
                    DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

            // The pinned payload, or an invitation to pin one.
            RECT bound_rect = L.right;
            bound_rect.top = meta_rect.bottom;
            bound_rect.bottom = bound_rect.top + S(16);
            bound_rect.right = L.pin.left - S(8);

            const std::wstring* bound = binding_for(row.name);
            const bool pinned = bound && !bound->empty();
            text_at(dc, f_small,
                    pinned ? path::file_name(*bound) : std::wstring(L"no template"),
                    bound_rect, pinned ? theme::text : theme::text_faint,
                    DT_LEFT | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        }

        // PIN: write or clear the process -> payload binding for this target.
        bool pinned_now = false;
        if (idx >= 0)
        {
            const std::wstring* bound = binding_for(g.all[idx].name);
            pinned_now = bound && !bound->empty() && same_module(*bound, g.dll) && !g.dll.empty();
        }

        const bool pin_hover = g.hover == hit_pin;
        box(dc, L.pin,
            pinned_now ? theme::accent_soft : (pin_hover ? theme::surface_hover : theme::surface),
            pinned_now ? theme::accent_deep : theme::line, S(4));
        text_at(dc, f_small, pinned_now ? L"UNPIN" : L"PIN", L.pin,
                pinned_now ? theme::text : (pin_hover ? theme::text : theme::text_dim),
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    void paint_log(HDC dc, const layout& L)
    {
        box(dc, L.log, theme::surface, theme::line, S(6));

        RECT inner = L.log;
        inner.left += S(12);
        inner.right -= S(12);
        inner.top += S(10);
        inner.bottom -= S(8);

        const int line_h = S(18);
        const int visible = (std::max)(1, static_cast<int>((inner.bottom - inner.top) / line_h));
        const int total = static_cast<int>(g.log.size());
        const int max_scroll = (std::max)(0, total - visible);
        if (g.log_scroll > max_scroll)
            g.log_scroll = max_scroll;

        const int end = total - g.log_scroll;
        const int start = (std::max)(0, end - visible);

        HRGN clip = CreateRectRgn(inner.left, inner.top, inner.right, inner.bottom);
        SelectClipRgn(dc, clip);

        int y = inner.top;
        for (int i = start; i < end; ++i)
        {
            const log_line& line = g.log[i];
            RECT clock_rect{inner.left, y, inner.left + S(70), y + line_h};
            text_at(dc, f_mono, line.clock, clock_rect, theme::text_faint,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            COLORREF colour = theme::text_dim;
            switch (line.level)
            {
            case log_level::ok: colour = theme::ok; break;
            case log_level::warn: colour = theme::warn; break;
            case log_level::err: colour = theme::err; break;
            case log_level::info:
            default: colour = theme::text_dim; break;
            }

            RECT body{inner.left + S(76), y, inner.right, y + line_h};
            text_at(dc, f_mono, line.text, body, colour,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            y += line_h;
        }

        SelectClipRgn(dc, nullptr);
        DeleteObject(clip);

        if (g.log.empty())
        {
            RECT hint = inner;
            text_at(dc, f_mono, L"idle", hint, theme::text_faint,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    void paint_footer(HDC dc, const layout& L)
    {
        hline(dc, 0, L.footer.top, L.footer.right, theme::line);

        std::wstring status;
        COLORREF colour = theme::text_dim;

        if (g.injecting)
        {
            status = L"working\x2026";
            colour = theme::accent;
        }
        else if (const int idx = selected_index(); idx >= 0)
        {
            status = g.all[idx].name + L"  \u00B7  pid " + std::to_wstring(g.all[idx].pid);
            colour = theme::text;
        }
        else if (!g.admin)
        {
            status = L"not elevated \x2014 protected targets will refuse";
            colour = theme::warn;
        }
        else
        {
            status = L"select a process";
            colour = theme::text_faint;
        }

        RECT status_rect{S(20), L.footer.top,
                         (g.admin ? L.inject.left : L.elevate.left) - S(16), L.footer.bottom};
        text_at(dc, f_body, status, status_rect, colour,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if (!g.admin)
        {
            const bool hovered = g.hover == hit_elevate;
            box(dc, L.elevate, hovered ? theme::accent_soft : theme::surface,
                theme::accent_deep, S(4));
            text_at(dc, f_small, L"ELEVATE", L.elevate,
                    hovered ? theme::text : theme::text_dim,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        const bool ready = selected_index() >= 0 && !g.dll.empty() && !g.injecting;
        const bool hovered = g.hover == hit_inject && ready;

        box(dc, L.inject, ready ? (hovered ? theme::accent : theme::accent) : theme::surface_hi,
            ready ? theme::accent : theme::line, S(6));

        if (ready)
        {
            // Slightly brighter on hover without a second palette entry.
            if (hovered)
            {
                RECT glow = L.inject;
                InflateRect(&glow, -1, -1);
                box(dc, glow, theme::accent, theme::accent, S(5));
            }
            text_at(dc, f_button, L"INJECT", L.inject, RGB(0x0A, 0x0B, 0x0D),
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        else
        {
            text_at(dc, f_button, g.injecting ? L"WORKING" : L"INJECT", L.inject,
                    theme::text_faint, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    void draw_frame(HDC dc, HWND hwnd)
    {
        RECT client{};
        GetClientRect(hwnd, &client);

        fill(dc, client, theme::bg);

        const layout L = compute_layout(hwnd);

        paint_header(dc, L);
        paint_process_panel(dc, L);
        paint_payload_panel(dc, L);
        paint_log(dc, L);
        paint_footer(dc, L);
    }

    void paint(HWND hwnd)
    {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);

        RECT client{};
        GetClientRect(hwnd, &client);

        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
        HGDIOBJ old_bitmap = SelectObject(buffer, bitmap);

        draw_frame(buffer, hwnd);

        BitBlt(dc, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);

        SelectObject(buffer, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(buffer);
        EndPaint(hwnd, &ps);
    }

    // ------------------------------------------------------------------ input

    void browse_payload(HWND hwnd)
    {
        wchar_t path[MAX_PATH * 2]{};
        if (!g.dll.empty())
            lstrcpynW(path, g.dll.c_str(), MAX_PATH * 2);

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"Modules (*.dll)\0*.dll\0All files\0*.*\0";
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH * 2;
        ofn.lpstrTitle = L"select a payload";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn))
            set_payload(path, true);
    }

    void paste_clipboard()
    {
        if (!OpenClipboard(g.hwnd))
            return;
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (data)
        {
            auto* text = static_cast<const wchar_t*>(GlobalLock(data));
            if (text)
            {
                std::wstring clip = text;
                GlobalUnlock(data);
                if (g.focus == 1)
                {
                    g.search += clip;
                    rebuild_view();
                }
                else if (g.focus == 2)
                {
                    g.dll += clip;
                }
            }
        }
        CloseClipboard();
    }

    void toggle_focus(int field)
    {
        g.focus = g.focus == field ? 0 : field;
        InvalidateRect(g.hwnd, nullptr, FALSE);
    }

    void apply_frame(HWND hwnd)
    {
        // Dark title bar plus Win11 caption/border/text overrides. Older builds
        // ignore the newer attributes and keep the default frame.
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof dark);

        COLORREF caption = theme::bg;
        DwmSetWindowAttribute(hwnd, 35, &caption, sizeof caption);
        COLORREF border = theme::line;
        DwmSetWindowAttribute(hwnd, 34, &border, sizeof border);
        COLORREF text = theme::text;
        DwmSetWindowAttribute(hwnd, 36, &text, sizeof text);
    }

    LRESULT handle_message(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
    {
        switch (msg)
        {
        case WM_CREATE:
        {
            g.hwnd = hwnd;
            g.admin = engine::is_admin();
            DragAcceptFiles(hwnd, TRUE);
            apply_frame(hwnd);

            refresh_processes(false);
            if (g.admin)
                append_log(log_level::ok, L"elevated - administrator token, protected targets allowed");
            return 0;
        }

        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            paint(hwnd);
            return 0;

        case WM_PRINTCLIENT:
            // Lets PrintWindow and capture tools pull a real frame instead of
            // the desktop behind the window.
            draw_frame(reinterpret_cast<HDC>(wparam), hwnd);
            return 0;

        case WM_GETMINMAXINFO:
        {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize.x = S(820);
            info->ptMinTrackSize.y = S(560);
            return 0;
        }

        case WM_DPICHANGED:
        {
            g.dpi = HIWORD(wparam);
            build_fonts();
            auto* suggested = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_MOUSEMOVE:
        {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const layout L = compute_layout(hwnd);
            const int hit = hit_test(L, p);
            if (hit != g.hover)
            {
                g.hover = hit;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
            return 0;
        }

        case WM_MOUSELEAVE:
            if (g.hover != hit_none)
            {
                g.hover = hit_none;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT)
            {
                POINT p{};
                GetCursorPos(&p);
                ScreenToClient(hwnd, &p);
                const layout L = compute_layout(hwnd);
                const int hit = hit_test(L, p);
                if (hit == hit_search || hit == hit_path)
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                else if (hit != hit_none)
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                else
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN:
        {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const layout L = compute_layout(hwnd);
            const int hit = hit_test(L, p);
            g.pressed = hit;
            SetFocus(hwnd);

            switch (hit)
            {
            case hit_search: g.focus = 1; break;
            case hit_path: g.focus = 2; break;
            case hit_refresh: g.focus = 0; refresh_processes(true); break;
            case hit_filter:
                g.focus = 0;
                g.windowed_only = !g.windowed_only;
                rebuild_view();
                append_log(log_level::info,
                           g.windowed_only ? L"showing processes with a window on screen"
                                           : L"showing every process");
                break;
            case hit_browse: g.focus = 0; browse_payload(hwnd); break;
            case hit_mode_manual:
                g.mode_manual = true;
                g.focus = 0;
                break;
            case hit_mode_lib:
                g.mode_manual = false;
                g.focus = 0;
                break;
            case hit_wipe: g.wipe_headers = !g.wipe_headers; g.focus = 0; break;
            case hit_tls: g.run_tls = !g.run_tls; g.focus = 0; break;
            case hit_inject: g.focus = 0; start_injection(); break;
            case hit_pin:
            {
                g.focus = 0;
                const int idx = selected_index();
                if (idx < 0)
                {
                    append_log(log_level::warn, L"select a process before pinning a payload");
                    break;
                }
                const process_row& row = g.all[idx];
                if (const std::wstring* bound = binding_for(row.name); bound && same_module(*bound, g.dll))
                {
                    write_binding(row.name, L"");
                    append_log(log_level::info, L"template cleared for " + row.name);
                }
                else if (g.dll.empty())
                {
                    append_log(log_level::warn, L"choose a payload before pinning it");
                }
                else
                {
                    write_binding(row.name, g.dll);
                    append_log(log_level::ok,
                               L"template saved: " + row.name + L" -> " + path::file_name(g.dll));
                }
                break;
            }
            case hit_elevate:
                g.focus = 0;
                if (engine::relaunch_admin())
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                else
                    append_log(log_level::warn, L"elevation declined");
                break;
            case hit_list:
            {
                g.focus = 0;
                const int row_h = S(34);
                const int index = g.list_scroll + (p.y - L.list.top - 1) / row_h;
                if (index >= 0 && index < static_cast<int>(g.view.size()))
                {
                    const process_row& row = g.all[g.view[index]];
                    g.sel_pid = row.pid;
                    if (!row.x64)
                        append_log(log_level::warn,
                                   row.name + L" is a 32-bit process - x64 payloads will fail");

                    // A binding turns selection into a one-click inject.
                    if (const std::wstring* bound = binding_for(row.name);
                        bound && !same_module(*bound, g.dll))
                    {
                        set_payload(*bound, false);
                        append_log(log_level::info,
                                   L"template loaded for " + row.name + L": " +
                                       path::file_name(*bound));
                    }
                }
                break;
            }
            default: g.focus = 0; break;
            }

            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_LBUTTONUP:
            g.pressed = hit_none;
            return 0;

        case WM_LBUTTONDBLCLK:
        {
            // Double click on a row with a template is the whole flow in one
            // gesture: select, load the bound payload, inject.
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const layout L = compute_layout(hwnd);
            if (hit_test(L, p) != hit_list)
                break;

            const int row_h = S(34);
            const int index = g.list_scroll + (p.y - L.list.top - 1) / row_h;
            if (index < 0 || index >= static_cast<int>(g.view.size()))
                break;

            const process_row& row = g.all[g.view[index]];
            g.sel_pid = row.pid;

            const std::wstring* bound = binding_for(row.name);
            if (!bound)
            {
                append_log(log_level::info,
                           L"no template for " + row.name + L" - pick a payload and press PIN");
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            set_payload(*bound, false);
            append_log(log_level::info, L"template: " + row.name + L" -> " + path::file_name(*bound));
            start_injection();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_MOUSEWHEEL:
        {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(hwnd, &p);
            const layout L = compute_layout(hwnd);
            const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
            const int step = delta > 0 ? -3 : 3;

            if (p.x >= L.list.left && p.x < L.list.right && p.y >= L.list.top &&
                p.y < L.list.bottom)
            {
                const int row_h = S(34);
                const int visible = (std::max)(1, static_cast<int>((L.list.bottom - L.list.top - 2) / row_h));
                const int max_scroll = (std::max)(0, static_cast<int>(g.view.size()) - visible);
                g.list_scroll = (std::max)(0, (std::min)(max_scroll, g.list_scroll + step));
            }
            else if (p.x >= L.log.left && p.x < L.log.right && p.y >= L.log.top &&
                     p.y < L.log.bottom)
            {
                const int line_h = S(18);
                const int visible = (std::max)(1, static_cast<int>((L.log.bottom - L.log.top - S(18)) / line_h));
                const int max_scroll = (std::max)(0, static_cast<int>(g.log.size()) - visible);
                g.log_scroll = (std::max)(0, (std::min)(max_scroll, g.log_scroll - step));
                g.follow = g.log_scroll == 0;
            }

            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_CHAR:
        {
            const wchar_t ch = static_cast<wchar_t>(wparam);
            if (g.focus == 0)
                return 0;
            if (ch == L'\r' || ch == L'\n')
            {
                start_injection();
                return 0;
            }
            if (ch == 8)
            {
                std::wstring& target = g.focus == 1 ? g.search : g.dll;
                if (!target.empty())
                    target.pop_back();
                if (g.focus == 1)
                    rebuild_view();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (ch < 32 || ch == 127)
                return 0;

            if (g.focus == 1)
            {
                g.search.push_back(ch);
                rebuild_view();
            }
            else
            {
                g.dll.push_back(ch);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_KEYDOWN:
            if (wparam == VK_RETURN)
            {
                start_injection();
                return 0;
            }
            if (wparam == VK_ESCAPE)
            {
                g.focus = 0;
                if (!g.search.empty())
                {
                    g.search.clear();
                    rebuild_view();
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wparam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000))
            {
                paste_clipboard();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;

        case WM_DROPFILES:
        {
            HDROP drop = reinterpret_cast<HDROP>(wparam);
            UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i)
            {
                wchar_t path[MAX_PATH * 2]{};
                if (!DragQueryFileW(drop, i, path, MAX_PATH * 2))
                    continue;
                std::wstring candidate = path;
                const std::wstring leaf = lower_w(path::file_name(candidate));
                if (leaf.size() > 4 && leaf.compare(leaf.size() - 4, 4, L".dll") == 0)
                {
                    set_payload(candidate, true);
                    break;
                }
            }
            DragFinish(drop);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case k_msg_log:
        {
            auto* text = reinterpret_cast<std::wstring*>(lparam);
            if (text)
            {
                append_log(static_cast<log_level>(wparam), *text);
                delete text;
            }
            return 0;
        }

        case k_msg_done:
        {
            g.injecting = false;
            const bool ok = wparam != 0;
            append_log(ok ? log_level::ok : log_level::err,
                       ok ? L"done - module is running in the target"
                          : L"injection failed, see the log above");

            // A successful run teaches the loader the pair, so the next click
            // on this process is a single gesture.
            if (ok && !g.inject_name.empty() && !g.dll.empty())
            {
                if (const std::wstring* bound = binding_for(g.inject_name);
                    !bound || !same_module(*bound, g.dll))
                {
                    write_binding(g.inject_name, g.dll);
                    append_log(log_level::info,
                               L"template saved: " + g.inject_name + L" -> " +
                                   path::file_name(g.dll));
                }
            }

            if (g.worker.joinable())
                g.worker.join();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_CLOSE:
            if (g.injecting)
            {
                append_log(log_level::warn, L"injection in progress - wait for it to finish");
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            DragAcceptFiles(hwnd, FALSE);
            if (g.worker.joinable())
                g.worker.join();
            PostQuitMessage(0);
            return 0;

        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

namespace gui
{
int run(HINSTANCE inst, int show, const std::wstring& preset_dll)
{
    g.dpi = GetDpiForSystem();
    build_fonts();
    load_bindings();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = handle_message;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = k_window_class;
    if (!RegisterClassExW(&wc))
        return 1;

    const int width = S(940);
    const int height = S(620);

    HWND hwnd = CreateWindowExW(0, k_window_class, k_window_title, WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr,
                                inst, nullptr);
    if (!hwnd)
        return 1;

    if (!preset_dll.empty())
        set_payload(preset_dll, true);

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    apply_frame(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    release_fonts();
    return 0;
}
}
