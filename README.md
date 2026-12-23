<div align="center">

<img src="assets/banner.svg" alt="wxl-host" width="100%">

[![License](https://img.shields.io/badge/license-GPLv3-d49a45?style=flat-square&labelColor=0a0a0a)](LICENSE)
[![Client](https://img.shields.io/badge/client-3.3.5a%20·%2012340-c9ccd1?style=flat-square&labelColor=0a0a0a)](#build-and-test)
[![SDK](https://img.shields.io/badge/SDK-1.2-d49a45?style=flat-square&labelColor=0a0a0a)](https://github.com/WarcraftXL/wxl-sdk)
[![Architecture](https://img.shields.io/badge/arch-x86%20%2B%20x64-c9ccd1?style=flat-square&labelColor=0a0a0a)](#build-and-test)

</div>

**wxl-host** is a [WarcraftXL](https://github.com/WarcraftXL/wxl-core) extension that runs a dedicated 64-bit native engine alongside the 32-bit `Wow.exe` client, connected over a lock-free shared-memory link.

It relieves the client's 32-bit address space, scales across cores, and gives other WarcraftXL extensions a 64-bit execution host, even under Direct3D 9.

## Build and test

Both builds need CMake 3.25 or newer and an installed WarcraftXL SDK 1.2 prefix for the x86 terminal.

The host has no renderer. The Vulkan renderer is a host plugin (`wxl-host-vulkan64.dll`) with an x86 extension of its own, built outside this repository against the installed CMake package `WarcraftXLHost` (both trees installed into one prefix with `cmake --install`: protocol, capture, kernels, the terminal's link and, in x86, settings). Without it the game runs on the client's Direct3D 9, its files served by the engine.

**Windows** (Visual Studio 2022 or newer, with the x86 and x64 C++ tools):

```powershell
cmake -S . -B build/x64 -A x64
cmake --build build/x64 --config Release --parallel
ctest --test-dir build/x64 -C Release --output-on-failure

cmake -S . -B build/x86 -A Win32 -DCMAKE_PREFIX_PATH="<sdk-install-prefix>"
cmake --build build/x86 --config Release --parallel
ctest --test-dir build/x86 -C Release --output-on-failure
```

**Linux** (llvm-mingw clang, Ninja, and wine for the tests):

```bash
./build.sh [--sdk <prefix>] [--test] [--wow <Wow.exe>]
```

`--test` runs the tests of both trees under wine; `--wow` adds the tests that read the game's files (read only).

## The link's life

The terminal (in `Wow.exe`) and the engine (`wxl-host64.exe`) each watch the other in two ways.

- **Its process.** Each side holds a handle of the other's process: its end is seen at once, whatever its threads were doing. The engine then stops ("terminal exited"); the terminal reports the engine's end with its exit code and ends the game. The engine also runs in a job object that the system ends with the client, however the client ends.
- **Its heartbeat.** Each side's watch thread adds one to its counter in the shared section every 100 ms and reads the other's. A counter that stands still while the process lives is a **pause**, not a death: a debugger holding the process, a dump being written, every thread suspended while a detour is written.

What a still heartbeat does, with `heartbeatTimeoutMs` (5000 ms; 0 turns the rule off):

| Silence, the process alive | The engine, about the terminal | The terminal, about the engine |
| --- | --- | --- |
| one timeout (5 s) | logs `host: terminal paused: no heartbeat for N ms ...` and waits | logs `terminal: engine paused: no heartbeat for N ms ...` and waits |
| a beat comes back | logs `host: terminal running again after N ms without a heartbeat` | logs `terminal: engine running again after N ms without a heartbeat` |
| twelve timeouts in a row (60 s) | stops: `host: stopped (terminal paused for N ms without a heartbeat, its process alive: given up)` | ends the engine and the game: `the engine stayed paused for N ms without a heartbeat, its process alive: given up` |

The silence is counted in the watch thread's own ticks, so a machine that sleeps stops both counts. The other limits are not changed by a pause: a call the engine does not answer and a frame it does not publish still end on their own timeouts.

Documentation: `wxl_docs/host`. Its page `host/architecture/lifecycle.md`, which the comments of the link name, describes the heartbeat as it was before the pause rule (a silence of one timeout ended the session); this section is the rule the code follows.
