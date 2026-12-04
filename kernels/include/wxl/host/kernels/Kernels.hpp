// Kernels with one variant per instruction set, picked once at start from what the processor and the OS allow: the
// host uses what recent machines offer, always with a compatible variant chosen at run time, and the log says which
// and why.
//
// Each kernel has a base variant every machine runs (SSE2: the x86 and x64 floor of MSVC's code), and may have
// SSE4.2, AVX2 and AVX-512 variants. Select() fills the active table once, from the Kernels setting and the detected
// features: each kernel takes its best variant at or below the chosen level. Until Select() runs, the base variants
// are active, so a call is always correct; every variant returns exactly what the base one returns (tests/kernels).
//
// The variants live in their own translation units, compiled with their /arch and including no inline code shared
// with the rest of the program (kernels/CMakeLists.txt; the wxl-host-kernels-odr test checks their objects).
//
// Built in both trees: the terminal (x86) and the engine (x64) link the same library.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wxl::host::cpu
{
    struct Features;
}

namespace wxl::host::kernels
{
    /// An instruction-set level. A level holds the one below it.
    enum class Level : uint8_t
    {
        Sse2   = 0,  ///< the base: SSE2 (MSVC's floor for x86 and x64)
        Sse42  = 1,  ///< + SSE3, SSSE3, SSE4.1, SSE4.2 (CRC32), POPCNT (x86-64-v2)
        Avx2   = 2,  ///< + AVX, AVX2, FMA, BMI1, BMI2, LZCNT, MOVBE, F16C, with YMM saved by the OS (x86-64-v3, /arch:AVX2)
        Avx512 = 3,  ///< + AVX-512 F, CD, BW, DQ, VL, with ZMM saved by the OS (x86-64-v4, /arch:AVX512)
    };
    constexpr int kLevelCount = 4;

    /// "sse2", "sse4.2", "avx2", "avx512".
    const char* LevelName(Level level);

    /// The Kernels setting: auto (the best the machine allows) or a level to cap at (a lower level forced to compare,
    /// or a higher one that the machine refuses: the log says so and the best allowed is taken).
    struct Request
    {
        bool  automatic = true;
        Level cap       = Level::Avx512;
    };

    /// "auto", "sse2", "sse42" (or "sse4.2"), "avx2", "avx512", any case; false for anything else.
    bool ParseRequest(std::string_view text, Request& out);

    /// The highest level the processor and the OS allow. @p refused (if not null) gets why the next level up is not
    /// allowed ("avx512: no avx512bw"), or an empty string at the top.
    Level Supported(const cpu::Features& features, const char** refused = nullptr);

    // ---- The kernels ------------------------------------------------------------------------------------------

    /// XXH3-64 of @p size bytes with @p seed (xxHash 0.8, deps/xxHash): XXH3_64bits_withSeed, bit for bit.
    using Hash64Fn = uint64_t (*)(const void* data, size_t size, uint64_t seed);
    /// CRC-32C (Castagnoli, iSCSI; reflected 0x82F63B78, init and final xor ~0): @p crc is the value of the bytes
    /// before (0 to start), so Crc32c(b, Crc32c(a)) == Crc32c(a + b).
    using Crc32cFn = uint32_t (*)(const void* data, size_t size, uint32_t crc);
    /// Copies @p size bytes to memory the CPU does not read back soon (write-combined memory the GPU reads, a large
    /// staging area): non-temporal stores in full cache lines, without reading the destination; below
    /// kStreamMinimum bytes, a plain memcpy. The stores are fenced (sfence) before it returns. No overlap.
    using CopyFn = void (*)(void* destination, const void* source, size_t size);
    /// Tests @p count AABBs against 6 frustum planes (inside iff nx*px + ny*py + nz*pz + d >= 0 for the box's
    /// p-vertex on all 6 planes) and writes visible indices into @p outIndices (capacity >= @p count). Returns count
    /// of visible indices written. All variants (Scalar, SSE2, AVX2, AVX-512) are bit-exact identical.
    using CullFrustumIndicesFn = size_t (*)(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);
    /// Tests @p count AABBs against 6 frustum planes and writes 1 (visible) or 0 (culled) per box into @p outMask
    /// (capacity >= @p count). Bit-exact identical across Scalar, SSE2, AVX2, and AVX-512.
    using CullFrustumMaskFn = void (*)(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);

    /// Below this, CopyStream is a memcpy (the bench: see wxl_docs: host/kernels.md#bench).
    constexpr size_t kStreamMinimum = 16384;

    struct Table
    {
        Hash64Fn             hash64             = nullptr;
        Crc32cFn             crc32c             = nullptr;
        CopyFn               copyStream         = nullptr;
        CullFrustumIndicesFn cullFrustumIndices = nullptr;
        CullFrustumMaskFn    cullFrustumMask    = nullptr;
        Level                hash64Level{}, crc32cLevel{}, copyLevel{}, cullLevel{};
    };

    /// The table with each kernel's best variant at or below @p cap (tests and benches call each variant this way).
    /// It ignores the machine: the caller checks Supported() before calling a variant above it.
    Table TableFor(Level cap);

    struct Choice
    {
        Request request;
        Level   supported = Level::Sse2;  ///< what the machine allows
        Level   chosen    = Level::Sse2;  ///< the cap applied to every kernel
        Table   table;
        char    line[640] = {};  ///< "kernels: ..." for the log, without a prefix
    };

    /// Fills the active table, once at start, before any other thread calls a kernel; later calls replace it (tests).
    const Choice& Select(const Request& request, const cpu::Features& features);
    /// The last Select(), or the base table before any.
    const Choice& Current();

    namespace detail
    {
        extern Table g_active;
    }

    inline uint64_t Hash64(const void* data, size_t size, uint64_t seed = 0)
    {
        return detail::g_active.hash64(data, size, seed);
    }

    inline uint32_t Crc32c(const void* data, size_t size, uint32_t crc = 0)
    {
        return detail::g_active.crc32c(data, size, crc);
    }

    inline void CopyStream(void* destination, const void* source, size_t size)
    {
        detail::g_active.copyStream(destination, source, size);
    }

    inline size_t CullFrustumIndices(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices)
    {
        return detail::g_active.cullFrustumIndices(nx, ny, nz, d, minX, minY, minZ, maxX, maxY, maxZ, count, outIndices);
    }

    inline void CullFrustumMask(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask)
    {
        detail::g_active.cullFrustumMask(nx, ny, nz, d, minX, minY, minZ, maxX, maxY, maxZ, count, outMask);
    }

    /// Explicit scalar reference entry points for unit tests and ISA parity benchmarks.
    size_t CullFrustumIndicesScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);

    void CullFrustumMaskScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);
}
