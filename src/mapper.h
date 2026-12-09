// language: C++, file: mapper.h, target: Windows 11 x64
#pragma once
#include "common.h"

struct map_options
{
    bool run_tls = true;       // dispatch TLS callbacks inside the target
    bool wipe_headers = true;  // zero the PE header page after initialisation
};

struct map_result
{
    bool ok = false;
    uint64_t base = 0;
    bool tls_ran = false;
    int tls_callbacks = 0;
    bool dll_main_ran = false;
    NTSTATUS dll_main_status = 0;
    bool headers_wiped = false;
    int import_modules = 0;
    int import_functions = 0;
    std::wstring error;
};

// Reflective map of an x64 DLL image into proc. The image is decrypted in
// memory only; nothing is written to disk by this stage.
map_result manual_map(HANDLE proc, std::vector<uint8_t>& image, const map_options& opt);
