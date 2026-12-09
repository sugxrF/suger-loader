// language: C++, file: resolve.cpp, target: Windows 11 x64
// PEB walk + export table parsing, so the loader's own import directory never
// names the APIs it calls. GUI code uses user32/gdi32 directly; everything
// that touches the target process goes through here.
#include "resolve.h"

namespace
{
    struct peb_ldr
    {
        uint32_t length;
        uint32_t initialised;
        void* ss_handle;
        LIST_ENTRY in_load;
        LIST_ENTRY in_memory;
        LIST_ENTRY in_init;
    };

    struct ldr_entry
    {
        LIST_ENTRY in_load;        // +0x00
        LIST_ENTRY in_memory;      // +0x10
        LIST_ENTRY in_init;        // +0x20
        void* dll_base;            // +0x30
        void* entry_point;         // +0x38
        uint32_t size_of_image;    // +0x40
        uint32_t pad;
        uint16_t full_name_len;
        uint16_t full_name_max;
        uint32_t pad2;
        wchar_t* full_name;        // +0x48
        uint16_t base_name_len;    // +0x50
        uint16_t base_name_max;
        uint32_t pad3;
        wchar_t* base_name;        // +0x58
    };

    uintptr_t read_peb()
    {
        return static_cast<uintptr_t>(__readgsqword(0x60));
    }

    uint32_t hash_wide_ci(const wchar_t* s)
    {
        uint32_t h = 0x811C9DC5u;
        for (; *s; ++s)
        {
            wchar_t c = *s;
            if (c >= L'A' && c <= L'Z')
                c = static_cast<wchar_t>(c + 32);
            h = (h ^ static_cast<uint32_t>(c)) * 0x01000193u;
        }
        return h;
    }

    void* forward_target(const char* dotted)
    {
        // "KERNEL32.Sleep" -> resolve module then name.
        char module[64]{};
        char fn[128]{};
        const char* dot = dotted;
        while (*dot && *dot != '.')
            ++dot;
        size_t ml = static_cast<size_t>(dot - dotted);
        if (ml >= sizeof(module) || !*dot)
            return nullptr;
        for (size_t i = 0; i < ml; ++i)
            module[i] = dotted[i];
        for (size_t i = 0; dot[1 + i] && i < sizeof(fn) - 1; ++i)
            fn[i] = dot[1 + i];

        // Exports may forward without an extension.
        char full[80]{};
        size_t n = 0;
        for (; module[n] && n < sizeof(full) - 5; ++n)
            full[n] = module[n];
        if (!(n > 4 && full[n - 4] == '.' && (full[n - 3] | 0x20) == 'd'))
        {
            full[n++] = '.';
            full[n++] = 'd';
            full[n++] = 'l';
            full[n++] = 'l';
            full[n] = 0;
        }
        uintptr_t mod = module_base(fnv1a_ascii_lower(full));
        if (!mod)
            return nullptr;
        return reinterpret_cast<void*>(proc_hash(mod, fnv1a(fn)));
    }
}

uintptr_t module_base(uint32_t name_hash)
{
    uintptr_t peb = read_peb();
    auto* ldr = *reinterpret_cast<peb_ldr**>(peb + 0x18);
    if (!ldr)
        return 0;
    LIST_ENTRY* head = &ldr->in_memory;
    for (LIST_ENTRY* it = head->Flink; it != head; it = it->Flink)
    {
        auto* entry = reinterpret_cast<ldr_entry*>(reinterpret_cast<uint8_t*>(it) - 0x10);
        if (!entry->base_name)
            continue;
        if (hash_wide_ci(entry->base_name) == name_hash)
            return reinterpret_cast<uintptr_t>(entry->dll_base);
    }
    return 0;
}

