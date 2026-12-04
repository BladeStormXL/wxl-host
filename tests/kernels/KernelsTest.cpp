// wxl-host-kernels-tests, both trees: the detection and the choice of the level, and every variant this machine runs
// against an independent reference, byte for byte: XXH3 from xxHash compiled here as plain scalar code, CRC-32C bit by
// bit, and memcpy. Sizes 0 to a few KiB one by one, every alignment, and random sizes up to 4 MiB. A variant above what
// the machine allows is skipped and the test says so.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/host/cpu/Features.hpp"
#include "wxl/host/kernels/Kernels.hpp"

#define XXH_INLINE_ALL
#define XXH_VECTOR XXH_SCALAR
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <xxhash.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace wxl::host;
using kernels::Level;

namespace
{
    const cpu::Features& Machine()
    {
        static const cpu::Features f = cpu::Detect();
        return f;
    }

    std::vector<Level> Runnable()
    {
        std::vector<Level> levels;
        const Level        top = kernels::Supported(Machine());
        for (int l = 0; l < kernels::kLevelCount; ++l)
        {
            if (static_cast<Level>(l) <= top) levels.push_back(static_cast<Level>(l));
            else MESSAGE("level " << std::string(kernels::LevelName(static_cast<Level>(l))) << " skipped: this machine does not allow it");
        }
        return levels;
    }

    std::vector<uint8_t> Random(size_t size, uint32_t seed)
    {
        std::vector<uint8_t> bytes(size);
        std::mt19937         rng(seed);
        for (auto& b : bytes) b = static_cast<uint8_t>(rng());
        return bytes;
    }

    uint32_t Crc32cBitwise(const void* data, size_t size, uint32_t crc)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        uint32_t    c = ~crc;
        for (size_t i = 0; i < size; ++i)
        {
            c ^= p[i];
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? 0x82F63B78u : 0u);
        }
        return ~c;
    }

    cpu::Features Profile(bool avx2, bool avx512, bool zmmOs)
    {
        cpu::Features f;
        f.sse2 = f.sse3 = f.ssse3 = f.sse41 = f.sse42 = f.popcnt = f.cx16 = f.crc32 = true;
        f.osxsave = f.xsave = true;
        f.avxCpu = f.avx = f.ymmOs = avx2;
        f.avx2Cpu = f.avx2 = f.fma = f.bmi1 = f.bmi2 = f.lzcnt = f.movbe = f.f16c = avx2;
        f.xcr0       = avx2 ? (zmmOs ? 0xE7 : 0x7) : 0x3;
        f.zmmOs      = zmmOs;
        f.avx512fCpu = f.avx512cdCpu = f.avx512bwCpu = f.avx512dqCpu = f.avx512vlCpu = avx512;
        f.avx512f = f.avx512cd = f.avx512bw = f.avx512dq = f.avx512vl = avx512 && zmmOs;
        return f;
    }
}

TEST_CASE("features: this machine, and what follows from what")
{
    const cpu::Features& f = Machine();
    const char*          refused = "";
    const Level          top     = kernels::Supported(f, &refused);
    std::printf("cpu %s (%s, family 0x%X model 0x%X): xcr0 0x%llx, supported %s%s%s\n", f.brand, f.vendor, f.family, f.model,
                static_cast<unsigned long long>(f.xcr0), kernels::LevelName(top), *refused ? ", refused " : "", refused);
    CHECK(f.sse2);
    CHECK((!f.avx || f.ymmOs));
    CHECK((!f.avx2 || f.avx));
    CHECK((!f.avx512f || f.zmmOs));
    CHECK((!f.avx512bw || f.avx512f));
    CHECK(f.crc32 == f.sse42);
#if defined(_M_X64)
    CHECK(cpu::MeetsEngineFloor(f));
#endif
}

