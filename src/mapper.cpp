// language: C++, file: mapper.cpp, target: Windows 11 x64
#include "mapper.h"
#include "remote.h"
#include "resolve.h"

namespace
{
    uint32_t section_protection(uint32_t characteristics)
    {
        bool exec = (characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        bool read = (characteristics & IMAGE_SCN_MEM_READ) != 0;
        bool write = (characteristics & IMAGE_SCN_MEM_WRITE) != 0;
        if (exec && write)
            return PAGE_EXECUTE_READWRITE;
        if (exec)
            return read ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
        if (write)
            return PAGE_READWRITE;
        return read ? PAGE_READONLY : PAGE_NOACCESS;
    }

    bool apply_relocations(std::vector<uint8_t>& img, IMAGE_NT_HEADERS64* nt, uint64_t delta)
    {
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (!dir.VirtualAddress || !dir.Size)
            return delta == 0;

        uint64_t end = static_cast<uint64_t>(dir.VirtualAddress) + dir.Size;
        auto* block = reinterpret_cast<IMAGE_BASE_RELOCATION*>(img.data() + dir.VirtualAddress);
        while (reinterpret_cast<uint8_t*>(block) < img.data() + end && block->SizeOfBlock)
        {
            uint32_t count =
                (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(uint16_t);
            auto* entries = reinterpret_cast<uint16_t*>(block + 1);
            for (uint32_t i = 0; i < count; ++i)
            {
                uint16_t entry = entries[i];
                uint32_t type = entry >> 12;
                uint32_t off = entry & 0x0FFF;
                uint8_t* target = img.data() + block->VirtualAddress + off;
                switch (type)
                {
                case IMAGE_REL_BASED_ABSOLUTE:
                    break;
                case IMAGE_REL_BASED_DIR64:
                    *reinterpret_cast<uint64_t*>(target) += delta;
                    break;
                case IMAGE_REL_BASED_HIGHLOW:
                    *reinterpret_cast<uint32_t*>(target) += static_cast<uint32_t>(delta);
                    break;
                case IMAGE_REL_BASED_HIGH:
                    *reinterpret_cast<uint16_t*>(target) +=
                        static_cast<uint16_t>((delta >> 16) & 0xFFFF);
                    break;
                case IMAGE_REL_BASED_LOW:
                    *reinterpret_cast<uint16_t*>(target) += static_cast<uint16_t>(delta & 0xFFFF);
                    break;
                default:
                    return false;
                }
            }
            block = reinterpret_cast<IMAGE_BASE_RELOCATION*>(
                reinterpret_cast<uint8_t*>(block) + block->SizeOfBlock);
        }
        return true;
    }

    void widen(const char* src, wchar_t* dst, size_t chars)
    {
        size_t i = 0;
        for (; src[i] && i < chars - 1; ++i)
            dst[i] = static_cast<wchar_t>(static_cast<uint8_t>(src[i]));
        dst[i] = 0;
    }

    bool resolve_imports(HANDLE proc, std::vector<uint8_t>& img, IMAGE_NT_HEADERS64* nt,
                         map_result& res)
    {
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress)
            return true;

        auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(img.data() + dir.VirtualAddress);
        for (; desc->Name; ++desc)
        {
            const char* module = reinterpret_cast<const char*>(img.data() + desc->Name);
            wchar_t wide[80]{};
            widen(module, wide, 80);

            uint64_t target = rp_find_module(proc, wide);
            if (!target)
                target = rp_load_module(proc, wide);
            if (!target)
            {
                res.error = std::wstring(L"target is missing import module: ") + wide;
                return false;
            }
            ++res.import_modules;

            auto* by_name = desc->OriginalFirstThunk
                                ? reinterpret_cast<IMAGE_THUNK_DATA64*>(img.data() +
                                                                        desc->OriginalFirstThunk)
                                : nullptr;
            auto* iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(img.data() + desc->FirstThunk);

            for (size_t i = 0;; ++i)
            {
                uint64_t entry = by_name ? by_name[i].u1.AddressOfData : iat[i].u1.AddressOfData;
                if (!entry)
                    break;

                uint64_t resolved = 0;
                if (entry & IMAGE_ORDINAL_FLAG64)
                {
                    resolved =
                        rp_export_ordinal(proc, target, static_cast<uint16_t>(entry & 0xFFFF));
                }
                else
                {
                    auto* hint = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                        img.data() + static_cast<uint32_t>(entry));
                    resolved = rp_export(proc, target,
                                         reinterpret_cast<const char*>(hint->Name));
                    if (!resolved)
                    {
                        wchar_t fn[128]{};
                        widen(reinterpret_cast<const char*>(hint->Name), fn, 128);
                        res.error = std::wstring(L"unresolved import ") + wide + L"!" + fn;
                        return false;
                    }
                }
                if (!resolved)
                {
                    res.error = std::wstring(L"unresolved ordinal import in ") + wide;
                    return false;
                }
                iat[i].u1.Function = resolved;
                ++res.import_functions;
            }
        }
        return true;
    }
}

