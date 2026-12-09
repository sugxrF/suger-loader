// language: C++, file: inject.cpp, target: Windows 11 x64
// Universal driver for the mapper: any x64 DLL into any x64 process.
#include "inject.h"
#include "mapper.h"
#include "remote.h"
#include "resolve.h"

#include <algorithm>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")

namespace
{
    using p_is_wow64_process2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);

    // A process counts as "on screen" when it owns a visible top-level window
    // that is not a tool window and not a cloaked UWP ghost frame.
    BOOL CALLBACK collect_windowed_pid(HWND hwnd, LPARAM param)
    {
        auto* pids = reinterpret_cast<std::vector<DWORD>*>(param);

        if (!IsWindowVisible(hwnd))
            return TRUE;
        if (GetWindowTextLengthW(hwnd) == 0)
            return TRUE;
        if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
            return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) &&
            cloaked != 0)
            return TRUE;

        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid)
            pids->push_back(pid);
        return TRUE;
    }

    p_is_wow64_process2 wow64_api()
    {
        static p_is_wow64_process2 fn = []
        {
            HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
            return k32 ? reinterpret_cast<p_is_wow64_process2>(
                             GetProcAddress(k32, "IsWow64Process2"))
                       : nullptr;
        }();
        return fn;
    }

    bool read_file_bytes(const std::wstring& path, std::vector<uint8_t>& out, std::wstring& error)
    {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            error = L"cannot open the payload file (error " + std::to_wstring(GetLastError()) + L")";
            return false;
        }

        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 0x20000000)
        {
            CloseHandle(file);
            error = L"payload file size is implausible";
            return false;
        }

        out.resize(static_cast<size_t>(size.QuadPart));
        size_t done = 0;
        bool ok = true;
        while (done < out.size())
        {
            DWORD chunk =
                static_cast<DWORD>(out.size() - done > (1u << 20) ? (1u << 20) : out.size() - done);
            DWORD got = 0;
            if (!ReadFile(file, out.data() + done, chunk, &got, nullptr) || got == 0)
            {
                ok = false;
                break;
            }
            done += got;
        }
        CloseHandle(file);
        if (!ok || done != out.size())
        {
            out.clear();
            error = L"payload file could not be read";
            return false;
        }
        return true;
    }

    bool parse_image(const std::vector<uint8_t>& image, IMAGE_NT_HEADERS64*& nt,
                     IMAGE_DOS_HEADER*& dos, std::wstring& error)
    {
        if (image.size() < sizeof(IMAGE_DOS_HEADER))
        {
            error = L"file is too small to be a PE image";
            return false;
        }
        dos = reinterpret_cast<IMAGE_DOS_HEADER*>(const_cast<uint8_t*>(image.data()));
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        {
            error = L"file has no MZ header";
            return false;
        }
        if (static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size())
        {
            error = L"NT headers are out of range";
            return false;
        }
        nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(const_cast<uint8_t*>(image.data()) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
        {
            error = L"file has no PE signature";
            return false;
        }
        if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        {
            error = L"payload is not an x64 image";
            return false;
        }
        if (!(nt->FileHeader.Characteristics & IMAGE_FILE_DLL))
        {
            error = L"payload is an executable, not a DLL";
            return false;
        }
        return true;
    }

    bool process_is_x64(DWORD pid)
    {
        auto fn = wow64_api();
        if (!fn)
            return true;  // pre-1709 fallback: assume native
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!proc)
            return true;
        USHORT process_machine = 0;
        USHORT native_machine = 0;
        bool x64 = true;
        if (fn(proc, &process_machine, &native_machine))
            x64 = process_machine != IMAGE_FILE_MACHINE_I386;
        CloseHandle(proc);
        return x64;
    }

    std::wstring describe(HANDLE proc, DWORD pid)
    {
        std::wstring base = L"pid " + std::to_wstring(pid);
        wchar_t path[MAX_PATH * 2]{};
        DWORD n = 0;
        DWORD size = static_cast<DWORD>(sizeof(path));
        if (QueryFullProcessImageNameW(proc, 0, path, &size))
            n = size;
        if (n)
            base += L"  " + path::file_name(path);
        return base;
    }
}