TEST_CASE("the level: profiles, the OS' state, the setting")
{
    const char* refused = "";
    CHECK(kernels::Supported(Profile(true, true, true), &refused) == Level::Avx512);
    CHECK(std::string(refused).empty());
    // A processor with AVX2 but without AVX-512.
    CHECK(kernels::Supported(Profile(true, false, false), &refused) == Level::Avx2);
    CHECK(std::string(refused) == "avx512: no avx512f");
    // AVX-512 in the processor, but an OS that does not save ZMM: cpuid alone would be wrong.
    CHECK(kernels::Supported(Profile(true, true, false), &refused) == Level::Avx2);
    CHECK(std::string(refused).find("ZMM") != std::string::npos);
    CHECK(kernels::Supported(Profile(false, false, false), &refused) == Level::Sse42);
    CHECK(std::string(refused) == "avx2: no avx");
    cpu::Features old = Profile(false, false, false);
    old.sse42 = old.popcnt = old.crc32 = false;
    CHECK(kernels::Supported(old, &refused) == Level::Sse2);

    kernels::Request r;
    CHECK(kernels::ParseRequest("AUTO", r));
    CHECK(r.automatic);
    CHECK(kernels::ParseRequest("avx2", r));
    CHECK((!r.automatic && r.cap == Level::Avx2));
    CHECK(kernels::ParseRequest("sse4.2", r));
    CHECK(r.cap == Level::Sse42);
    CHECK_FALSE(kernels::ParseRequest("avx10", r));

    // Forced above the machine: the best allowed, and the line says why.
    kernels::Request high{ false, Level::Avx512 };
    const kernels::Choice& c = kernels::Select(high, Profile(true, false, false));
    CHECK(c.chosen == Level::Avx2);
    CHECK(c.table.copyLevel == Level::Avx2);
    CHECK(c.table.cullLevel == Level::Avx2);
    CHECK(c.table.crc32cLevel == Level::Sse42);
    CHECK(std::string(c.line).find("refused avx512: no avx512f") != std::string::npos);
    // Forced below.
    const kernels::Choice& low = kernels::Select(kernels::Request{ false, Level::Sse2 }, Machine());
    CHECK(low.chosen == Level::Sse2);
    CHECK(kernels::Current().table.hash64 == kernels::TableFor(Level::Sse2).hash64);
    const kernels::Choice& automatic = kernels::Select(kernels::Request{}, Machine());
    std::printf("%s\n", automatic.line);
    CHECK(automatic.chosen == kernels::Supported(Machine()));
}

TEST_CASE("hash64: every variant is XXH3-64, bit for bit")
{
    CHECK(XXH3_64bits_withSeed(nullptr, 0, 0) == 0x2D06800538D394C2ull);  // xxHash's own test vector (sanity_test_vectors.h)
    const std::vector<uint8_t> data = Random((4u << 20) + 64, 752);
    std::mt19937_64            rng(1);
    for (const Level level : Runnable())
    {
        const kernels::Table t = kernels::TableFor(level);
        INFO("level ", std::string(kernels::LevelName(level)));
        CHECK(t.hash64(nullptr, 0, 0) == 0x2D06800538D394C2ull);
        size_t compared = 0, failures = 0;
        for (size_t size = 0; size <= 4096; ++size)
        {
            const size_t   offset = size % 64;
            const uint64_t seed   = size & 1 ? rng() : 0;
            failures += t.hash64(data.data() + offset, size, seed) != XXH3_64bits_withSeed(data.data() + offset, size, seed);
            ++compared;
        }
        for (int i = 0; i < 400; ++i)
        {
            const size_t   size   = static_cast<size_t>(rng() % (4u << 20));
            const size_t   offset = static_cast<size_t>(rng() % 64);
            const uint64_t seed   = rng();
            failures += t.hash64(data.data() + offset, size, seed) != XXH3_64bits_withSeed(data.data() + offset, size, seed);
            ++compared;
        }
        CHECK(failures == 0);
        MESSAGE(std::string(kernels::LevelName(level)) << ": " << compared << " inputs compared");
    }
}

