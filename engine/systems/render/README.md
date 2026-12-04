# engine/systems/render (layer 3)

Vulkan, off screen: the host has no window and no swapchain; it draws into an image that `Wow.exe` shows
(design: [`docs/vulkan-design.md`](../../../docs/vulkan-design.md), card 645, validated by the user). Later: character
texture composition, interface models (DressUpModel, PlayerModel). Reads world's snapshot, never its live structures.

**Lot 0 (card 650): the base.** The game renders through the host with the Vulkan switch (lot 6, card 658,
`Render.VulkanBackend`). The badge of lot 1 and the live mirror of lot 4, the two tools that compared the host with the
client's D3D9, were removed on 2026-11-20 (the owner's decision: the switch works).

| What | Where |
|---|---|
| the core: instance, the GPUs against the floor, the device (entry points in its own volk table), memory (VMA), the graphics timeline, frames in flight and their rings, deferred destruction, the bindless set, pipelines and their cache on disk | `include/wxl/host/render/{base,rhi,core}/`, `src/{rhi,core}/`, `src/Internal/Features.hpp` |
| the GPU chosen like Wow.exe's | `GpuChoice.hpp` |
| the start: the floor on every GPU, the choice, the line of the log; `Context` keeps a device for what draws | `Probe.hpp` |
| the host's side of the image Wow.exe shows: a D3D11 texture shared by NT handle with a keyed mutex | `SharedImage.hpp` |
| the Direct3D 9 translator (vs_2_0, vs_3_0, ps_1_1 to ps_1_4, ps_2_0, ps_3_0 to SPIR-V) and the fixed pipeline | `legacy/Dx9Translate.hpp`, `legacy/Dx9Fixed.hpp` |
| card 748: every translated program kept in `<game>\Cache\VulkanShaders\dx9-v<translator>.pack`, the game's `.bls` translated once in the background, a draw's program looked up by the hash of its bytecode | `legacy/Dx9ShaderLibrary.hpp`, `legacy/Dx9ShaderPack.hpp`, `legacy/Dx9Bls.hpp` |
| the Vulkan executor of the GX stream, live (the switch session `GxSession`) and for captures (`wxl-host-gx-replay`): see "The replay executor" below | `GxSession.hpp`, `GxReplay.hpp`, `src/GxSession.cpp`, `src/GxReplay.cpp`, `src/replay/` |

## The replay executor (card 759)

`GxSession` (the switch's persistent session) and `ReplayGxCapture` (`wxl-host-gx-replay`, the tests) run a GX stream on the Vulkan core
through one class, `replay::ReplayExecutor` (`src/replay/ReplayExecutor.hpp`). The game only ever uses the live session; the capture
tool exists for proof and diagnosis. It was one 3 900-line `GxReplay.cpp`; it is split by role, a move with no change of behavior
(same PNGs to the byte, same pipeline partition). Every file begins with what it is for and whether it is live, captures only, or both.

| File | Role |
|---|---|
| `GxSession.cpp` | LIVE: the session the gateway creates, a thin face on the executor |
| `GxReplay.cpp` | CAPTURES ONLY: `ReplayGxCapture`, a recorded stream replayed to a PNG |
| `replay/ReplayExecutor.hpp` | the class: members by role, the small helpers a draw reads inline |
| `replay/Setup.cpp` | device, frames, bindless, pipelines, backbuffer, dummies, teardown |
| `replay/LiveFrames.cpp` | LIVE: frame begin and end, the shared images, resize, the mid-frame submit |
| `replay/StreamState.cpp` | the stream's state chunks (header, device state, render states, registers, buffers) |
| `replay/Shaders.cpp` | the stream's programs to SPIR-V, through the session's library |
| `replay/Textures.cpp` | textures: images, upload through the staging rings, PCIe link readings |
| `replay/Pools.cpp` | vertex and index pools, stream pools in the staging ring |
| `replay/Targets.cpp` | targets, clears, the render pass, viewport and scissor |
| `replay/Copies.cpp` | copies and stretches of the color target into a texture |
| `replay/Draws.cpp` | one draw recorded as Vulkan commands (the hot path) |
| `replay/FrameStats.cpp` | the GPU timestamps of the frame and of its render passes |
| `replay/OfflineReplay.cpp` | CAPTURES ONLY: offline start, steady frames, draw timings, readback, reference image |
| `replay/FixedPipeline.*` | the fixed-function pipeline's description and its generated texture coordinates (`TexGenSync`) |
| `replay/GxMapping.hpp`, `GxConstants.hpp`, `TexelFormats.*`, `Resources.hpp`, `Common.hpp` | GX to Vulkan tables, constants, formats, resource types, shared helpers |

## Native programs (card 792, study 789)

The custom programs of the switch's passes (grading, fog, water, anti-aliasing: what the extensions cannot draw through
Direct3D 9 any more) are HLSL (SM 6.6) compiled by DXC **when the repositories are built** and delivered as **files**: nothing is
embedded in the engine's DLL and no compiler runs when the game does. (The utility programs the engine embeds itself, copies and
blits, are not concerned.) The runner that executes the passes is card 793; this is its programs' side.