uintptr_t proc_hash(uintptr_t module, uint32_t fn_hash)
{
    if (!module)
        return 0;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return 0;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || !dir.Size)
        return 0;
    auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(module + dir.VirtualAddress);
    auto* names = reinterpret_cast<uint32_t*>(module + exp->AddressOfNames);
    auto* ordinals = reinterpret_cast<uint16_t*>(module + exp->AddressOfNameOrdinals);
    auto* functions = reinterpret_cast<uint32_t*>(module + exp->AddressOfFunctions);

    for (uint32_t i = 0; i < exp->NumberOfNames; ++i)
    {
        const char* name = reinterpret_cast<const char*>(module + names[i]);
        if (fnv1a(name) != fn_hash)
            continue;
        uint32_t rva = functions[ordinals[i]];
        if (rva >= dir.VirtualAddress && rva < dir.VirtualAddress + dir.Size)
        {
            auto* fwd = reinterpret_cast<const char*>(module + rva);
            return reinterpret_cast<uintptr_t>(forward_target(fwd));
        }
        return module + rva;
    }
    return 0;
}

uintptr_t proc_ordinal(uintptr_t module, uint16_t ordinal)
{
    if (!module)
        return 0;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return 0;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress)
        return 0;
    auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(module + dir.VirtualAddress);
    auto* functions = reinterpret_cast<uint32_t*>(module + exp->AddressOfFunctions);
    if (ordinal < exp->Base || ordinal - exp->Base >= exp->NumberOfFunctions)
        return 0;
    uint32_t rva = functions[ordinal - exp->Base];
    if (rva >= dir.VirtualAddress && rva < dir.VirtualAddress + dir.Size)
        return reinterpret_cast<uintptr_t>(
            forward_target(reinterpret_cast<const char*>(module + rva)));
    return module + rva;
}

namespace api
{
    table& get()
    {
        static table t = []
        {
            table r{};
            uintptr_t k32 = module_base(HN("kernel32.dll"));
            uintptr_t ntdll = module_base(HN("ntdll.dll"));
            uintptr_t shell = module_base(HN("shell32.dll"));

            r.open_process = reinterpret_cast<p_open_process>(proc_hash(k32, H("OpenProcess")));
            r.close_handle = reinterpret_cast<p_close_handle>(proc_hash(k32, H("CloseHandle")));
            r.wait = reinterpret_cast<p_wait>(proc_hash(k32, H("WaitForSingleObject")));
            r.snapshot =
                reinterpret_cast<p_create_snapshot>(proc_hash(k32, H("CreateToolhelp32Snapshot")));
            r.process_first =
                reinterpret_cast<p_process32_first>(proc_hash(k32, H("Process32FirstW")));
            r.process_next =
                reinterpret_cast<p_process32_next>(proc_hash(k32, H("Process32NextW")));

            r.nt_allocate = reinterpret_cast<p_nt_allocate>(
                proc_hash(ntdll, H("NtAllocateVirtualMemory")));
            r.nt_free = reinterpret_cast<p_nt_free>(proc_hash(ntdll, H("NtFreeVirtualMemory")));
            r.nt_write = reinterpret_cast<p_nt_write>(proc_hash(ntdll, H("NtWriteVirtualMemory")));
            r.nt_read = reinterpret_cast<p_nt_read>(proc_hash(ntdll, H("NtReadVirtualMemory")));
            r.nt_protect =
                reinterpret_cast<p_nt_protect>(proc_hash(ntdll, H("NtProtectVirtualMemory")));
            r.nt_flush =
                reinterpret_cast<p_nt_flush>(proc_hash(ntdll, H("NtFlushInstructionCache")));
            r.nt_query = reinterpret_cast<p_nt_query_info>(
                proc_hash(ntdll, H("NtQueryInformationProcess")));
            r.nt_thread =
                reinterpret_cast<p_nt_create_thread>(proc_hash(ntdll, H("NtCreateThreadEx")));

            r.is_admin = reinterpret_cast<p_is_user_admin>(proc_hash(shell, H("IsUserAnAdmin")));
            r.shell_execute =
                reinterpret_cast<p_shell_execute>(proc_hash(shell, H("ShellExecuteW")));
            return r;
        }();
        return t;
    }
}
