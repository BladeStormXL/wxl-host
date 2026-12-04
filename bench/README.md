# bench

`LinkBench.cpp` (`wxl-host-link-bench-x86`, `wxl-host-link-bench-x64`): the real terminal link against the real engine,
outside the game. `wxl-host-link-bench-x86 --engine build\x64\engine\app\Release\wxl-host64.exe [--quick]`
prints Markdown tables. `--start <ms>` (card 621) only starts the engine the way the extension does (launch, <ms>
of other work, wait) and prints where the time went: `launch call … | CreateProcessW …, created at …, resumed at …,
ready at …, needed at …, waited …` (ms from the launch); `--log <file>` names the engine's log. Every figure quoted in a document comes from here or from a cited source, with the
machine.

`FilesReplay.cpp` (`wxl-host-files-replay-x86`, card 626): plays a file trace again through the real link and engine,
against the game folder in read only. The engine writes the trace in the game (`Logs\wxl-host.files.trace`);
`tools/files_trace_synth.py` makes one of a world load from real files of the patch folders (a fresh set of files
never read is a cold start). `wxl-host-files-replay-x86 --engine <exe> --trace <file> [--engine-args "--io-latency 8 ..."]
[--timing asap|trace] [--spin none|short|full|auto]` prints the latency of each call by thread; `--analyze <trace>`
prints waits and services by thread, call and lane. Results: ARCHITECTURE.md 4.2 bis.

`FilesCheck.cpp` (`wxl-host-files-check`, x64, card 631): the engine's lookups against Wow.exe's own Storm, replayed source by
source (an archive by the hash of the name, a patch folder by a probe of the disk), on the game folder in read only,
with the chain a session asked for (`--chain-log Logs\wxl-host.log`). `--all` checks every name the chain
holds (2026-11-14: 344 385 names, all agree); `--names <file>` diagnoses a list (or the journal); `--trace <file>`
diagnoses the opens and existence tests of a file trace that found nothing.

`InflateBench.cpp` (`wxl-host-inflate-bench`, x64, card 755): the zlib sectors of the game's archives inflated by StormLib's
zlib 1.2.5 and by libdeflate (`wxl/host/assets/Inflate.hpp`), on the game folder in read only. `--data <Data folder>`
first reads every file of the archives through both and compares them byte for byte (`check: … different`), then
times a sample (`--sample-mib`, warm system cache) on one thread and on `--check-threads`: read time and time inside
the inflater, best of `--passes`. Results: `.memory` fiche `host-inflate-libdeflate-755`.

`KernelsBench.cpp` (`wxl-host-kernels-bench-x64`, `wxl-host-kernels-bench-x86`, card 752): every variant of the kernels of
`kernels/` (nanobench, median of 11 epochs). `--only hash|copy`, `--quick`. Hash: FNV-1a byte by byte (the pipeline
key before card 757, XXH3 since), XXH64 (`Hash64.hpp`), XXH3 per level, CRC-32C per level, hot data. Copy: memcpy and CopyStream per level into
plain memory (wb), write-combined memory (wc, `PAGE_WRITECOMBINE`) and, x64 only, a buffer made like the replay's
"frame staging" ring (gpu) and the same in the GPU's system heap (gpu-sys), from a cold source (a 512 MiB area walked
through) or a hot one. It refuses to start while Wow.exe or WowError.exe runs.

## 2026-11-20, Ryzen 9 9950X, RTX 3060, kernels (card 752), machine 80 % busy (other builds)

Hash, ns per call, x64 (x86 in brackets where it differs):