namespace engine
{
bool inspect(const std::wstring& dll_path, std::wstring& error, std::wstring& module_name,
             size_t& bytes, std::wstring& summary)
{
    std::vector<uint8_t> image;
    if (!read_file_bytes(dll_path, image, error))
        return false;

    IMAGE_DOS_HEADER* dos = nullptr;
    IMAGE_NT_HEADERS64* nt = nullptr;
    if (!parse_image(image, nt, dos, error))
    {
        SecureZeroMemory(image.data(), image.size());
        return false;
    }

    module_name = path::file_name(dll_path);
    bytes = image.size();

    wchar_t size_text[64]{};
    swprintf_s(size_text, L"%.1f KB", static_cast<double>(image.size()) / 1024.0);

    summary = size_text;
    summary += L" \u00B7 ";
    summary += std::to_wstring(nt->FileHeader.NumberOfSections) + L" sections";

    if (nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress)
        summary += L" \u00B7 TLS";
    if (nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress)
        summary += L" \u00B7 reloc";
    else
        summary += L" \u00B7 no reloc";

    if (nt->OptionalHeader.AddressOfEntryPoint)
    {
        wchar_t entry[64]{};
        swprintf_s(entry, L" \u00B7 entry 0x%X", nt->OptionalHeader.AddressOfEntryPoint);
        summary += entry;
    }
    else
    {
        summary += L" \u00B7 no entry";
    }

    SecureZeroMemory(image.data(), image.size());
    return true;
}

bool run(const inject_options& opt, const log_sink& sink)
{
    auto note = [&](log_level lv, const std::wstring& text)
    {
        if (sink)
            sink(lv, text);
    };

    std::vector<uint8_t> image;
    std::wstring error;
    const std::wstring payload = path::absolute(opt.dll_path);
    if (!read_file_bytes(payload, image, error))
    {
        note(log_level::err, error);
        return false;
    }

    IMAGE_DOS_HEADER* dos = nullptr;
    IMAGE_NT_HEADERS64* nt = nullptr;
    if (!parse_image(image, nt, dos, error))
    {
        SecureZeroMemory(image.data(), image.size());
        note(log_level::err, error);
        return false;
    }

    note(log_level::info, L"payload " + path::file_name(payload) + L"  " +
                              std::to_wstring(image.size()) + L" bytes, x64 dll");

    auto& a = api::get();
    HANDLE proc = a.open_process(PROCESS_ALL_ACCESS, FALSE, opt.pid);
    if (!proc)
    {
        DWORD err = GetLastError();
        proc = a.open_process(PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
                                  PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION,
                              FALSE, opt.pid);
        if (!proc)
        {
            note(log_level::err, L"OpenProcess failed, error " + std::to_wstring(err) +
                                     L" - run elevated, or pick a process you own");
            SecureZeroMemory(image.data(), image.size());
            return false;
        }
        note(log_level::warn, L"full access denied, continuing with a reduced handle");
    }

    note(log_level::ok, L"attached to " + describe(proc, opt.pid));

    if (!process_is_x64(opt.pid))
    {
        note(log_level::err, L"target is a 32-bit process; the payload is x64");
        a.close_handle(proc);
        SecureZeroMemory(image.data(), image.size());
        return false;
    }

    // Payload-local dependencies resolve from these folders before the system.
    rp_add_search_root(path::exe_dir());
    rp_add_search_root(path::join(path::exe_dir(), L"runtime"));
    rp_add_search_root(path::directory(payload));

    bool ok = false;

    if (opt.manual)
    {
        note(log_level::info, L"manual mapping - no LoadLibrary, no file on disk in the target");
        map_options map_opt;
        map_opt.wipe_headers = opt.wipe_headers;
        map_opt.run_tls = opt.run_tls;

        map_result res = manual_map(proc, image, map_opt);
        if (!res.ok)
        {
            note(log_level::err, res.error.empty() ? L"manual map failed" : res.error);
        }
        else
        {
            note(log_level::ok, L"image mapped at " + hex_u64(res.base));
            note(log_level::info, L"imports resolved: " + std::to_wstring(res.import_modules) +
                                      L" modules, " +
                                      std::to_wstring(res.import_functions) + L" functions");
            if (res.tls_callbacks)
                note(log_level::ok, L"TLS callbacks dispatched (" +
                                        std::to_wstring(res.tls_callbacks) + L")");
            else if (opt.run_tls)
                note(log_level::warn, L"payload has no TLS callbacks");

            if (res.dll_main_ran && res.dll_main_status)
                note(log_level::ok, L"DllMain returned TRUE");
            else if (res.dll_main_ran)
                note(log_level::warn, L"DllMain returned FALSE - the payload rejected this host");

            if (res.headers_wiped)
                note(log_level::ok, L"PE headers erased from the mapped image");
            ok = true;
        }
    }
    else
    {
        note(log_level::info, L"remote LoadLibraryW - the module is registered in the target");
        uint64_t base = rp_load_module(proc, payload.c_str());
        if (!base)
        {
            note(log_level::err, L"LoadLibraryW inside the target returned no module base");
        }
        else
        {
            note(log_level::ok, L"module base " + hex_u64(base));
            if (!opt.wipe_headers)
                note(log_level::info, L"headers left intact for this mode");
            else
                note(log_level::warn, L"header wiping applies to manual mapping only");
            ok = true;
        }
    }

    a.close_handle(proc);
    SecureZeroMemory(image.data(), image.size());
    return ok;
}

bool enumerate(std::vector<process_row>& out)
{
    auto& a = api::get();
    out.clear();

    HANDLE snap = a.snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE || !snap)
        return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    if (a.process_first(snap, &entry))
    {
        do
        {
            if (!entry.th32ProcessID || entry.th32ProcessID == 4)
                continue;
            if (!entry.szExeFile[0])
                continue;
            process_row row;
            row.pid = entry.th32ProcessID;
            row.name = entry.szExeFile;
            row.x64 = process_is_x64(row.pid);
            out.push_back(std::move(row));
        } while (a.process_next(snap, &entry));
    }
    a.close_handle(snap);

