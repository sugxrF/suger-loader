// language: C++, file: test/payload.cpp
// Verification payload: proves TLS callback + DllMain execute inside the host,
// and writes one line per stage to %TEMP%\suger_loader_test.txt.
#include <windows.h>
#include <cstdio>

#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma section(".CRT$XLB", read)

static void marker(const char* tag)
{
    wchar_t path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, path))
        return;
    lstrcatW(path, L"suger_loader_test.txt");

    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    char line[128]{};
    int len = sprintf_s(line, "%s host=%lu\n", tag, GetCurrentProcessId());
    DWORD wrote = 0;
    WriteFile(file, line, static_cast<DWORD>(len), &wrote, nullptr);
    CloseHandle(file);
}

extern "C" void NTAPI on_tls(PVOID, DWORD reason, PVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        marker("tls");
}

extern "C" __declspec(allocate(".CRT$XLB")) PIMAGE_TLS_CALLBACK tls_entry = on_tls;

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        marker("dllmain");
    return TRUE;
}
