// language: C++, file: common.h, target: Windows 11 x64
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>
#include <functional>

// Compile-time FNV-1a. The injection path resolves its own API surface through
// the PEB and the export tables, so no loader API name lands in our IAT.
constexpr uint32_t fnv1a(const char* s, uint32_t h = 0x811C9DC5u)
{
    return *s ? fnv1a(s + 1, (h ^ static_cast<uint8_t>(*s)) * 0x01000193u) : h;
}

constexpr uint32_t fnv1a_name(const wchar_t* s, uint32_t h = 0x811C9DC5u)
{
    return *s ? fnv1a_name(s + 1,
                           (h ^ static_cast<uint32_t>((*s >= L'A' && *s <= L'Z') ? *s + 32 : *s))
                               * 0x01000193u)
              : h;
}

constexpr uint32_t fnv1a_ascii_lower(const char* s, uint32_t h = 0x811C9DC5u)
{
    return *s ? fnv1a_ascii_lower(
                    s + 1,
                    (h ^ static_cast<uint32_t>((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s)) * 0x01000193u)
              : h;
}

namespace detail
{
    consteval uint32_t fnv1a_ct(const char* s) { return fnv1a(s); }
    consteval uint32_t fnv1a_ct_name(const wchar_t* s) { return fnv1a_name(s); }
    consteval uint32_t fnv1a_ct_ascii(const char* s) { return fnv1a_ascii_lower(s); }
}

#define H(x)  (::detail::fnv1a_ct(x))
#define HN(x) (::detail::fnv1a_ct_name(L##x))
#define HA(x) (::detail::fnv1a_ct_ascii(x))

using NTSTATUS = LONG;

#ifndef NT_SUCCESS
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#endif

namespace api
{
    using p_open_process = HANDLE(WINAPI*)(DWORD, BOOL, DWORD);
    using p_close_handle = BOOL(WINAPI*)(HANDLE);
    using p_wait = DWORD(WINAPI*)(HANDLE, DWORD);
    using p_create_snapshot = HANDLE(WINAPI*)(DWORD, DWORD);
    using p_process32_first = BOOL(WINAPI*)(HANDLE, LPPROCESSENTRY32W);
    using p_process32_next = BOOL(WINAPI*)(HANDLE, LPPROCESSENTRY32W);
    using p_nt_allocate = NTSTATUS(NTAPI*)(HANDLE, void**, ULONG_PTR, SIZE_T*, ULONG, ULONG);
    using p_nt_free = NTSTATUS(NTAPI*)(HANDLE, void**, SIZE_T*, ULONG);
    using p_nt_write = NTSTATUS(NTAPI*)(HANDLE, void*, const void*, SIZE_T, SIZE_T*);
    using p_nt_read = NTSTATUS(NTAPI*)(HANDLE, const void*, void*, SIZE_T, SIZE_T*);
    using p_nt_protect = NTSTATUS(NTAPI*)(HANDLE, void**, SIZE_T*, ULONG, ULONG*);
    using p_nt_flush = NTSTATUS(NTAPI*)(HANDLE, const void*, SIZE_T);
    using p_nt_query_info = NTSTATUS(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
    using p_nt_create_thread = NTSTATUS(NTAPI*)(HANDLE*, ACCESS_MASK, void*, HANDLE, void*, void*,
                                               ULONG, SIZE_T, SIZE_T, SIZE_T, void*);
    using p_is_user_admin = BOOL(WINAPI*)();
    using p_shell_execute = HINSTANCE(WINAPI*)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);

    struct table
    {
        p_open_process open_process = nullptr;
        p_close_handle close_handle = nullptr;
        p_wait wait = nullptr;
        p_create_snapshot snapshot = nullptr;
        p_process32_first process_first = nullptr;
        p_process32_next process_next = nullptr;
        p_nt_allocate nt_allocate = nullptr;
        p_nt_free nt_free = nullptr;
        p_nt_write nt_write = nullptr;
        p_nt_read nt_read = nullptr;
        p_nt_protect nt_protect = nullptr;
        p_nt_flush nt_flush = nullptr;
        p_nt_query_info nt_query = nullptr;
        p_nt_create_thread nt_thread = nullptr;
        p_is_user_admin is_admin = nullptr;
        p_shell_execute shell_execute = nullptr;
    };

    table& get();
}

namespace path
{
    inline std::wstring exe_path()
    {
        wchar_t buffer[MAX_PATH * 2]{};
        DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH * 2);
        return std::wstring(buffer, n);
    }

    inline std::wstring exe_dir()
    {
        std::wstring p = exe_path();
        size_t cut = p.find_last_of(L"\\/");
        return cut == std::wstring::npos ? p : p.substr(0, cut);
    }

    inline std::wstring file_name(const std::wstring& p)
    {
        size_t cut = p.find_last_of(L"\\/");
        return cut == std::wstring::npos ? p : p.substr(cut + 1);
    }

    inline std::wstring directory(const std::wstring& p)
    {
        size_t cut = p.find_last_of(L"\\/");
        return cut == std::wstring::npos ? std::wstring() : p.substr(0, cut);
    }

    inline std::wstring join(const std::wstring& dir, const std::wstring& leaf)
    {
        if (dir.empty())
            return leaf;
        std::wstring out = dir;
        if (out.back() != L'\\' && out.back() != L'/')
            out.push_back(L'\\');
        return out + leaf;
    }

    // Remote LoadLibraryW resolves relative paths against the *target's* cwd,
    // so every path handed to the target is made absolute here first.
    inline std::wstring absolute(const std::wstring& p)
    {
        if (p.empty())
            return p;
        wchar_t buffer[MAX_PATH * 2]{};
        DWORD n = GetFullPathNameW(p.c_str(), MAX_PATH * 2, buffer, nullptr);
        if (!n || n >= MAX_PATH * 2)
            return p;
        return std::wstring(buffer, n);
    }
}

inline std::wstring lower_w(std::wstring s)
{
    for (auto& c : s)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c + 32);
    return s;
}

inline std::wstring hex_u64(uint64_t value)
{
    wchar_t buffer[24]{};
    swprintf_s(buffer, L"0x%llX", static_cast<unsigned long long>(value));
    return buffer;
}
