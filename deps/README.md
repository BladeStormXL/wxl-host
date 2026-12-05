# Dependencies

Third-party libraries copied at a released version and built with the project by `deps/CMakeLists.txt`,
the way `wxl-core/deps/minhook` is. No vcpkg and no submodule: see wxl_docs/host/architecture.

Each folder is the release archive's content, unmodified, reduced to what the build uses (the subset is
listed). The SHA-256 is that of the GitHub tag archive (`https://github.com/<repo>/archive/refs/tags/<tag>.tar.gz`),
downloaded on 2026-11-07.

| Folder | Version | Licence | Repository | Kept | SHA-256 of the archive | Side |
|---|---|---|---|---|---|---|
| `enkiTS/` | v1.12 | Zlib | dougbinks/enkiTS | `src/ License.txt README.md` | `8373b6199d56816bd3ba58432eae74e2ebd5afcfdffb723073cc34730b189fd5` | engine |
| `unordered_dense/` | v5.3.3 | MIT | martinus/unordered_dense | `include/ LICENSE README.md` | `862605ef21424c6c92881aac4cf8f09c3abd91c80588446c83892583228eca67` | engine |
| `xxHash/` | v0.8.4 | BSD-2-Clause | Cyan4973/xxHash | `xxhash.h xxh3.h LICENSE README.md` | `5738270935e7c3d38a79b3adf7c9692566ce7895a25f67de43ad52ab504acd32` | engine |
| `doctest/` | v2.5.3 | MIT | doctest/doctest | `doctest/doctest.h LICENSE.txt README.md` | `174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331` | both |
| `nanobench/` | v4.6.0 | MIT | martinus/nanobench | `src/include/nanobench.h` as `include/nanobench.h`, `LICENSE README.md` | `80fe0835e85da6acc57285354d86b17d5d1dc7182432a5eaea3b2098a17d4c26` | both |
| `libdeflate/` | v1.26 (downloaded on 2026-11-20) | MIT | ebiggers/libdeflate | `libdeflate.h common_defs.h COPYING README.md NEWS.md`, the decompression side of `lib/` (`adler32.c deflate_decompress.c zlib_decompress.c utils.c` and their headers, `lib/x86/cpu_features.* adler32_impl.h adler32_template.h decompress_impl.h`) | `bba03fffc5538576213675ce6968fcff6ce2e67d82e4d5febea2d05f9f13cf85` | engine |

`StormLib/` (bundled by `StormLib.cmake`, see that file) carries one local change: `SCompression.cpp`
keeps zlib's path as `SCompInflateZlib` and lets the program replace the inflater of the zlib sectors
(`SCompSetInflate`, declared at the end of the compression block of `StormLib.h`); wxl-host-assets installs libdeflate there
(`engine/systems/assets/include/wxl/host/assets/Inflate.hpp`). Search "Local change (wxl-host" in those two files when updating StormLib.

To update one: download the new tag archive into an empty folder, replace the folder's kept files, update
this table (version, SHA-256), rebuild both trees and run both test presets.

Build settings (deps/CMakeLists.txt):
- enkiTS: `ENKITS_TASK_PRIORITIES_NUM=3`.
- Compiled libraries use the engine's `/arch:SSE4.2` base.