TEST_CASE("crc32c: every variant is CRC-32C, bit for bit")
{
    const char check[] = "123456789";
    CHECK(Crc32cBitwise(check, 9, 0) == 0xE3069283u);  // the check value of CRC-32/ISCSI
    const std::vector<uint8_t> data = Random((1u << 20) + 64, 7);
    std::mt19937               rng(2);
    for (const Level level : Runnable())
    {
        const kernels::Table t = kernels::TableFor(level);
        INFO("level ", std::string(kernels::LevelName(level)));
        CHECK(t.crc32c(check, 9, 0) == 0xE3069283u);
        size_t failures = 0, compared = 0;
        for (size_t size = 0; size <= 2048; ++size)
            for (size_t offset = 0; offset < 8; ++offset)
            {
                failures += t.crc32c(data.data() + offset, size, 0) != Crc32cBitwise(data.data() + offset, size, 0);
                ++compared;
            }
        for (int i = 0; i < 40; ++i)
        {
            const size_t size   = rng() % (1u << 20);
            const size_t offset = rng() % 64;
            failures += t.crc32c(data.data() + offset, size, 0) != Crc32cBitwise(data.data() + offset, size, 0);
            // Chained in two pieces.
            const size_t cut = size ? rng() % size : 0;
            failures += t.crc32c(data.data() + offset + cut, size - cut, t.crc32c(data.data() + offset, cut, 0)) !=
                        Crc32cBitwise(data.data() + offset, size, 0);
            compared += 2;
        }
        CHECK(failures == 0);
        MESSAGE(std::string(kernels::LevelName(level)) << ": " << compared << " inputs compared");
    }
}

namespace
{
    /// Copies @p size bytes with @p copy at the given alignments into a destination with 64 guard bytes on each side;
    /// true when the bytes match and no guard byte changed.
    bool CopyMatches(kernels::CopyFn copy, uint8_t* arena, size_t arenaSize, const uint8_t* source, size_t size, size_t dstAlign)
    {
        uint8_t* const destination = arena + 64 + dstAlign;
        if (64 + dstAlign + size + 64 > arenaSize) return false;
        std::memset(arena, 0xA5, 64 + dstAlign + size + 64);
        copy(destination, source, size);
        if (std::memcmp(destination, source, size) != 0) return false;
        for (size_t i = 0; i < 64 + dstAlign; ++i)
            if (arena[i] != 0xA5) return false;
        for (size_t i = 0; i < 64; ++i)
            if (destination[size + i] != 0xA5) return false;
        return true;
    }
}

TEST_CASE("copy-stream: every variant copies exactly, at every alignment, into plain and write-combined memory")
{
    const size_t               maxSize = 4u << 20;
    const std::vector<uint8_t> data    = Random(maxSize + 64, 3);
    std::vector<uint8_t>       arena(maxSize + 256);
    std::mt19937               rng(4);
    for (const Level level : Runnable())
    {
        const kernels::Table t = kernels::TableFor(level);
        INFO("level ", std::string(kernels::LevelName(level)));
        size_t failures = 0, compared = 0;
        // Every size to 3 x the threshold, the alignments turning.
        for (size_t size = 0; size <= 3 * kernels::kStreamMinimum; ++size)
        {
            failures += !CopyMatches(t.copyStream, arena.data(), arena.size(), data.data() + (size * 7) % 64, size, size % 64);
            ++compared;
        }
        // Every pair of alignments around the threshold and past a few lines.
        for (const size_t size : { kernels::kStreamMinimum - 1, kernels::kStreamMinimum, kernels::kStreamMinimum + 1, kernels::kStreamMinimum + 63,
                                   kernels::kStreamMinimum + 64 * 3 + 5, size_t{ 65536 + 17 } })
            for (size_t src = 0; src < 64; ++src)
                for (size_t dst = 0; dst < 64; ++dst)
                {
                    failures += !CopyMatches(t.copyStream, arena.data(), arena.size(), data.data() + src, size, dst);
                    ++compared;
                }
        for (int i = 0; i < 200; ++i)
        {
            const size_t size = rng() % maxSize;
            failures += !CopyMatches(t.copyStream, arena.data(), arena.size(), data.data() + rng() % 64, size, rng() % 64);
            ++compared;
        }
        CHECK(failures == 0);
        MESSAGE(std::string(kernels::LevelName(level)) << ": " << compared << " copies compared");

        // Write-combined memory, as a mapping of GPU memory is (VirtualAlloc PAGE_WRITECOMBINE).
        const size_t wcSize = (1u << 20) + 256;
        auto* wc = static_cast<uint8_t*>(VirtualAlloc(nullptr, wcSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE | PAGE_WRITECOMBINE));
        REQUIRE(wc != nullptr);
        size_t wcFailures = 0;
        for (const size_t size : { size_t{ 100 }, kernels::kStreamMinimum, size_t{ 4096 * 3 + 7 }, size_t{ 224 * 1024 }, size_t{ 1u << 20 } })
            wcFailures += !CopyMatches(t.copyStream, wc, wcSize, data.data() + 3, size, size % 61);
        CHECK(wcFailures == 0);
        VirtualFree(wc, 0, MEM_RELEASE);
    }
}