map_result manual_map(HANDLE proc, std::vector<uint8_t>& image, const map_options& opt)
{
    map_result res{};
    if (image.size() < sizeof(IMAGE_DOS_HEADER))
    {
        res.error = L"payload too small";
        return res;
    }

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    {
        res.error = L"payload has no MZ header";
        return res;
    }
    if (static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size())
    {
        res.error = L"payload NT headers out of range";
        return res;
    }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        res.error = L"payload is not an x64 image";
        return res;
    }
    if (!(nt->FileHeader.Characteristics & IMAGE_FILE_DLL))
    {
        res.error = L"payload is not a DLL";
        return res;
    }

    const uint64_t size_of_image = nt->OptionalHeader.SizeOfImage;
    const uint32_t size_of_headers = nt->OptionalHeader.SizeOfHeaders;
    if (size_of_image < size_of_headers || size_of_image > 0x20000000)
    {
        res.error = L"payload image size is implausible";
        return res;
    }

    uint64_t remote_base = 0;
    if (!rp_allocate(proc, &remote_base, static_cast<size_t>(size_of_image), PAGE_READWRITE,
                     nt->OptionalHeader.ImageBase))
    {
        res.error = L"remote image allocation failed";
        return res;
    }
    res.base = remote_base;

    const uint64_t delta = remote_base - nt->OptionalHeader.ImageBase;
    const bool has_relocs =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress != 0;
    if (delta != 0 && !has_relocs)
    {
        res.error = L"image has no relocations and its preferred base is taken";
        rp_release(proc, remote_base, static_cast<size_t>(size_of_image));
        return res;
    }

    std::vector<uint8_t> staged(size_of_image, 0);
    size_t header_bytes = size_of_headers < image.size() ? size_of_headers : image.size();
    memcpy(staged.data(), image.data(), header_bytes);

    nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(staged.data() +
                                               reinterpret_cast<IMAGE_DOS_HEADER*>(staged.data())
                                                   ->e_lfanew);
    auto* section = IMAGE_FIRST_SECTION(nt);
    for (uint32_t i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
    {
        if (!section->SizeOfRawData)
            continue;
        uint64_t dst = section->VirtualAddress;
        uint64_t src = section->PointerToRawData;
        uint64_t len = section->SizeOfRawData;
        if (dst + len > staged.size() || src + len > image.size())
        {
            res.error = L"payload section exceeds image bounds";
            rp_release(proc, remote_base, static_cast<size_t>(size_of_image));
            return res;
        }
        memcpy(staged.data() + dst, image.data() + src, static_cast<size_t>(len));
    }

    if (!apply_relocations(staged, nt, delta))
    {
        res.error = L"relocation processing failed";
        rp_release(proc, remote_base, static_cast<size_t>(size_of_image));
        return res;
    }

    if (!resolve_imports(proc, staged, nt, res))
    {
        rp_release(proc, remote_base, static_cast<size_t>(size_of_image));
        return res;
    }

    if (!rp_write(proc, remote_base, staged.data(), staged.size()))
    {
        res.error = L"image write into target failed";
        rp_release(proc, remote_base, static_cast<size_t>(size_of_image));
        return res;
    }

    // Header page, then each section at its declared protection.
    rp_protect(proc, remote_base, size_of_headers, PAGE_READONLY, nullptr);
    section = IMAGE_FIRST_SECTION(nt);
    for (uint32_t i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
    {
        if (!section->Misc.VirtualSize)
            continue;
        rp_protect(proc, remote_base + section->VirtualAddress, section->Misc.VirtualSize,
                   section_protection(section->Characteristics), nullptr);
    }

    auto& a = api::get();
    a.nt_flush(proc, reinterpret_cast<void*>(remote_base), staged.size());

    // TLS callbacks must execute inside the target: they touch their own
    // relocated globals, which are meaningless in our address space.
    const auto& tls_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (opt.run_tls && tls_dir.VirtualAddress)
    {
        auto* tls = reinterpret_cast<IMAGE_TLS_DIRECTORY64*>(staged.data() + tls_dir.VirtualAddress);
        if (tls->AddressOfCallBacks)
        {
            for (int i = 0; i < 64; ++i)
            {
                uint64_t callback = 0;
                uint64_t slot = tls->AddressOfCallBacks + i * sizeof(uint64_t);
                if (slot < remote_base || slot + sizeof(uint64_t) > remote_base + size_of_image)
                    break;
                uint64_t local_off = slot - remote_base;
                memcpy(&callback, staged.data() + local_off, sizeof callback);
                if (!callback)
                    break;
                if (!rp_call(proc, callback, remote_base, 15000, nullptr))
                {
                    res.error = L"a TLS callback did not complete";
                    return res;
                }
                res.tls_ran = true;
                ++res.tls_callbacks;
            }
        }
    }

    uint64_t entry = nt->OptionalHeader.AddressOfEntryPoint
                         ? remote_base + nt->OptionalHeader.AddressOfEntryPoint
                         : 0;
    if (entry)
    {
        // Capture what DllMain actually returned; the thread status is a
        // different value and must not be mistaken for it.
        uint64_t entry_result = 0;
        NTSTATUS thread_status = 0;
        if (!rp_call_ret(proc, entry, remote_base, 30000, &thread_status, &entry_result))
        {
            res.error = L"DllMain did not complete within 30s";
            return res;
        }
        res.dll_main_status = static_cast<NTSTATUS>(entry_result & 0xFFFFFFFFu);
        res.dll_main_ran = true;
    }

    // Erase the mapped headers once initialisation is done: no MZ, no section
    // table, no import descriptors left for a memory scanner to key on.
    if (opt.wipe_headers)
    {
        // The header page is PAGE_READONLY at this point; NtWriteVirtualMemory
        // needs it writable, so open it up, zero it, then lock it back down.
        std::vector<uint8_t> zeros(size_of_headers, 0);
        if (rp_protect(proc, remote_base, size_of_headers, PAGE_READWRITE, nullptr) &&
            rp_write(proc, remote_base, zeros.data(), zeros.size()))
        {
            rp_protect(proc, remote_base, size_of_headers, PAGE_READONLY, nullptr);
            res.headers_wiped = true;
        }
    }

    SecureZeroMemory(staged.data(), staged.size());
    res.ok = true;
    return res;
}