    // Mark the processes that actually own something on screen. Cloaked
    // windows are the hidden UWP frames; counting them would put app ghosts
    // in a list that claims to show what the user can see.
    std::vector<DWORD> on_screen;
    EnumWindows(&collect_windowed_pid, reinterpret_cast<LPARAM>(&on_screen));
    std::sort(on_screen.begin(), on_screen.end());
    on_screen.erase(std::unique(on_screen.begin(), on_screen.end()), on_screen.end());

    for (process_row& row : out)
        row.has_window = std::binary_search(on_screen.begin(), on_screen.end(), row.pid);

    std::sort(out.begin(), out.end(), [](const process_row& l, const process_row& r)
              {
                  int cmp = _wcsicmp(l.name.c_str(), r.name.c_str());
                  return cmp != 0 ? cmp < 0 : l.pid < r.pid;
              });
    return !out.empty();
}

bool is_admin()
{
    auto& a = api::get();
    return a.is_admin && a.is_admin();
}

bool relaunch_admin()
{
    auto& a = api::get();
    if (!a.shell_execute)
        return false;
    const std::wstring exe = path::exe_path();
    HINSTANCE rc = a.shell_execute(nullptr, L"runas", exe.c_str(), L"--elevated", nullptr,
                                   SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(rc) > 32;
}
}
