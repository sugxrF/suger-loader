// language: C++, file: main.cpp, target: Windows 11 x64
// wWinMain: GUI by default, with a headless switch set for scripting and for
// verifying a payload without opening the window.
#include "common.h"
#include "gui.h"
#include "inject.h"
#include "resolve.h"

#include <cstdarg>
#include <cstdio>
#include <string>

namespace
{
    enum class mode
    {
        gui,
        list,
        check,
        inject
    };

    // Console output bypasses the CRT entirely: WriteConsoleW when a terminal
    // is attached, UTF-8 bytes when the stream is redirected. No codepage
    // assumptions, no locale, no mangled box drawing.
    void write_out(const std::wstring& text)
    {
        HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!handle || handle == INVALID_HANDLE_VALUE || text.empty())
            return;

        DWORD wrote = 0;
        if (GetFileType(handle) == FILE_TYPE_CHAR)
        {
            WriteConsoleW(handle, text.c_str(), static_cast<DWORD>(text.size()), &wrote, nullptr);
            return;
        }

        const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                             static_cast<int>(text.size()), nullptr, 0, nullptr,
                                             nullptr);
        if (size <= 0)
            return;

        std::string utf8(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(),
                            size, nullptr, nullptr);
        WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &wrote, nullptr);
    }

    std::wstring vfmt(const wchar_t* format, va_list args)
    {
        wchar_t stack[512]{};
        va_list copy;
        va_copy(copy, args);
        const int needed = _vscwprintf(format, copy);
        va_end(copy);
        if (needed < 0)
            return {};

        if (needed < static_cast<int>(std::size(stack)))
        {
            vswprintf_s(stack, std::size(stack), format, args);
            return stack;
        }

        std::wstring wide(static_cast<size_t>(needed) + 1, L'\0');
        vswprintf_s(wide.data(), wide.size(), format, args);
        wide.resize(static_cast<size_t>(needed));
        return wide;
    }

    void out(const wchar_t* format, ...)
    {
        va_list args;
        va_start(args, format);
        write_out(vfmt(format, args));
        va_end(args);
    }

    void line(const wchar_t* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::wstring text = vfmt(format, args);
        va_end(args);
        text.push_back(L'\n');
        write_out(text);
    }

    void attach_console()
    {
        // Keep a piped or redirected stdout exactly as it is; only build a
        // console when the process is talking to nobody.
        HANDLE out_handle = GetStdHandle(STD_OUTPUT_HANDLE);
        const DWORD type = out_handle ? GetFileType(out_handle) : FILE_TYPE_UNKNOWN;
        if (type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE)
            return;

        if (!AttachConsole(ATTACH_PARENT_PROCESS))
            AllocConsole();

        SetConsoleTitleW(L"suger loader");
    }

    void usage()
    {
        line(L"suger loader - universal x64 dll injector");
        line(L"");
        line(L"  suger-loader.exe                       open the window");
        line(L"  suger-loader.exe <dll>                 open the window with a payload preloaded");
        line(L"  suger-loader.exe --list                print processes and exit");
        line(L"  suger-loader.exe --check <dll>         validate a payload and exit");
        line(L"  suger-loader.exe --inject <pid> <dll>  inject without the window");
        line(L"");
        line(L"  switches: --lib (remote LoadLibraryW instead of manual map)");
        line(L"            --no-wipe (keep PE headers)  --no-tls (skip TLS callbacks)");
    }

    const wchar_t* level_tag(log_level level)
    {
        switch (level)
        {
        case log_level::ok: return L"  ok   ";
        case log_level::warn: return L"  warn ";
        case log_level::err: return L"  err  ";
        case log_level::info:
        default: return L"  ..   ";
        }
    }

    int run_inject(DWORD pid, const std::wstring& dll, bool manual, bool wipe, bool tls)
    {
        inject_options opt;
        opt.pid = pid;
        opt.dll_path = dll;
        opt.manual = manual;
        opt.wipe_headers = wipe;
        opt.run_tls = tls;

        const bool ok = engine::run(opt, [](log_level level, const std::wstring& text)
        {
            write_out(std::wstring(level_tag(level)) + text + L"\n");
        });

        line(L"");
        line(ok ? L"done" : L"failed");
        return ok ? 0 : 1;
    }

    void print_row(DWORD pid, bool x64, bool windowed, const std::wstring& name)
    {
        std::wstring pid_text = std::to_wstring(pid);
        while (pid_text.size() < 6)
            pid_text.insert(pid_text.begin(), L' ');

        std::wstring name_text = name;
        if (name_text.size() < 28)
            name_text.append(28 - name_text.size(), L' ');

        line(L"%ls  %ls  %-6ls  %ls", pid_text.c_str(), x64 ? L"x64" : L"x86",
             windowed ? L"window" : L"-", name_text.c_str());
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    // Per-monitor v2 so the drawn layout lands on whole pixels.
    using p_set_dpi = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll"))
    {
        if (auto set_dpi = reinterpret_cast<p_set_dpi>(
                GetProcAddress(user32, "SetProcessDpiAwarenessContext")))
            set_dpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return 2;

    mode action = mode::gui;
    DWORD pid = 0;
    std::wstring dll;
    bool manual = true;
    bool wipe = true;
    bool tls = true;
    bool want_help = false;
    bool bad_args = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = lower_w(argv[i]);
        if (arg == L"--list")
            action = mode::list;
        else if (arg == L"--check")
        {
            if (i + 1 >= argc)
            {
                want_help = true;
                bad_args = true;
                break;
            }
            dll = argv[++i];
            action = mode::check;
        }
        else if (arg == L"--inject")
        {
            if (i + 2 >= argc)
            {
                want_help = true;
                bad_args = true;
                break;
            }
            pid = static_cast<DWORD>(wcstoul(argv[++i], nullptr, 10));
            dll = argv[++i];
            action = mode::inject;
        }
        else if (arg == L"--lib")
            manual = false;
        else if (arg == L"--no-wipe")
            wipe = false;
        else if (arg == L"--no-tls")
            tls = false;
        else if (arg == L"--help" || arg == L"-h" || arg == L"/?")
            want_help = true;
        else if (arg == L"--elevated")
            continue;
        else if (arg.rfind(L"--", 0) != 0)
            dll = argv[i];
    }

    if (want_help)
    {
        attach_console();
        usage();
        LocalFree(argv);
        return bad_args ? 2 : 0;
    }

    int result = 0;

    if (action == mode::list)
    {
        attach_console();
        std::vector<process_row> rows;
        if (!engine::enumerate(rows))
        {
            line(L"process enumeration failed");
            result = 1;
        }
        else
        {
            print_row(0, true, false, L"arch  name");
            for (const auto& row : rows)
                print_row(row.pid, row.x64, row.has_window, row.name);
        }
    }
    else if (action == mode::check)
    {
        attach_console();
        std::wstring error;
        std::wstring name;
        std::wstring summary;
        size_t bytes = 0;
        if (engine::inspect(dll, error, name, bytes, summary))
        {
            line(L"payload : %ls", name.c_str());
            line(L"bytes   : %zu", bytes);
            line(L"detail  : %ls", summary.c_str());
            line(L"state   : ok");
        }
        else
        {
            line(L"state   : rejected");
            line(L"reason  : %ls", error.c_str());
            result = 1;
        }
    }
    else if (action == mode::inject)
    {
        attach_console();
        result = run_inject(pid, dll, manual, wipe, tls);
    }
    else
    {
        result = gui::run(inst, show, dll);
    }

    LocalFree(argv);
    return result;
}
