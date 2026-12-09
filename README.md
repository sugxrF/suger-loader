# suger-loader

Universal x64 DLL injector. Any x64 DLL into any x64 process, from one dark
window — or from the command line when you want a script to do it.

Two load paths: reflective manual mapping (no `LoadLibrary`, no module in the
PEB list, headers erased after initialisation) and classic remote
`LoadLibraryW` for the payloads that need to be registered as a real module.

![window](docs/screenshot.png)

## What it does

- Lists every process with pid and architecture; filters as you type.
- Manual map: allocate at the preferred base, apply relocations, resolve the
  import table against the target's *own* module list, write, protect, run TLS
  callbacks, run `DllMain`, then zero the header page.
- Import fallbacks: payload folder → loader folder → `runtime\` → system32, so
  a payload that needs the VC++ runtime works on a host that never installed it.
- Optional TLS dispatch and header wiping, on by default.
- Loader-side API surface is resolved by FNV-1a hashes over the PEB and export
  tables; `OpenProcess`/`NtWriteVirtualMemory` never appear in the loader's IAT.
- Dark title bar, per-monitor DPI, drag & drop a DLL onto the window.

## Build

```
build.bat
```

Needs Visual Studio (VS 2022+) with the C++ workload. Output: `bin\suger-loader.exe`.
CMake works too:

```
cmake -B build -A x64 && cmake --build build --config Release
```

## Use

```
suger-loader.exe                          open the window
suger-loader.exe payload.dll              open the window with a payload loaded
suger-loader.exe --list                   print processes and exit
suger-loader.exe --check payload.dll      validate a payload and exit
suger-loader.exe --inject <pid> <dll>     inject without the window
```

Switches: `--lib` (remote `LoadLibraryW`), `--no-wipe` (keep PE headers),
`--no-tls` (skip TLS callbacks).

The window needs equal or higher integrity than the target. Press **ELEVATE**
if the target runs as administrator. Injecting into protected processes
(anticheat, AV, PPL services) will fail at `OpenProcess` regardless.

## Verified

Against a test payload that writes one line per stage from inside the host
(`test/payload.cpp`):

| check | result |
| --- | --- |
| TLS callback runs in the target | marker line `tls host=<pid>` |
| `DllMain` runs in the target | marker line `dllmain host=<pid>` |
| `DllMain` return value reported | `TRUE` |
| Headers erased after init | first 64 bytes at the mapped base read back as zeros |
| System DLL as payload | `version.dll` mapped, 22 import modules / 79 imports |
| Remote `LoadLibraryW` mode | module base returned, payload initialised |
| GUI end to end | filter → select → INJECT → marker from the selected pid |

## How the load works

1. The payload is read into memory and validated (x64, PE, DLL, image size).
2. `NtAllocateVirtualMemory` reserves the preferred base inside the target,
   falling back to a relocated base when it is taken.
3. Headers and sections are staged, base relocations applied, imports resolved
   by walking each module's export directory *through the process boundary*.
4. The image is written, headers set read-only, sections set to their declared
   protection, instruction cache flushed.
5. TLS callbacks and the entry point run on a hand-built x64 stub thread inside
   the target (shadow space and 16-byte alignment respected), with the return
   value read back.
6. Optionally the header page is zeroed and locked read-only.
7. The local image buffer is zeroed before the process exits.

## Limits

- x64 targets and x64 payloads only.
- TLS **data** is not allocated; only callbacks run. Payloads using
  `__declspec(thread)` need per-thread TLS slot emulation.
- Manual mapping is user-mode. Kernel-mode anticheats (EAC, BattlEye, Vanguard)
  and PPL-protected processes are out of scope — this is a loader, not a bypass.
- `LoadLibraryW` mode leaves the module registered in the target.

## Layout

```
src/common.h    hashing, api table, path helpers
src/resolve.cpp PEB walk + export parsing
src/remote.cpp  cross-process primitives, remote calls, module loading
src/mapper.cpp  the manual mapper
src/inject.cpp  orchestration, process enumeration, elevation
src/gui.cpp     custom-drawn window (no widget library)
src/main.cpp    entry point and headless switches
```

## License

MIT — see [LICENSE](LICENSE).