| What | Where |
|---|---|
| one `.spv` per stage a file defines (`PsMain(`, `VsMain(`, `CsMain(`), built into `<build>/Extensions/<extension>/shaders/` (the game's Extensions layout: copy to install); the host's own test program is `identity` | `native/*.hlsl`, `cmake/NativeShaders.cmake` |
| the layout shared by C++ and HLSL: the 64-byte push constant (`NativePush`: parameter block by device address, scene, depth, inputs) | `include/wxl/host/render/native/NativeInterface.h` |
| the registry: a program found by `<extension>/<name>` and stage, hot reload | `include/wxl/host/render/native/NativeShaders.hpp`, `src/native/NativeShaders.cpp` |
| the tool: compiles a `.hlsl` into an extension's `shaders` folder, `--watch` at every save | `tools/ShaderCompilerMain.cpp` (`wxl-host-shaderc`) |

`Registry::Find("<extension>/<name>", stage)` looks for the file, in this order: 1. the client's data chain (MPQs and `Data\`), at
`Shaders\Native\<extension>\<name>.spv`, through the reader the engine hands over (`ClientFiles`): a patch delivers or replaces a program;
2. `Extensions\<extension>\shaders\<name>.spv`. A vertex or compute program is `<name>.vs.spv` or `<name>.cs.spv`. A program found
nowhere gives one log line (`... not found (looked for ...); the pass is skipped`) and `Find` returns null: no program of last resort.

A free file (the extension's folder, a loose file of `Data\` when the chain reader can stamp it) is read again when it changes, by the
watcher thread (every 250 ms); a file inside an MPQ is not. The renderer calls `Poll()` once per frame: it swaps the results in and
never reads the disk. A file that is not a SPIR-V module for the program's stage (magic, version, framing, entry point) is refused with a
log line and the program in use stays. Lines: `render: native shader '<ext>/<name>' (ps): <file> loaded|reloaded ...`, `... refused (<why>) ...`,
`... its file is gone; the pass is skipped`.

```
wxl-host-shaderc --game "C:\Games\World of Warcraft 3.3.5a" --ext wxl-host --watch engine\systems\render\native
```

Every built file is also validated by `spirv-val --target-env vulkan1.3` as a ctest test (`wxl-host-native-shaders-spirv-val`), and by
`wxl-host-shaderc` before it writes a file. `Cache\VulkanShaders` stays the cache of the Direct3D 9 translation (card 748) only. In Direct3D 9
nothing changes: the registry is used by the switch only.

## Where the core comes from

Copied (decision 12 of the user: a copy, not a link) from Vulkan RHI core `Render/` (private, ours), `dev` 7f9041b9:
`Base/Log.hpp`, `Base/Result.hpp`, `Rhi/{Vulkan,Adapter,Instance,Device,Memory}`, `Core/{Timeline,Frames,Graveyard,Ring,Bindless,Pipelines}`,
`Internal/Features.hpp`, `cmake/EmbedSpirv.cmake`, `cmake/Hlsl.cmake`, `Tools/Smoke.hlsl` (as `tests/render/Triangle.hlsl`).
Namespaces `toundra::render` became `wxl::host::render`. Changes, each noted in its file:
- no swapchain (`Core/Swapchain` left out), no surface extension, no Win32 presentation in the floor, no `present_id`,
  `present_wait` nor `swapchain_maintenance1`;
- the floor gains `VK_KHR_external_memory_win32` (the shared image); `VK_KHR_win32_keyed_mutex` and
  `VK_EXT_external_memory_host` are read and enabled when present; the adapter's LUID is read;
- `Frames::Submit` takes an extension chain (the keyed mutex); the slots lose their swapchain semaphore;
- the instance counts the validation layer's messages.
Not taken: the D3D9 translator and the fixed pipeline (`Render/Legacy/`, later lots), the present pass.

## The floor and its variants

Vulkan 1.3 with dynamic rendering, synchronization2, timeline semaphores, buffer device addresses, descriptor indexing
(one bindless set), demote to helper, maintenance4, 32-bit indices, BC textures, 64-bit shader integers, a queue that
draws and computes, and `VK_KHR_external_memory_win32`. Below it there is no fallback: the reason names what each GPU
lacks (`FloorReason`). Variants detected at run time, written in the line: `win32_keyed_mutex` (else the host waits for
its fence, then publishes), `external_memory_host` (else a readback buffer and a memcpy), `graphics_pipeline_library`,
`extended_dynamic_state3`, `memory_budget`, `push_descriptor`.

## The GPU

1. the setting (engine option `--render-adapter <index|vvvv:dddd>`; `Render.Adapter` once the terminal passes it);
2. Windows' preference for Wow.exe (`HKCU\Software\Microsoft\DirectX\UserGpuPreferences`, read only):
   `SpecificAdapter` matched to a DXGI adapter by vendor, device and subsystem, then to the Vulkan adapter by LUID;
   `GpuPreference` 1 and 2 through `IDXGIFactory6::EnumAdapterByGpuPreference`;
3. the discrete GPU with the most device memory, else the integrated one.

`dxgi.dll` and `vulkan-1.dll` are loaded by the probe, not imported by the engine.

## The line

At the engine's start, after the handshake, on a thread of its own (below normal priority), then Vulkan is let go:

```
host: render: adapter <i>: <name> (<type>, vvvv:dddd, luid …), api …, driver …, memory …, floor ok|MISSING …; optional: …; absent: …
host: render gpu <name> (…), Vulkan <api>, floor 1.3 ok, chosen by setting|windows|auto: <why>; variants: …; <n> GPU(s), <m> meet the floor; probe <ms> ms (loader, instance, adapters, choice), cpu <ms> ms, implicit layers off
```

Engine options: `--render-probe off` (no Vulkan at all), `--render-floor fatal` (below the floor, stop the game now;
the default `log` only writes it, since lot 0 renders nothing through the host), `--render-exe <path>` (whose
preference to read; default the terminal's process), `--render-implicit-layers` (keep overlays' layers; off by
default: `VK_LOADER_LAYERS_DISABLE=~implicit~`). The cpu figure comes from `GetThreadTimes` (15.6 ms ticks).

## Tests

- `wxl-host-render-tests`: the choice on made-up machines (the user's desktop, the laptop guessed), the registry value, the
  floor's reason. No GPU.
- `wxl-host-render-gpu-tests`: on every GPU that meets the floor, under the validation layer: a texture uploaded through a
  staging ring, drawn through the bindless set and a cached pipeline into an off-screen image, read back texel by
  texel over 8 frames; the cache read back. Any validation message fails. Also prints the probe's line.
- `wxl-host-render-shared-x86` (x86 tree) with `wxl-host-render-producer` (x64): an x86 consumer standing in for Wow.exe makes the
  D3D11 textures (on the host's GPU, by LUID), the producer draws 120 frames of 1920x1080 whose colour
  encodes their number, the consumer checks each: keyed mutex, no keyed mutex;
  on GPU 0 and GPU 1. No window is opened.
