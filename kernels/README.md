# kernels

Kernels with one variant per instruction set, chosen once at start from what the processor and the OS allow
(card 752). Built in both trees: the terminal (x86) and the engine (x64) link the same `wxl-host-kernels` library.

## API (`include/wxl/host/kernels/Kernels.hpp`)

| Kernel | What | Variants |
|---|---|---|
| `Hash64(data, size, seed)` | XXH3-64 from `deps/xxHash`, bit for bit `XXH3_64bits_withSeed` | sse2, avx2, avx512 |
| `Crc32c(data, size, crc)` | CRC-32C (Castagnoli, iSCSI), chainable | sse2 (slicing by 8), sse4.2 (CRC32 instruction) |
| `CopyStream(dst, src, size)` | copy into memory the CPU does not read back: non-temporal stores in whole lines, `memcpy` below `kStreamMinimum`, fenced | sse2, avx2, avx512 |

- `cpu::Detect()` (`protocol/include/wxl/host/cpu/Features.hpp`): cpuid and XCR0; AVX, AVX2 and AVX-512 count only when the
  OS saves their registers.
- `Select(request, features)` fills the active table once, before other threads call a kernel, and returns the log
  line. Before it, the base variants are active (the table is constant-initialised), so a call is always correct.
- `TableFor(level)` gives each kernel's variant at or below a level: tests and benches call every variant this way.

## Levels

`avx512` (AVX-512 F, CD, BW, DQ, VL, ZMM saved) > `avx2` (AVX, AVX2, FMA, BMI1, BMI2, LZCNT, MOVBE, F16C, YMM saved)
> `sse4.2` (SSE3 to SSE4.2, POPCNT) > `sse2`. These are MSVC's `/arch` levels, x86-64-v4 to v1: what code compiled
with that `/arch` may use. Each kernel takes its best variant at or below the chosen level.

Setting `[Terminal] Kernels` = `auto` (default), `sse2`, `sse42`, `avx2` or `avx512`; the terminal passes it to the
engine (`--kernels`). A level the machine refuses is never taken. Log lines:

```
terminal: kernels: auto -> avx512 (the best this machine allows): hash64 xxh3 avx512, crc32c sse4.2, copy-stream avx512 (non-temporal from 16 KiB); cpu <brand>, <vendor>: <features>, xcr0 0xe7
host: kernels: ...
```

## Rules for a variant's unit (ODR)

Each variant is a `.cpp` of its own, in an object library per level compiled with that level's `/arch`. An inline
function emitted in such a unit (a STL or CRT helper, a header of ours) carries that `/arch`'s instructions, and the
linker keeps one copy for every caller: a machine without AVX2 could then run AVX2 code. So a variant's unit:

- includes only `Variants.hpp` (declarations), C headers and the intrinsics headers (`xxhash.h` with
  `XXH_INLINE_ALL`, which makes all of xxHash static);
- keeps every helper `static` or in an unnamed namespace;
- never includes `Kernels.hpp` or `Features.hpp`.

`wxl-host-kernels-odr` (ctest) reads the objects built above the base with `dumpbin /symbols` and fails on any external
symbol they define besides the variants and the compiler's value-named constants (`__ymm@...`).

## Bench

`wxl-host-kernels-bench-x64` / `-x86` (`bench/KernelsBench.cpp`, nanobench): every variant, hash sizes 16 B to 1 MiB,
copies 4 KiB to 16 MiB into plain, write-combined and (x64) GPU staging memory. It refuses to run while the game runs.
Results of the 9950X: the `.memory` card `host-noyaux-simd-752` of the project.
