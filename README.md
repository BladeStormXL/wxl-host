<div align="center">

<img src="docs/assets/banner.svg" alt="wxl-host" width="100%">

[![License](https://img.shields.io/badge/license-GPLv3-d49a45?style=flat-square&labelColor=0a0a0a)](LICENSE)
[![Client](https://img.shields.io/badge/client-3.3.5a%20·%2012340-c9ccd1?style=flat-square&labelColor=0a0a0a)](#-install)
[![SDK](https://img.shields.io/badge/SDK-1.3-d49a45?style=flat-square&labelColor=0a0a0a)](https://github.com/WarcraftXL/wxl-sdk)
[![Architecture](https://img.shields.io/badge/arch-x86%20%2B%20x64-c9ccd1?style=flat-square&labelColor=0a0a0a)](#-architecture)
[![Permissions](https://img.shields.io/badge/permissions-low__level-c9ccd1?style=flat-square&labelColor=0a0a0a)](#%EF%B8%8F-for-developers)

[Install](#-install) · [Architecture](#-architecture) · [Performance](#-measured-performance) · [Settings](#%EF%B8%8F-settings) · [For developers](#%EF%B8%8F-for-developers) · [Build](#-build-from-source) · [Troubleshooting](#-troubleshooting)

</div>

---

## ✨ What it does

**wxl-host** is a [WarcraftXL](https://github.com/WarcraftXL/wxl-core) extension that runs a dedicated **64-bit native engine** (`wxl-host64.exe` + `wxl-host-engine64.dll`) alongside the 32-bit `Wow.exe` client, connected over a lock-free shared-memory link.

Because the 3.3.5a client is constrained to a 32-bit virtual address space and a single-threaded legacy design, moving heavy subsystems out-of-process relieves address-space pressure (preventing out-of-memory crashes), unlocks full multi-core scaling, and gives other WarcraftXL extensions a clean 64-bit execution host — **even when running with Direct3D 9**.

- **Out-of-process 64-bit runtime.** Launched at WarcraftXL's `startup` stage inside a Windows kill-on-close Job Object (the host can never outlive `Wow.exe` or leave orphans). A deterministic 3 KiB `/Brepro` launcher (`wxl-host64.exe`) loads the engine DLL (`wxl-host-engine64.dll`) from the same extension folder to avoid cold antivirus delays on rebuilds.
- **Sub-microsecond shared-memory IPC.** Lock-free SPSC byte rings, 32 synchronous call slots, and a zero-copy 64 KiB-paged data arena let `Wow.exe` and the 64-bit host exchange millions of messages per second with ~100 ns round trips.
- **64-bit VFS, MPQ & fast decompression.** Intercepts Storm file I/O before the first archive opens, mounts all MPQ archives and loose patch directories in 64-bit memory with automatic NVMe/SSD/HDD dual-lane I/O threading (`latency` + `bulk`), and inflates zlib sectors with **libdeflate 1.26** (verified bit-exact across 437 129 archive files).
- **Topology-aware multi-threading & SIMD kernels.** Detects P-cores, E-cores (with Windows 11 EcoQoS), L3 cache domains, CPU Sets, and battery/power state at startup to configure an `enki::TaskScheduler` worker pool. Runtime-dispatched SIMD kernels (`SSE2`, `SSE4.2`, `AVX2`, `AVX-512`) accelerate `XXH3`, `CRC-32C`, frustum culling, and streaming copies.
- **Dynamic x64 plugin loader (`wxl.host` & `HostPluginApi`).** Any WarcraftXL extension can load its own companion `*64.dll` directly inside `wxl-host64`, register wait-free IPC opcodes (`520..1023`), consume built-in host services (`wxl.host.scheduler`, `wxl.host.files`), and publish versioned x64 inter-plugin services.
- **Vulkan 1.3 offscreen renderer pipeline (optional).** Includes an optional Vulkan 1.3 backend (`Render.VulkanBackend`) with runtime DX9-to-SPIR-V translation, bindless descriptors, VMA, HDR/Hi-Z/STBN/Clustered Lights FrameTools, `wxl.gxnative` v4 native compute/pixel passes, and native Vulkan M2 rendering — currently being decoupled into dedicated `wxl-vulkan-api` and `wxl-modern-m2` modules on top of `wxl-host`.

---

## 🧩 Architecture

Two binaries live side by side inside `Extensions\wxl-host\`:

| Component | Architecture | Role |
|---|---|---|
| `wxl-host.dll` | x86 (Win32, C++20) | WarcraftXL `startup` extension, publishes `"wxl.host"` v1 service, Storm file bridge, optional GX capture bridge |
| `wxl-host64.exe` | x64 (3 KiB, no CRT) | Reproducible `/Brepro` launcher located inside `Extensions\wxl-host\` |
| `wxl-host-engine64.dll` | x64 (C++23) | Shared-memory link, `enkiTS` scheduler, `mimalloc`, SIMD kernels, VFS/MPQ + `libdeflate`, `PluginHost` x64 loader |

Detailed layer diagram, memory model, threading rules, and transport layout: [ARCHITECTURE.md](ARCHITECTURE.md).

---

## 📊 Measured performance

All figures below were measured on real hardware (`Ryzen 9 9950X`, NVMe, `RTX 3060`) using the built-in benchmark suite in [`bench/`](bench/README.md).

### Shared-memory IPC (`wxl-host-link-bench-x86`, x86 ↔ x64)

| Benchmark | Result | Notes |
|---|---|---|
| Synchronous call round-trip (`spin short/full`) | **106–111 ns** mean (`p50 = 0.10 µs`, `p99 = 0.80–1.40 µs`) | **0.005 %** of a 60 Hz frame |
| Small fire-and-forget messages (`64 B`) | **29.5 M msg/s** (**2.12 GB/s**, **34 ns/msg**) | 4 000 000 sent, 0 out-of-order |
| Arena lease zero-copy transfer (`64 KiB` / `1 MiB`) | **38.55 GB/s** (`1.70 µs`) / **44.81 GB/s** (`23.4 µs`) | **~20× faster** than `WriteProcessMemory` at 64 KiB |

### Archive decompression & SIMD kernels (`wxl-host-inflate-bench`, `wxl-host-kernels-bench-x64`)

| Benchmark | Stock / Baseline | wxl-host | Speedup |
|---|---|---|---|
| MPQ zlib inflate (`1 thread`, 1 GiB / 254 556 sectors) | 262–276 MiB/s (`14.0 µs/sector`) | **523–536 MiB/s** (`7.2 µs/sector`) | **×1.94** (×1.81 end-to-end read) |
| MPQ zlib inflate (`16 threads`) | 2 345 MiB/s | **4 034 MiB/s** | **×1.72** (0 diff on 437 129 files) |
| 64-bit hash (`4 KiB` / `1 MiB`, `XXH3 AVX-512` vs `FNV-1a`) | 3 262 ns / 869 µs | **73 ns** / **16.6 µs** | **×44.7** / **×52.3** |
| Checksum (`4 KiB`, `CRC-32C SSE4.2` vs scalar/SSE2) | 1 442 ns | **328 ns** | **×4.4** |
| Multithreaded M2 skeleton eval (`1 000` instances, `32 456` bones) | — | **1.33–1.73 ms** (`enkiTS`) | Bit-exact vs single-thread |

---

## 📦 Install

1. Install [WarcraftXL](https://github.com/WarcraftXL/wxl-core#-install) (SDK 1.3+ with `startup` load stage).
2. Copy the `wxl-host` folder into `<client>\Extensions\wxl-host\` containing:
   - `wxl-host.dll`
   - `wxl.json`
   - `wxl-host64.exe`
   - `wxl-host-engine64.dll`
   - `shaders\` *(when using native Vulkan passes)*
3. *(Optional, recommended after updating DLLs)* Warm the Windows antivirus cache once:
   ```powershell
   .\Extensions\wxl-host\wxl-host64.exe --warm ".\Extensions"
   ```
   A freshly copied DLL can be held 0.4–10 s by Defender on first load; pre-warming brings subsequent loads down to 2–3 ms.

---

## ⚙️ Settings

`wxl-host` writes its configuration to `Extensions\wxl-host\wxl-host.ini` on first launch and exposes live toggles via `/wxl get` / `/wxl set` and the F9 overlay.

| Section | Setting | Default | Description |
|---|---|---|---|
| `Terminal` | `EarlyLaunch` | `true` | Spawns `wxl-host64.exe` asynchronously at load and synchronizes on the first file call. |
| `Terminal` | `Kernels` | `auto` | Caps SIMD dispatch level (`auto`, `sse2`, `sse42`, `avx2`, `avx512`). |
| `Files` | `Inflate` | `1` | Zlib decompressor for MPQ sectors (`1` = `libdeflate`, `0` = bundled `zlib`). |
| `Files` | `OpenData` | `inline` | Prefetch mode on file open (`inline`, `lane`, `none`). |
| `Files` | `LatencyThreads` / `BulkThreads` | `0` (`auto`) | Overrides the automatic NVMe/SSD/HDD dual-lane I/O thread counts. |
| `Files` | `MissingNames` | `false` | Logs unresolved client file lookups to `Logs\wxl-host.missing.tsv`. |
| `Render` | `VulkanBackend` | `false` | Replaces the client's D3D9 device with the offscreen Vulkan 1.3 host renderer (restart required). |
| `Render` | `SwitchNativePasses` | `true` | Enables the `wxl.gxnative` v4 compute/pixel pass API for other extensions. |
| `Render` | `SwitchNativeM2` | `true` | Renders eligible M2 world & character models natively on the 64-bit Vulkan host. |

---

## 🛠️ For developers

### 1. Consuming `"wxl.host"` from an x86 WarcraftXL extension

Copy [`HostTerminalApi.h`](protocol/include/wxl/HostTerminalApi.h) and [`HostTerminal.hpp`](terminal/src/api/HostTerminal.hpp) into your extension. Because `wxl-host` loads at the `startup` stage, `"wxl.host"` v1 is available to every normal extension — **even under Direct3D 9**:

```cpp
#include "api/HostTerminal.hpp"

wxl::Service<HostTerminal> host;

void OnStart() override
{
    if (!host || !host->EnsureReady()) return; // graceful fallback when wxl-host is absent

    std::string error;
    if (host->LoadPlugin(myExtensionDir + "\\my-extension64.dll", error))
    {
        host->OnMessage(901, &OnReplyFromHost, this);
        host->Post(900, &payload, sizeof(payload));
    }
}
```

### 2. Writing a companion x64 host plugin (`*64.dll`)

Compile a 64-bit DLL against the single header [`protocol/include/wxl/HostPluginApi.h`](protocol/include/wxl/HostPluginApi.h) (pure C ABI, no STL across the boundary) and export `WXL_HostPluginEntry`:

```cpp
#include "wxl/HostPluginApi.h"

extern "C" __declspec(dllexport) int __cdecl WXL_HostPluginEntry(
    const WXL_HostApi* host, WXL_HostPluginDesc* out)
{
    if (!host || host->apiVersion != WXL_HOST_PLUGIN_API_VERSION) return 0;

    // Access built-in x64 services (enkiTS scheduler, VFS/MPQ reader) or other plugins:
    const auto* files = static_cast<const WXL_HostFilesApi*>(host->GetService(WXL_HOST_SVC_FILES, 1));
    host->RegisterMessage(900, &HandleMessage, nullptr);
    host->RegisterCall(902, &HandleSyncCall, nullptr);

    out->name    = "my-extension";
    out->order   = 250; // lower starts first, higher stops first
    out->OnStart = &MyStart;
    out->OnStop  = &MyStop;
    return 1;
}
```

**Reserved plugin opcode bands (`uint16_t`):** `0..511` core protocol · `512..519` plugin control (`512` = `PluginLoad`) · `520..599` Vulkan API · `600..699` M2 · `700..799` ADT · `800..899` WMO · `900..1023` custom extensions.

---

## 🔨 Build from source

Two ways: MSVC on Windows, or clang for mingw-w64 from Linux. Both need **CMake ≥ 3.25**, DXC (HLSL → SPIR-V) and an installed **WarcraftXL SDK 1.2** prefix for the x86 terminal.

**Windows**: **Visual Studio 2026 (MSVC 19.5+)** and the **Vulkan SDK** (with `dxc.exe`).

```powershell
# 1. Build the x64 host engine, launcher, and x64 test suites
cmake -S . -B build/x64 -G "Visual Studio 18 2026" -A x64
cmake --build build/x64 --config Release --parallel
ctest --test-dir build/x64 -C Release --output-on-failure

# 2. Build the x86 terminal extension and x86 test suites
cmake -S . -B build/x86 -G "Visual Studio 18 2026" -A Win32 -DCMAKE_PREFIX_PATH="<sdk-install-prefix>"
cmake --build build/x86 --config Release --parallel
ctest --test-dir build/x86 -C Release --output-on-failure
```

**Linux**: [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (in `~/.local/opt/llvm-mingw` or on the `PATH`), Ninja, a Linux build of DXC (on the `PATH`, in `~/.local/opt/dxc/bin`, or `WXL_HOST_DXC_EXECUTABLE`), and wine for the tests. `build.sh` builds the x64 tree (`cmake/toolchain/mingw-x86_64.cmake`), then the x86 tree (the SDK's `toolchain/mingw-i686.cmake`) against the x64 tree's engine.

```bash
./build.sh --sdk <sdk-install-prefix>                         # both trees, Release
./build.sh --sdk <sdk-install-prefix> --test                  # and ctest of both under wine
./build.sh --sdk <sdk-install-prefix> --test --wow <Wow.exe>  # the tests that read the game's files too
```

---

## 🔍 Troubleshooting

- **`Logs\wxl-core.log`** — Terminal startup timings (`CreateProcessW`, handshake latency, protocol hash, `EarlyLaunch` wait), SIMD kernel selection, and `wxl.host` / `wxl.gxnative` service status.
- **`Logs\wxl-host.log`** *(previous session kept as `wxl-host.previous.log`)* — Detected CPU topology, storage classification (`NVMe`/`SSD`/`HDD`), I/O thread plan, loaded x64 plugins, and 10-second periodic frame/IPC profiles.
- **`Errors\wxl-host64-*.dmp`** — Automatic minidumps written if an unhandled exception occurs inside the 64-bit host process.

---

## 📄 License

Licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`). See [LICENSE](LICENSE) and [`deps/README.md`](deps/README.md) for third-party library licenses.
