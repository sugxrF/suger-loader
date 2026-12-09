// language: C++, file: resolve.h, target: Windows 11 x64
#pragma once
#include "common.h"

// Walk the local PEB module list. Name is hashed lowercase, basename only.
uintptr_t module_base(uint32_t name_hash);

// Resolve by export name hash / ordinal from an already mapped module.
uintptr_t proc_hash(uintptr_t module, uint32_t fn_hash);
uintptr_t proc_ordinal(uintptr_t module, uint16_t ordinal);
