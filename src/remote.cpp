// language: C++, file: remote.cpp, target: Windows 11 x64
// Everything here runs against the target's address space through ntdll calls
// resolved by hash. No OpenProcess/ReadProcessMemory symbols in our IAT.
#include "remote.h"
#include "resolve.h"

namespace
{
    struct process_basic_info
    {
        void* reserved1;
        void* peb_base;
        void* reserved2;
        uintptr_t pid;
        uintptr_t parent_pid;
        uint32_t handle_count;
    };

    // PEB_LDR_DATA: Length, Initialized, SsHandle, then three list heads.
    constexpr uint64_t k_peb_ldr = 0x18;
    constexpr uint64_t k_ldr_in_memory = 0x20;
    constexpr uint64_t k_entry_dll_base = 0x30;
    constexpr uint64_t k_entry_size_of_image = 0x40;
    constexpr uint64_t k_entry_base_name = 0x58;

    std::vector<std::wstring> g_roots;

    bool starts_with_ci(const wchar_t* s, const wchar_t* prefix)
    {
        for (; *prefix; ++s, ++prefix)
        {
            wchar_t a = *s;
            wchar_t b = *prefix;
            if (a >= L'A' && a <= L'Z')
                a = static_cast<wchar_t>(a + 32);
            if (b >= L'A' && b <= L'Z')
                b = static_cast<wchar_t>(b + 32);
            if (!a || a != b)
                return false;
        }
        return true;
    }

    bool ends_with_ci(const wchar_t* s, const wchar_t* suffix)
    {
        size_t n = 0;
        size_t m = 0;
        for (; s[n]; ++n)
        {
        }
        for (; suffix[m]; ++m)
        {
        }
        if (m > n)
            return false;
        return starts_with_ci(s + (n - m), suffix);
    }

