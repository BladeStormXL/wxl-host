// Crc32c, base variant: slicing by 8 (Intel, "A Systematic Approach to Building High Performance Software-Based CRC
// Generators", Kounavis and Berry, 2005), eight tables of 256 entries for the reflected Castagnoli polynomial
// 0x82F63B78 (RFC 3720, B.4), built at compile time. Compiled without /arch.

#include "Variants.hpp"

#include <string.h>

namespace wxl::host::kernels::variants
{
    namespace
    {
        constexpr uint32_t kPolynomial = 0x82F63B78u;

        struct Tables
        {
            uint32_t t[8][256];
        };

        constexpr Tables MakeTables()
        {
            Tables tables{};
            for (uint32_t i = 0; i < 256; ++i)
            {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? kPolynomial : 0u);
                tables.t[0][i] = c;
            }
            for (uint32_t i = 0; i < 256; ++i)
                for (int s = 1; s < 8; ++s) tables.t[s][i] = (tables.t[s - 1][i] >> 8) ^ tables.t[0][tables.t[s - 1][i] & 0xFF];
            return tables;
        }

        constexpr Tables kTables = MakeTables();
    }

    uint32_t Crc32cSse2(const void* data, size_t size, uint32_t crc)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        const auto& t = kTables.t;
        uint32_t    c = ~crc;
        for (; size && (reinterpret_cast<uintptr_t>(p) & 7); --size) c = (c >> 8) ^ t[0][(c ^ *p++) & 0xFF];
        for (; size >= 8; size -= 8, p += 8)
        {
            uint32_t lo, hi;
            memcpy(&lo, p, 4);
            memcpy(&hi, p + 4, 4);
            lo ^= c;
            c = t[7][lo & 0xFF] ^ t[6][(lo >> 8) & 0xFF] ^ t[5][(lo >> 16) & 0xFF] ^ t[4][lo >> 24] ^ t[3][hi & 0xFF] ^
                t[2][(hi >> 8) & 0xFF] ^ t[1][(hi >> 16) & 0xFF] ^ t[0][hi >> 24];
        }
        for (; size; --size) c = (c >> 8) ^ t[0][(c ^ *p++) & 0xFF];
        return ~c;
    }
}
