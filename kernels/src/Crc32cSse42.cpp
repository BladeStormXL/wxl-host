// Crc32c, SSE4.2 variant: the CRC32 instruction (Intel SDM vol. 2A, CRC32: polynomial 0x11EDC6F41, the
// Castagnoli one), 8 bytes per instruction on x64 and 4 on x86 (no 64-bit form in 32-bit mode). One chain: the
// instruction's latency (3 cycles) bounds it to about 8 bytes per 3 cycles; enough for keys of a few hundred bytes.
// Compiled with /arch:SSE4.2 where MSVC has it (kernels/CMakeLists.txt).

#include "Variants.hpp"

#include <nmmintrin.h>
#include <string.h>

namespace wxl::host::kernels::variants
{
    uint32_t Crc32cSse42(const void* data, size_t size, uint32_t crc)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        uint32_t    c = ~crc;
        for (; size && (reinterpret_cast<uintptr_t>(p) & 7); --size) c = _mm_crc32_u8(c, *p++);
#if defined(_M_X64)
        uint64_t c64 = c;
        for (; size >= 32; size -= 32, p += 32)
        {
            uint64_t v[4];
            memcpy(v, p, 32);
            c64 = _mm_crc32_u64(c64, v[0]);
            c64 = _mm_crc32_u64(c64, v[1]);
            c64 = _mm_crc32_u64(c64, v[2]);
            c64 = _mm_crc32_u64(c64, v[3]);
        }
        for (; size >= 8; size -= 8, p += 8)
        {
            uint64_t v;
            memcpy(&v, p, 8);
            c64 = _mm_crc32_u64(c64, v);
        }
        c = static_cast<uint32_t>(c64);
#else
        for (; size >= 4; size -= 4, p += 4)
        {
            uint32_t v;
            memcpy(&v, p, 4);
            c = _mm_crc32_u32(c, v);
        }
#endif
        for (; size; --size) c = _mm_crc32_u8(c, *p++);
        return ~c;
    }
}