    bool file_exists(const std::wstring& p)
    {
        DWORD attr = GetFileAttributesW(p.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
    }

    void* remote_export(HANDLE proc, uint64_t base, const char* fn_name, int depth);

    bool read_unicode(HANDLE proc, uint64_t addr, wchar_t* out, size_t out_chars)
    {
        uint16_t len = 0;
        if (!rp_read(proc, addr + 0x00, &len, sizeof len))
            return false;
        uint64_t buffer = 0;
        if (!rp_read(proc, addr + 0x08, &buffer, sizeof buffer))
            return false;
        if (!buffer || len == 0)
            return false;
        size_t chars = len / sizeof(wchar_t);
        if (chars >= out_chars)
            chars = out_chars - 1;
        if (!rp_read(proc, buffer, out, chars * sizeof(wchar_t)))
            return false;
        out[chars] = 0;
        return true;
    }

    uint64_t push_wide_string(HANDLE proc, const wchar_t* s)
    {
        size_t chars = 0;
        for (; s[chars]; ++chars)
        {
        }
        const size_t bytes = (chars + 1) * sizeof(wchar_t);
        uint64_t addr = 0;
        if (!rp_allocate(proc, &addr, bytes, PAGE_READWRITE, 0))
            return 0;
        if (!rp_write(proc, addr, s, bytes))
        {
            rp_release(proc, addr, bytes);
            return 0;
        }
        return addr;
    }
}

void rp_add_search_root(const std::wstring& dir)
{
    if (dir.empty())
        return;
    std::wstring norm = dir;
    while (!norm.empty() && (norm.back() == L'\\' || norm.back() == L'/'))
        norm.pop_back();
    if (norm.empty())
        return;
    for (const auto& existing : g_roots)
        if (lower_w(existing) == lower_w(norm))
            return;
    g_roots.push_back(norm);
}

bool rp_read(HANDLE proc, uint64_t addr, void* buf, size_t len)
{
    auto& a = api::get();
    SIZE_T got = 0;
    return NT_SUCCESS(a.nt_read(proc, reinterpret_cast<const void*>(addr), buf, len, &got)) &&
           got == len;
}

bool rp_write(HANDLE proc, uint64_t addr, const void* buf, size_t len)
{
    auto& a = api::get();
    SIZE_T put = 0;
    return NT_SUCCESS(a.nt_write(proc, reinterpret_cast<void*>(addr), buf, len, &put)) && put == len;
}

bool rp_allocate(HANDLE proc, uint64_t* addr, size_t len, uint32_t protect, uint64_t hint)
{
    auto& a = api::get();
    if (hint)
    {
        // Preferred base first: images without a relocation table only load there.
        void* base = reinterpret_cast<void*>(hint);
        SIZE_T size = len;
        NTSTATUS s = a.nt_allocate(proc, &base, 0, &size, MEM_COMMIT | MEM_RESERVE, protect);
        if (NT_SUCCESS(s) && reinterpret_cast<uint64_t>(base) == hint)
        {
            *addr = hint;
            return true;
        }
        if (NT_SUCCESS(s) && base)
        {
            void* undo = base;
            SIZE_T undo_size = 0;
            a.nt_free(proc, &undo, &undo_size, MEM_RELEASE);
        }
    }

    void* base = nullptr;
    SIZE_T size = len;
    NTSTATUS s = a.nt_allocate(proc, &base, 0, &size, MEM_COMMIT | MEM_RESERVE, protect);
    if (!NT_SUCCESS(s) || !base)
        return false;
    *addr = reinterpret_cast<uint64_t>(base);
    return true;
}

bool rp_release(HANDLE proc, uint64_t addr, size_t len)
{
    auto& a = api::get();
    void* base = reinterpret_cast<void*>(addr);
    SIZE_T size = len;
    return NT_SUCCESS(a.nt_free(proc, &base, &size, MEM_RELEASE));
}

bool rp_protect(HANDLE proc, uint64_t addr, size_t len, uint32_t protect, uint32_t* old)
{
    auto& a = api::get();
    void* base = reinterpret_cast<void*>(addr);
    SIZE_T size = len;
    ULONG previous = 0;
    NTSTATUS s = a.nt_protect(proc, &base, &size, protect, &previous);
    if (old)
        *old = previous;
    return NT_SUCCESS(s);
}

bool rp_modules(HANDLE proc, std::vector<remote_module>& out)
{
    auto& a = api::get();
    out.clear();

    process_basic_info pbi{};
    ULONG got = 0;
    if (!NT_SUCCESS(a.nt_query(proc, 0, &pbi, sizeof pbi, &got)) || !pbi.peb_base)
        return false;

    uint64_t ldr = 0;
    if (!rp_read(proc, reinterpret_cast<uint64_t>(pbi.peb_base) + k_peb_ldr, &ldr, sizeof ldr))
        return false;
    if (!ldr)
        return false;

    uint64_t head = ldr + k_ldr_in_memory;
    uint64_t first = 0;
    if (!rp_read(proc, head, &first, sizeof first))
        return false;

    uint64_t it = first;
    for (int guard = 0; guard < 2048 && it && it != head; ++guard)
    {
        // InMemoryOrderLinks is at LDR_DATA_TABLE_ENTRY + 0x10 on x64.
        uint64_t entry = it - 0x10;
        remote_module m{};
        if (!rp_read(proc, entry + k_entry_dll_base, &m.base, sizeof m.base) ||
            !rp_read(proc, entry + k_entry_size_of_image, &m.size, sizeof m.size) ||
            !read_unicode(proc, entry + k_entry_base_name, m.name, 79))
            break;
        if (m.base)
            out.push_back(m);
        uint64_t next = 0;
        if (!rp_read(proc, it, &next, sizeof next))
            break;
        it = next;
    }
    return !out.empty();
}

uint64_t rp_find_module(HANDLE proc, const wchar_t* dll_name)
{
    std::vector<remote_module> mods;
    if (!rp_modules(proc, mods))
        return 0;

    // Windows maps Visual C/C++ API-set contract DLL names to ucrtbase.dll.
    if (starts_with_ci(dll_name, L"api-ms-win-crt-"))
    {
        for (const auto& m : mods)
        {
            if (lower_w(m.name) == L"ucrtbase.dll")
                return m.base;
        }
    }

    const std::wstring want = lower_w(dll_name);
    for (const auto& m : mods)
    {
        if (lower_w(m.name) == want)
            return m.base;
    }
    return 0;
}

bool rp_call_ret(HANDLE proc, uint64_t fn, uint64_t param, DWORD timeout_ms, NTSTATUS* status,
                 uint64_t* result)
{
    auto& a = api::get();
    if (status)
        *status = 0;
    if (result)
        *result = 0;
    if (!fn)
        return false;

    uint64_t stub = 0;
    if (!rp_allocate(proc, &stub, 0x1000, PAGE_EXECUTE_READWRITE, 0))
        return false;
    const uint64_t out_slot = stub + 0x800;

    // x64 ABI discipline matters here: sub rsp,0x28 gives the callee its shadow
    // space and the 16-byte alignment its movaps instructions assume.
    // The return value is stored to a slot we read back across the boundary.
    uint8_t code[80]{};
    size_t p = 0;
    auto emit_movabs = [&](uint8_t reg_opcode, uint64_t value)
    {
        code[p++] = 0x48;
        code[p++] = reg_opcode;
        for (int i = 0; i < 8; ++i)
            code[p++] = static_cast<uint8_t>(value >> (8 * i));
    };

    // mov rax, fn
    code[p++] = 0x48;
    code[p++] = 0xB8;
    for (int i = 0; i < 8; ++i)
        code[p++] = static_cast<uint8_t>(fn >> (8 * i));
    // mov rcx, param
    code[p++] = 0x48;
    code[p++] = 0xB9;
    for (int i = 0; i < 8; ++i)
        code[p++] = static_cast<uint8_t>(param >> (8 * i));
    code[p++] = 0xBA;
    code[p++] = 0x01;
    code[p++] = 0x00;
    code[p++] = 0x00;
    code[p++] = 0x00;
    code[p++] = 0x45;
    code[p++] = 0x31;
    code[p++] = 0xC0;  // xor r8d, r8d
    code[p++] = 0x48;
    code[p++] = 0x83;
    code[p++] = 0xEC;
    code[p++] = 0x28;
    code[p++] = 0xFF;
    code[p++] = 0xD0;
    code[p++] = 0x48;
    code[p++] = 0x83;
    code[p++] = 0xC4;
    code[p++] = 0x28;
    // mov rdx, out_slot / mov [rdx], rax
    emit_movabs(0xBA, out_slot);
    code[p++] = 0x48;
    code[p++] = 0x89;
    code[p++] = 0x02;

    uint64_t exit_thread = 0;
    {
        uint64_t k32 = rp_find_module(proc, L"kernel32.dll");
        if (k32)
            exit_thread = rp_export(proc, k32, "ExitThread");
    }
    if (exit_thread)
    {
        code[p++] = 0x31;
        code[p++] = 0xC9;
        emit_movabs(0xB8, exit_thread);
        code[p++] = 0x48;
        code[p++] = 0x83;
        code[p++] = 0xEC;
        code[p++] = 0x28;
        code[p++] = 0xFF;
        code[p++] = 0xD0;
    }
    code[p++] = 0xCC;

    if (!rp_write(proc, stub, code, sizeof code))
    {
        rp_release(proc, stub, 0x1000);
        return false;
    }

    HANDLE thread = nullptr;
    NTSTATUS s = a.nt_thread(&thread, THREAD_ALL_ACCESS, nullptr, proc,
                             reinterpret_cast<void*>(stub), nullptr, 0, 0, 0, 0, nullptr);
    if (status)
        *status = s;
    if (!NT_SUCCESS(s) || !thread)
    {
        rp_release(proc, stub, 0x1000);
        return false;
    }

    DWORD waited = a.wait(thread, timeout_ms);
    a.close_handle(thread);
    if (waited != WAIT_OBJECT_0)
        return false;

    if (result)
        rp_read(proc, out_slot, result, sizeof(*result));

    rp_release(proc, stub, 0x1000);
    return true;
}

bool rp_call(HANDLE proc, uint64_t fn, uint64_t param, DWORD timeout_ms, NTSTATUS* status)
{
    return rp_call_ret(proc, fn, param, timeout_ms, status, nullptr);
}

uint64_t rp_load_module(HANDLE proc, const wchar_t* dll_name)
{
    uint64_t existing = rp_find_module(proc, dll_name);
    if (existing)
        return existing;
    auto& a = api::get();

    const bool crt_contract = starts_with_ci(dll_name, L"api-ms-win-crt-");

    uint64_t k32 = rp_find_module(proc, L"kernel32.dll");
    if (!k32)
        return 0;
    uint64_t load_library = rp_export(proc, k32, "LoadLibraryW");
    if (!load_library)
        return 0;
    uint64_t set_dll_dir = rp_export(proc, k32, "SetDllDirectoryW");

    wchar_t image_path[MAX_PATH]{};
    {
        process_basic_info pbi{};
        ULONG got = 0;
        if (NT_SUCCESS(a.nt_query(proc, 0, &pbi, sizeof pbi, &got)) && pbi.peb_base)
        {
            uint64_t process_params = 0;
            if (rp_read(proc, reinterpret_cast<uint64_t>(pbi.peb_base) + 0x20, &process_params,
                        sizeof process_params) &&
                process_params)
            {
                read_unicode(proc, process_params + 0x60, image_path, MAX_PATH);
            }
        }
    }

    auto attempt = [&](const wchar_t* candidate) -> uint64_t
    {
        size_t chars = 0;
        for (; candidate[chars]; ++chars)
        {
        }
        size_t bytes = (chars + 1) * sizeof(wchar_t);
        uint64_t arg = 0;
        if (!rp_allocate(proc, &arg, bytes, PAGE_READWRITE, 0))
            return 0;
        if (!rp_write(proc, arg, candidate, bytes))
        {
            rp_release(proc, arg, bytes);
            return 0;
        }
        uint64_t handle = 0;
        rp_call_ret(proc, load_library, arg, 30000, nullptr, &handle);
        rp_release(proc, arg, bytes);
        return handle;
    };

    // A module loaded from outside the process search path only resolves its
    // own imports against that folder when the folder is on the list.
    auto attempt_absolute = [&](const std::wstring& candidate) -> uint64_t
    {
        if (!file_exists(candidate))
            return 0;
        const std::wstring folder = path::directory(candidate);
        if (folder.empty())
            return 0;

        uint64_t folder_arg = set_dll_dir ? push_wide_string(proc, folder.c_str()) : 0;
        if (folder_arg)
            rp_call(proc, set_dll_dir, folder_arg, 10000, nullptr);

        uint64_t handle = attempt(candidate.c_str());

        if (folder_arg)
        {
            uint64_t blank = push_wide_string(proc, L"");
            if (blank)
            {
                rp_call(proc, set_dll_dir, blank, 10000, nullptr);
                rp_release(proc, blank, sizeof(wchar_t));
            }
            rp_release(proc, folder_arg, (folder.size() + 1) * sizeof(wchar_t));
        }
        return handle;
    };

    const std::wstring name = dll_name;
    const bool absolute = name.find_first_of(L"\\/") != std::wstring::npos;

    uint64_t base = absolute ? attempt_absolute(name) : 0;

    // Visual C runtime API-set contracts are implemented by ucrtbase.dll.
    if (!base && crt_contract)
        base = attempt(L"ucrtbase.dll");

    // Payload-local dependencies first: the loader folder and any registered
    // runtime folder, so a payload does not need the host to have them.
    if (!base)
    {
        for (const auto& root : g_roots)
        {
            base = attempt_absolute(path::join(root, name));
            if (base)
                break;
        }
    }

    if (!base)
        base = attempt(dll_name);
    if (base || absolute)
        return base;

    if (image_path[0])
    {
        base = attempt_absolute(path::join(path::directory(image_path), name));
        if (base)
            return base;
    }

    wchar_t system_dir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(system_dir, MAX_PATH);
    if (n && n < MAX_PATH)
    {
        base = attempt_absolute(path::join(system_dir, crt_contract ? L"ucrtbase.dll" : name));
        if (base)
            return base;
    }

    // The load can still be in flight behind a loader lock; give it a moment.
    for (int i = 0; i < 40; ++i)
    {
        uint64_t found = rp_find_module(proc, dll_name);
        if (found)
            return found;
        Sleep(50);
    }
    return 0;
}

namespace
{
    void* remote_export(HANDLE proc, uint64_t base, const char* fn_name, int depth)
    {
        uint32_t want = fnv1a(fn_name);
        IMAGE_DOS_HEADER dos{};
        if (!rp_read(proc, base, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
            return nullptr;
        IMAGE_NT_HEADERS64 nt{};
        if (!rp_read(proc, base + dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE)
            return nullptr;
        const auto& ed = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!ed.VirtualAddress || ed.Size < sizeof(IMAGE_EXPORT_DIRECTORY) || ed.Size > 0x400000)
            return nullptr;

        std::vector<uint8_t> buf(ed.Size);
        if (!rp_read(proc, base + ed.VirtualAddress, buf.data(), buf.size()))
            return nullptr;

        auto* dir = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(buf.data());
        auto within = [&](uint32_t rva, size_t need) -> bool
        {
            return rva >= ed.VirtualAddress &&
                   static_cast<uint64_t>(rva) + need <= ed.VirtualAddress + ed.Size;
        };
        auto fix = [&](uint32_t rva) { return buf.data() + (rva - ed.VirtualAddress); };

        if (!within(dir->AddressOfNames, sizeof(uint32_t)) ||
            !within(dir->AddressOfNameOrdinals, sizeof(uint16_t)) ||
            !within(dir->AddressOfFunctions, sizeof(uint32_t)))
            return nullptr;

        auto* names = reinterpret_cast<uint32_t*>(fix(dir->AddressOfNames));
        auto* ords = reinterpret_cast<uint16_t*>(fix(dir->AddressOfNameOrdinals));
        auto* funcs = reinterpret_cast<uint32_t*>(fix(dir->AddressOfFunctions));

        for (uint32_t i = 0; i < dir->NumberOfNames; ++i)
        {
            if (!within(names[i], 2))
                continue;
            const char* name = reinterpret_cast<const char*>(fix(names[i]));
            if (fnv1a(name) != want)
                continue;
            uint16_t ord = ords[i];
            if (ord >= dir->NumberOfFunctions)
                return nullptr;
            uint32_t rva = funcs[ord];
            if (within(rva, 4))
            {
                if (depth > 2)
                    return nullptr;
                const char* dotted = reinterpret_cast<const char*>(fix(rva));
                char module[64]{};
                char fn[128]{};
                const char* dot = dotted;
                while (*dot && *dot != '.')
                    ++dot;
                size_t ml = static_cast<size_t>(dot - dotted);
                if (!*dot || ml >= sizeof module)
                    return nullptr;
                for (size_t k = 0; k < ml; ++k)
                    module[k] = dotted[k];
                for (size_t k = 0; dot[1 + k] && k < sizeof fn - 1; ++k)
                    fn[k] = dot[1 + k];

                char full[80]{};
                size_t n = 0;
                for (; module[n] && n < sizeof full - 5; ++n)
                    full[n] = module[n];
                if (!(n > 4 && full[n - 4] == '.' && (full[n - 3] | 0x20) == 'd'))
                {
                    full[n++] = '.';
                    full[n++] = 'd';
                    full[n++] = 'l';
                    full[n++] = 'l';
                    full[n] = 0;
                }
                wchar_t wide[80]{};
                for (size_t k = 0; k < n; ++k)
                    wide[k] = static_cast<wchar_t>(full[k]);
                uint64_t target_mod = rp_load_module(proc, wide);
                if (!target_mod)
                    return nullptr;
                return remote_export(proc, target_mod, fn, depth + 1);
            }
            return reinterpret_cast<void*>(base + rva);
        }
        return nullptr;
    }
}

uint64_t rp_export(HANDLE proc, uint64_t module, const char* fn_name)
{
    return reinterpret_cast<uint64_t>(remote_export(proc, module, fn_name, 0));
}

uint64_t rp_export_ordinal(HANDLE proc, uint64_t base, uint16_t ordinal)
{
    IMAGE_DOS_HEADER dos{};
    if (!rp_read(proc, base, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    IMAGE_NT_HEADERS64 nt{};
    if (!rp_read(proc, base + dos.e_lfanew, &nt, sizeof nt))
        return 0;
    const auto& ed = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!ed.VirtualAddress)
        return 0;
    IMAGE_EXPORT_DIRECTORY dir{};
    if (!rp_read(proc, base + ed.VirtualAddress, &dir, sizeof dir))
        return 0;
    if (ordinal < dir.Base || ordinal - dir.Base >= dir.NumberOfFunctions)
        return 0;
    uint32_t rva = 0;
    if (!rp_read(proc, base + dir.AddressOfFunctions + (ordinal - dir.Base) * sizeof(uint32_t), &rva,
                 sizeof rva))
        return 0;
    return base + rva;
}