TEST_CASE("cull-frustum: every variant matches scalar, bit for bit")
{
    const float nx[6] = {  0.70710678f, -0.70710678f,  0.0f,         0.0f,        0.0f,  0.0f };
    const float ny[6] = {  0.0f,         0.0f,         0.70710678f, -0.70710678f, 0.0f,  0.0f };
    const float nz[6] = {  0.70710678f,  0.70710678f,  0.70710678f,  0.70710678f, 1.0f, -1.0f };
    const float d[6]  = {  0.0f,         0.0f,         0.0f,         0.0f,       -1.0f,  100.0f };

    constexpr size_t kMaxBoxes = 4097;
    std::vector<float> minX(kMaxBoxes), minY(kMaxBoxes), minZ(kMaxBoxes);
    std::vector<float> maxX(kMaxBoxes), maxY(kMaxBoxes), maxZ(kMaxBoxes);

    std::mt19937 rng(862);
    std::uniform_real_distribution<float> posDist(-120.0f, 120.0f);
    std::uniform_real_distribution<float> zDist(-20.0f, 120.0f);
    std::uniform_real_distribution<float> extDist(0.0f, 5.0f);
    for (size_t i = 0; i < kMaxBoxes; ++i)
    {
        const float cx = posDist(rng), cy = posDist(rng), cz = zDist(rng);
        const float ex = extDist(rng), ey = extDist(rng), ez = extDist(rng);
        minX[i] = cx - ex; maxX[i] = cx + ex;
        minY[i] = cy - ey; maxY[i] = cy + ey;
        minZ[i] = cz - ez; maxZ[i] = cz + ez;
    }
    // Include exact boundary boxes (dist == 0 and -0.0f).
    minX[0] = -1.0f; maxX[0] = 1.0f; minY[0] = -1.0f; maxY[0] = 1.0f; minZ[0] = 0.0f; maxZ[0] = 1.0f;
    minX[1] = -1.0f; maxX[1] = 1.0f; minY[1] = -1.0f; maxY[1] = 1.0f; minZ[1] = 100.0f; maxZ[1] = 105.0f;

    const size_t sizes[] = { 0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 1000, kMaxBoxes };
    std::vector<uint32_t> refIdx(kMaxBoxes), gotIdx(kMaxBoxes);
    std::vector<uint8_t>  refMask(kMaxBoxes), gotMask(kMaxBoxes);

    for (const Level level : Runnable())
    {
        const kernels::Table t = kernels::TableFor(level);
        INFO("level ", std::string(kernels::LevelName(level)));
        for (const size_t n : sizes)
        {
            const size_t refCount = kernels::CullFrustumIndicesScalar(
                nx, ny, nz, d, minX.data(), minY.data(), minZ.data(), maxX.data(), maxY.data(), maxZ.data(), n, refIdx.data());
            const size_t gotCount = t.cullFrustumIndices(
                nx, ny, nz, d, minX.data(), minY.data(), minZ.data(), maxX.data(), maxY.data(), maxZ.data(), n, gotIdx.data());
            REQUIRE(gotCount == refCount);
            if (refCount > 0)
            {
                CHECK(std::memcmp(gotIdx.data(), refIdx.data(), refCount * sizeof(uint32_t)) == 0);
            }

            kernels::CullFrustumMaskScalar(
                nx, ny, nz, d, minX.data(), minY.data(), minZ.data(), maxX.data(), maxY.data(), maxZ.data(), n, refMask.data());
            t.cullFrustumMask(
                nx, ny, nz, d, minX.data(), minY.data(), minZ.data(), maxX.data(), maxY.data(), maxZ.data(), n, gotMask.data());
            if (n > 0)
            {
                CHECK(std::memcmp(gotMask.data(), refMask.data(), n) == 0);
            }
        }
    }
}
