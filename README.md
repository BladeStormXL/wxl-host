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

Both builds need CMake 3.25 or newer and an installed WarcraftXL SDK 1.2 prefix for the x86 terminal. With Vulkan (the default) they also need DXC (HLSL to SPIR-V).

`-DWXL_HOST_VULKAN=OFF` (`./build.sh --no-vulkan` on Linux) builds both trees without any Vulkan code: no renderer, no switch, no volk or VMA, no DXC. The host and the Direct3D 9 mode work alone; use the same value in both trees. With the default (ON) the engine still starts nothing of Vulkan unless `Render.VulkanBackend` of the `wxl-vulkan` extension is on.

With Vulkan, the engine core still knows nothing of it: the Vulkan side is the plugin `wxl-host-vulkan64.dll` (`engine/plugins/vulkan`), written beside `wxl-host64.exe`, which the x86 extension `wxl-vulkan` (`vulkan/`, installed in `Extensions/wxl-vulkan/`, loaded at the `engine` stage) has the engine load through the `wxl.host` service of the terminal, with its `Render.*` settings, when `Render.VulkanBackend` or `Render.Probe` is on. `wxl-vulkan` also holds the client's replacement `CGxDevice`, the GX capture and the D3D11 display of the engine's images; without the terminal's `wxl.host` service it does nothing, and the game runs on the client's Direct3D 9. `wxl-host-vulkan-shaders64.exe <game folder>` builds the plugin's pack of translated game shaders ahead of the first start.

**Windows** (Visual Studio 2026, MSVC 19.5 or newer, and the Vulkan SDK with `dxc.exe`):

```powershell
cmake -S . -B build/x64 -G "Visual Studio 18 2026" -A x64
cmake --build build/x64 --config Release --parallel
ctest --test-dir build/x64 -C Release --output-on-failure

cmake -S . -B build/x86 -G "Visual Studio 18 2026" -A Win32 -DCMAKE_PREFIX_PATH="<sdk-install-prefix>"
cmake --build build/x86 --config Release --parallel
ctest --test-dir build/x86 -C Release --output-on-failure
```

**Linux** (llvm-mingw clang, Ninja, a Linux build of DXC, and wine for the tests):

```bash
./build.sh [--sdk <prefix>] [--test] [--wow <Wow.exe>]
```

`--test` runs the tests of both trees under wine; `--wow` adds the tests that read the game's files (read only); `--no-vulkan` builds without Vulkan.

Documentation: `wxl_docs/host`
