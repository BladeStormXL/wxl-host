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

**Windows** (Visual Studio 2026, MSVC 19.5 or newer):

```powershell
cmake -S . -B build/x64 -G "Visual Studio 18 2026" -A x64
cmake --build build/x64 --config Release --parallel
ctest --test-dir build/x64 -C Release --output-on-failure

cmake -S . -B build/x86 -G "Visual Studio 18 2026" -A Win32 -DCMAKE_PREFIX_PATH="<sdk-install-prefix>"
cmake --build build/x86 --config Release --parallel
ctest --test-dir build/x86 -C Release --output-on-failure
```

**Linux** (llvm-mingw clang, Ninja, and wine for the tests):

```bash
./build.sh [--sdk <prefix>] [--test] [--wow <Wow.exe>]
```

`--test` runs the tests of both trees under wine; `--wow` adds the tests that read the game's files (read only).

Documentation: `wxl_docs/host`
