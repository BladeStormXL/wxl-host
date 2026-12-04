// Hash64, Sse2 variant: XXH3-64 from deps/xxHash with its SSE2 accumulation loop, compiled without /arch (MSVC's SSE2 base).
// XXH_INLINE_ALL makes every xxHash function static to this unit, so none is shared with code built for another
// instruction set (ODR; checked by the wxl-host-kernels-odr test). XXH3 hashes inputs up to 240 bytes without vectors: the
// variants differ above that (xxhash.h, XXH3_hashLong_64b).

#define XXH_INLINE_ALL
#define XXH_VECTOR XXH_SSE2
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <xxhash.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "Variants.hpp"

namespace wxl::host::kernels::variants
{
    uint64_t Hash64Sse2(const void* data, size_t size, uint64_t seed)
    {
        return XXH3_64bits_withSeed(data, size, seed);
    }
}