| size | FNV-1a | XXH64 | XXH3 sse2 | XXH3 avx2 | XXH3 avx512 | CRC-32C sse2 | CRC-32C sse4.2 |
|---|---|---|---|---|---|---|---|
| 16 B | 14.7 (22.5) | 8.2 (14.3) | 5.1 (6.7) | 5.0 | 5.0 | 12.9 | 5.2 (4.6) |
| 128 B | 112.1 (175.2) | 15.2 (72.9) | 7.6 (17.5) | 7.5 | 6.8 | 59.0 | 15.8 (20.7) |
| 256 B | 214.3 (346.1) | 20.0 (125.9) | 23.2 (27.2) | 16.4 (21.0) | 15.0 (21.5) | 101.4 | 23.5 (39.2) |
| 4 KiB | 3 262 | 171 | 139 | 80 | 73 | 1 442 | 328 (573) |
| 1 MiB | 869 350 | 43 607 | 31 792 | 18 679 | 16 607 | 369 948 | 75 897 |

Copy, GB/s, x64, cold source: into wb memory CopyStream avx2 15.8-18.0 against memcpy 12.1-13.7 from 64 KiB to
4 MiB; into wc, gpu and gpu-sys memory every variant within noise of memcpy (14-21 GB/s); below 16 KiB into wc or gpu
memory with a hot source memcpy is faster (4 KiB: 45 and 22.5 GB/s, CopyStream 24 and 15-16: its fence), hence
`kStreamMinimum` = 16 KiB. The gpu buffer is device-local, host-visible, uncached (ReBAR); with the GPU idle and its
PCIe link at generation 1 (nvidia-smi), every variant wrote it at 2.85-2.88 GB/s.

## 2026-11-14, Ryzen 9 9950X (16 cores, SMT), machine 22-32 % busy, x86 terminal, x64 engine

QPC resolution 100 ns: below 0.3 us, read the "mean in a row" column.

### Round trips (us)

| Path | Spin | mean in a row | p50 | p99 | p99.9 | max | p99 / 60 Hz frame |
|---|---|---|---|---|---|---|---|
| call (slot) | full (50 us) | 111 ns | 0.10 | 1.40 | 2.10 | 16.7 | 0.008 % |
| message pair (rings) | full (50 us) | 266 ns | 0.10 | 0.60 | 3.40 | 16.8 | 0.004 % |
| call (slot) | short (5 us) | 106 ns | 0.10 | 0.80 | 1.10 | 22.9 | 0.005 % |
| message pair (rings) | short (5 us) | 188 ns | 0.20 | 0.70 | 2.60 | 25.5 | 0.004 % |
| call (slot) | none (event) | 7087 ns | 6.30 | 18.00 | 28.40 | 113.4 | 0.108 % |
| message pair (rings) | none (event) | 7956 ns | 7.80 | 18.50 | 26.20 | 565.4 | 0.111 % |

### Small messages, terminal -> engine

| Messages | Payload | Received | Out of order | Rate | Bytes/s | Per message |
|---|---|---|---|---|---|---|
| 4000000 | 64 B | 4000000 | 0 | 29.5 M/s | 2123 MB/s | 34 ns |

### Small reads, inline reply (us, spin full)

| Bytes | p50 | p99 | p99.9 | max | 1000 reads, p50 |
|---|---|---|---|---|---|
| 4 | 0.10 | 0.80 | 1.00 | 18.7 | 0.10 ms |
| 64 | 0.10 | 0.20 | 0.30 | 7.7 | 0.10 ms |
| 512 | 0.10 | 0.20 | 0.30 | 11.3 | 0.10 ms |
| 1900 | 0.20 | 1.00 | 1.30 | 63.7 | 0.20 ms |

### Large payloads, engine -> terminal buffer (spin full)

