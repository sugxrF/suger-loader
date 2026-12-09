// language: C++, file: remote.h, target: Windows 11 x64
#pragma once
#include "common.h"

struct remote_module
{
    uint64_t base = 0;
    uint32_t size = 0;
    wchar_t name[80]{};
};

bool rp_read(HANDLE proc, uint64_t addr, void* buf, size_t len);
bool rp_write(HANDLE proc, uint64_t addr, const void* buf, size_t len);

bool rp_allocate(HANDLE proc, uint64_t* addr, size_t len, uint32_t protect, uint64_t hint);
bool rp_release(HANDLE proc, uint64_t addr, size_t len);
bool rp_protect(HANDLE proc, uint64_t addr, size_t len, uint32_t protect, uint32_t* old);

bool rp_modules(HANDLE proc, std::vector<remote_module>& out);
uint64_t rp_find_module(HANDLE proc, const wchar_t* dll_name);

// Loads a module inside the target and returns its base once it appears.
uint64_t rp_load_module(HANDLE proc, const wchar_t* dll_name);

// Directories searched before the system path when a payload import is not
// already present in the target (loader folder, payload folder, runtime/).
void rp_add_search_root(const std::wstring& dir);

// Remote export lookup; the module's export directory is read out of the target.
uint64_t rp_export(HANDLE proc, uint64_t module, const char* fn_name);
uint64_t rp_export_ordinal(HANDLE proc, uint64_t module, uint16_t ordinal);

// Spawn a thread at fn(param) inside the target. Times out without killing it.
bool rp_call(HANDLE proc, uint64_t fn, uint64_t param, DWORD timeout_ms, NTSTATUS* status);

// Same, but captures the callee's return value.
bool rp_call_ret(HANDLE proc, uint64_t fn, uint64_t param, DWORD timeout_ms, NTSTATUS* status,
                 uint64_t* result);
