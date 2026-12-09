// language: C++, file: inject.h, target: Windows 11 x64
#pragma once
#include "common.h"

enum class log_level
{
    info,
    ok,
    warn,
    err
};

using log_sink = std::function<void(log_level, const std::wstring&)>;

struct inject_options
{
    DWORD pid = 0;
    std::wstring dll_path;
    bool manual = true;       // manual map; otherwise remote LoadLibraryW
    bool wipe_headers = true; // zero the header page after initialisation
    bool run_tls = true;      // dispatch TLS callbacks before DllMain
};

struct process_row
{
    DWORD pid = 0;
    std::wstring name;
    bool x64 = true;
    bool has_window = false; // owns a visible, non-cloaked top-level window
};

namespace engine
{
// Runs on a worker thread. Every step reports through sink.
bool run(const inject_options& opt, const log_sink& sink);

bool enumerate(std::vector<process_row>& out);

// Header-only validation, used by the UI and the --check switch.
bool inspect(const std::wstring& dll_path, std::wstring& error, std::wstring& module_name,
             size_t& bytes, std::wstring& summary);

bool is_admin();
bool relaunch_admin();
}