| Path | Size | p50 (us) | p99 (us) | Throughput (p50) | Copies |
|---|---|---|---|---|---|
| memcpy in this process (reference) | 4 KiB | 0.02 | 0.02 | 201.65 GB/s | 1 |
| memcpy in this process (reference) | 64 KiB | 0.52 | 0.57 | 125.58 GB/s | 1 |
| memcpy in this process (reference) | 1024 KiB | 13.90 | 42.00 | 75.44 GB/s | 1 |
| memcpy in this process (reference) | 16384 KiB | 660.10 | 1117.60 | 25.42 GB/s | 1 |
| arena lease, engine copies in | 4 KiB | 0.20 | 2.00 | 20.48 GB/s | 2 (engine in, terminal out) |
| arena lease, engine copies in | 64 KiB | 2.70 | 29.00 | 24.27 GB/s | 2 (engine in, terminal out) |
| arena lease, engine copies in | 1024 KiB | 46.60 | 110.70 | 22.50 GB/s | 2 (engine in, terminal out) |
| arena lease, engine copies in | 16384 KiB | 1566.60 | 2799.10 | 10.71 GB/s | 2 (engine in, terminal out) |
| arena lease, written in place | 4 KiB | 0.30 | 0.70 | 13.65 GB/s | 1 (terminal out) |
| arena lease, written in place | 64 KiB | 1.70 | 2.60 | 38.55 GB/s | 1 (terminal out) |
| arena lease, written in place | 1024 KiB | 23.40 | 87.90 | 44.81 GB/s | 1 (terminal out) |
| arena lease, written in place | 16384 KiB | 785.10 | 1357.40 | 21.37 GB/s | 1 (terminal out) |
| ring chunks (32 KiB) to the receiver | 4 KiB | 0.30 | 2.20 | 13.65 GB/s | 2 + receiver hop |
| ring chunks (32 KiB) to the receiver | 64 KiB | 2.20 | 3.30 | 29.79 GB/s | 2 + receiver hop |
| ring chunks (32 KiB) to the receiver | 1024 KiB | 55.60 | 68.60 | 18.86 GB/s | 2 + receiver hop |
| ring chunks (32 KiB) to the receiver | 16384 KiB | 1438.50 | 1765.60 | 11.66 GB/s | 2 + receiver hop |
| WriteProcessMemory | 4 KiB | 30.70 | 47.70 | 0.13 GB/s | 1 (kernel) |
| WriteProcessMemory | 64 KiB | 33.60 | 61.40 | 1.95 GB/s | 1 (kernel) |
| WriteProcessMemory | 1024 KiB | 75.90 | 111.10 | 13.82 GB/s | 1 (kernel) |
| WriteProcessMemory | 16384 KiB | 1605.80 | 2568.10 | 10.45 GB/s | 1 (kernel) |

Caveats: the engine's source buffer and the arena pages are warm (the same bytes every repetition); a real
decompressor's output is not. "Written in place" leaves the bytes the engine would produce out of the time: it
measures the transport when the decompressor writes into the lease itself. The x64 terminal gives the same
picture (`wxl-host-link-bench-x64`).

## wxl-host-gx-capture-bench-x86 (card 737)

The terminal's GX capture of the Vulkan switch, outside Wow.exe. A keyframe of the switch (`Logs\captures\<stamp>\
frame-000.gxcap`, written by `Gx.Capture` in game) is turned back into the client's device (CGxDevice image, render
states, pools with their bytes, buffers, textures with a texel callback, shaders), then its frame is played through the
capture's real entry points (`Registers`, `Locked`/`Unlocking`, `Draw`, `Clear`, `Target`, `Copy`, `Stretch`,
`SceneBegin`, `Present`) for N frames. The first frame sends everything; the next ones only what the capture finds
changed, as in game.

```
wxl-host-gx-capture-bench-x86 --capture <frame.gxcap> [--frames N] [--detail] [--engine <wxl-host64.exe>]
                        [--png <out.png>] [--digests <out.txt>]
```

- Per frame: the capture's cost on the calling thread by kind (draws, pool data, constants, stream writes, the rest),
  the stream's bytes by chunk kind, and a digest of what the draws give the host.
- `--detail`: the draws' steps (shaders, textures, buffers, device state, render states, record). The timers cost about
  as much as the steps: compare the steps with each other, not with a run without `--detail`.
- `--digests`: one digest per draw, clear and target (state, render states, registers, the bound buffers with their
  pools' bytes, the bound textures' texels, the shaders' code; ids replaced by their order of appearance). Two builds
  of the capture give the host the same inputs when their files are equal.
- `--engine`: the stream goes into the real engine through the switch's `SwitchDisplay`; `--png` writes the image of
  the last frame. The thread is pinned to one core.
