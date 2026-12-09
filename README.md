# UNDETECTED INJECTOR - suger-loader

Universal x64 DLL injector. Any x64 DLL into any x64 process, from one dark
window — or from the command line when you want a script to do it.

Two load paths: reflective manual mapping (no `LoadLibrary`, no module in the
PEB list, headers erased after initialisation) and classic remote
`LoadLibraryW` for the payloads that need to be registered as a real module.

![window](docs/screenshot.png)

## What it does

- Lists processes with pid and architecture, filtered to the ones with a
  **visible window** by default — the apps you can actually see. One toggle
  flips to the full process table.
- **Templates**: a successful injection remembers the process → payload pair.
  Next time, one click on the process fills the payload in, and a double click
  on the row injects it. Bindings live in
  `%APPDATA%\suger-loader\templates.ini` and survive restarts. Press **PIN** to
  bind a payload before the first injection, **UNPIN** to forget it.
- Manual map: allocate at the preferred base, apply relocations, resolve the
  import table against the target's *own* module list, write, protect, run TLS
  callbacks, run `DllMain`, then zero the header page.
- Import fallbacks: payload folder → loader folder → `runtime\` → system32, so
  a payload that needs the VC++ runtime works on a host that never installed it.
- Optional TLS dispatch and header wiping, on by default.
- Loader-side API surface is resolved by FNV-1a hashes over the PEB and export
  tables; `OpenProcess`/`NtWriteVirtualMemory` never appear in the loader's IAT.
- **Always elevated**: the binary carries a `requireAdministrator` manifest, so
  it starts with the token level a game client demands. Dark title bar,
  per-monitor DPI, drag & drop a DLL onto the window.

## Build

```
build.bat            -> bin\suger-loader.exe       (elevation manifest embedded)
build.bat plain      -> bin\suger-loader-plain.exe (no manifest, for automation)
```

Needs Visual Studio (VS 2022+) with the C++ workload. CMake works too and
produces the elevated build:

```
cmake -B build -A x64 && cmake --build build --config Release
```

The plain build exists because a `requireAdministrator` binary cannot be
launched from a low-integrity parent without a UAC prompt — handy for scripts
that already run elevated, and for tests.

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

The window needs equal or higher integrity than the target — it starts elevated,
so that is handled. Injecting into protected processes (anticheat, AV, PPL
services) will still fail at `OpenProcess`.

## Verified

Against a test payload that writes one line per stage from inside the host
(`test/payload.cpp`) and a throwaway windowed host (`test/host.cpp`):

| check | result |
| --- | --- |
| TLS callback runs in the target | marker line `tls host=<pid>` |
| `DllMain` runs in the target | marker line `dllmain host=<pid>` |
| `DllMain` return value reported | `TRUE` |
| Headers erased after init | first bytes at the mapped base read back as zeros |
| System DLL as payload | `version.dll` mapped, 22 import modules / 79 imports |
| Remote `LoadLibraryW` mode | module base returned, payload initialised |
| Elevation manifest | unelevated `CreateProcess` returns `ERROR_ELEVATION_REQUIRED` (740) |
| Windowed filter | windowed host listed, console-only and service processes hidden |
| Template saved after injection | `%APPDATA%\suger-loader\templates.ini` gains the pair |
| Template reload | second run, no payload argument, double click → payload runs |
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
- The windowed filter counts visible, titled, non-cloaked top-level windows;
  a process that only owns a tray icon or a child window is not "windowed".

## Layout

```
src/common.h      hashing, api table, path helpers
src/resolve.cpp   PEB walk + export parsing
src/remote.cpp    cross-process primitives, remote calls, module loading
src/mapper.cpp    the manual mapper
src/inject.cpp    orchestration, process enumeration, window detection, elevation
src/gui.cpp       custom-drawn window, templates, input
src/main.cpp      entry point and headless switches
src/app.manifest  DPI, supported OS, long path (elevation comes from the linker)
test/             marker payload and throwaway windowed host
```

## License

MIT — see [LICENSE](LICENSE).
