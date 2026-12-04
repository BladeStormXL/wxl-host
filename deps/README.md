# Dependencies

Third-party libraries copied at a released version and built with the project by `deps/CMakeLists.txt`,
the way `wxl-core/deps/minhook` is. No vcpkg and no submodule: see wxl_docs/host/architecture.

Each folder is the release archive's content, unmodified, reduced to what the build uses (the subset is
listed). The SHA-256 is that of the GitHub tag archive (`https://github.com/<repo>/archive/refs/tags/<tag>.tar.gz`),
downloaded on 2026-11-07.

| Folder | Version | Licence | Repository | Kept | SHA-256 of the archive | Side |
|---|---|---|---|---|---|---|
| `mimalloc/` | v3.6.1 | MIT | microsoft/mimalloc | `include/ src/ cmake/ CMakeLists.txt mimalloc.pc.in LICENSE readme.md` | `2672e6a99d4579fb4bb32d9de0d63aa424ce600d31fbfaf06eb74d940d2e07a6` | engine |
| `enkiTS/` | v1.12 | Zlib | dougbinks/enkiTS | `src/ License.txt README.md` | `8373b6199d56816bd3ba58432eae74e2ebd5afcfdffb723073cc34730b189fd5` | engine |
| `tracy/` | v0.14.1 | BSD-3-Clause | wolfpld/tracy | `public/ LICENSE README.md` (the client only) | `bf4af567e9c7524d07f3caa745fad02fb33bd5694f11910750382d1efbb251c1` | engine |
| `unordered_dense/` | v5.3.3 | MIT | martinus/unordered_dense | `include/ LICENSE README.md` | `862605ef21424c6c92881aac4cf8f09c3abd91c80588446c83892583228eca67` | engine |
| `xxHash/` | v0.8.4 | BSD-2-Clause | Cyan4973/xxHash | `xxhash.h xxhash.c xxh3.h xxh_x86dispatch.c xxh_x86dispatch.h LICENSE README.md` | `5738270935e7c3d38a79b3adf7c9692566ce7895a25f67de43ad52ab504acd32` | engine |
| `DirectXMath/` | jun2026 | MIT | microsoft/DirectXMath | `Inc/ LICENSE README.md` | `cb46002679b16a25fd11d0a2a13f6a7c7bf9c51bf04258fb5485e5b839da8474` | engine |
| `doctest/` | v2.5.3 | MIT | doctest/doctest | `doctest/doctest.h LICENSE.txt README.md` | `174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331` | both |
| `nanobench/` | v4.6.0 | MIT | martinus/nanobench | `src/include/nanobench.h` as `include/nanobench.h`, `LICENSE README.md` | `80fe0835e85da6acc57285354d86b17d5d1dc7182432a5eaea3b2098a17d4c26` | both |
| `libdeflate/` | v1.26 (downloaded on 2026-11-20) | MIT | ebiggers/libdeflate | `libdeflate.h common_defs.h COPYING README.md NEWS.md`, the decompression side of `lib/` (`adler32.c deflate_decompress.c zlib_decompress.c utils.c` and their headers, `lib/x86/cpu_features.* adler32_impl.h adler32_template.h decompress_impl.h`) | `bba03fffc5538576213675ce6968fcff6ce2e67d82e4d5febea2d05f9f13cf85` | engine |
| `entt/` | v4.0.0 (downloaded on 2026-11-22) | MIT | skypjack/entt | `single_include/entt/entt.hpp` as `include/entt/entt.hpp`, `LICENSE README.md` | `32a2ff2c72cb047dfd57306006ef238820b70da7c6ce4e7e8a507ac63365212e` | engine |

`StormLib/` (bundled by `StormLib.cmake`, see that file) carries one local change: `SCompression.cpp`
keeps zlib's path as `SCompInflateZlib` and lets the program replace the inflater of the zlib sectors
(`SCompSetInflate`, declared at the end of the compression block of `StormLib.h`); wxl-host-assets installs libdeflate there
(`engine/systems/assets/include/wxl/host/assets/Inflate.hpp`). Search "Local change (wxl-host" in those two files when updating StormLib.

The Vulkan base (wxl_docs/host/vulkan-design, libraries): copied from an earlier private Vulkan renderer, whose `VERSION`
files name the upstream commit; no tag archive was downloaded, so the SHA-256 given is the
kept file's own.

| Folder | Version | Licence | Repository | Kept | SHA-256 of the kept file | Side |
|---|---|---|---|---|---|---|
| `volk/` | vulkan-sdk-1.4.357.0 (commit 776893306c5d3b22b6185b5d4a258b81d94572bf) | MIT | zeux/volk | `volk.c volk.h LICENSE.md` | `volk.c` 76b87f37b68bb80e27a528dcbb71b519efe11cda5a94a96d38c8b03e41327d08, `volk.h` 7014e2de839bf6d26e3ef89f9ef5a7b0ce3fe412c2a429aff52ff4355a33105d | engine |
| `Vulkan-Headers/` | vulkan-sdk-1.4.357.0 (commit e3b1eec08173d6b825cd3ac88c885a63b621504a) | Apache-2.0 OR MIT | KhronosGroup/Vulkan-Headers | `include/vulkan/*.h include/vk_video/ LICENSE.md LICENSES/` (no C++ bindings, no registry) | `vulkan_core.h` 1b456a20b98605a03a5c880c5f2495f1a59f1eb17ba7fbc4b83c15e15a92eb8c | engine |
| `VulkanMemoryAllocator/` | v3.4.0 (commit 3aa921224c154a0d2c43912bc88e1c42ce1f7607) | MIT | GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator | `include/vk_mem_alloc.h LICENSE.txt` | `vk_mem_alloc.h` 5a9e72076a28a2659586e7ab9e9bf1539c079e034726f19611f282c4ec093790 | engine |

DXC (HLSL to SPIR-V) is not copied: it comes from the Vulkan SDK, checked by `cmake/Hlsl.cmake` (1.8.0 or newer).
The Vulkan base and DXC are used only when `WXL_HOST_VULKAN` is ON (the default): with `-DWXL_HOST_VULKAN=OFF` no volk, VMA, Vulkan or SPIR-V headers target is defined and DXC is not looked for.

To update one: download the new tag archive into an empty folder, replace the folder's kept files, update
this table (version, SHA-256), rebuild both trees and run both test presets.

Build settings (deps/CMakeLists.txt):
- Tracy: `TRACY_ENABLE TRACY_ON_DEMAND TRACY_ONLY_LOCALHOST TRACY_NO_BROADCAST TRACY_NO_CRASH_HANDLER
  TRACY_TIMER_FALLBACK TRACY_NO_SYSTEM_TRACING`; `-DWXL_HOST_TRACY=OFF` leaves it out. The viewer must be Tracy v0.14.1.
- mimalloc: static, no malloc override, `MI_OPT_ARCH=OFF`; the engine replaces `new`/`delete`.
- DirectXMath: `_XM_SSE4_INTRINSICS_`.
- Compiled libraries use the engine's `/arch:SSE4.2` base.
