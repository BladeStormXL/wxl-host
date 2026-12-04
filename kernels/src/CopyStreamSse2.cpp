// CopyStream, Sse2 variant: non-temporal stores (MOVNTDQ, 16 bytes (SSE2)) in whole 64-byte lines, compiled without /arch (MSVC's SSE2 base).
// A non-temporal store does not read the destination's line first and goes to the write-combining buffers (Intel SDM
// vol. 1, 10.4.6.2 "Caching of Temporal vs. Non-Temporal Data"; vol. 3A, 11.3.1): what a copy into memory the GPU reads
// wants. The head up to the first 64-byte boundary of the destination and the tail are plain memcpy; the whole copy
// is fenced (SFENCE) before return, as non-temporal stores are weakly ordered.

#include "Variants.hpp"

#include <immintrin.h>
#include <string.h>

namespace wxl::host::kernels::variants
{
    void CopyStreamSse2(void* destination, const void* source, size_t size)
    {
        auto*       d = static_cast<uint8_t*>(destination);
        const auto* s = static_cast<const uint8_t*>(source);
        if (size < kStreamMinimumBytes)
        {
            memcpy(d, s, size);
            return;
        }
        const size_t head = (0 - reinterpret_cast<uintptr_t>(d)) & 63;
        memcpy(d, s, head);
        d += head;
        s += head;
        size -= head;
        for (; size >= 64; size -= 64, d += 64, s += 64)
        {
            const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 0));
            const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 16));
            const __m128i v2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 32));
            const __m128i v3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 48));
            _mm_stream_si128(reinterpret_cast<__m128i*>(d + 0), v0);
            _mm_stream_si128(reinterpret_cast<__m128i*>(d + 16), v1);
            _mm_stream_si128(reinterpret_cast<__m128i*>(d + 32), v2);
            _mm_stream_si128(reinterpret_cast<__m128i*>(d + 48), v3);
        }
        memcpy(d, s, size);
        _mm_sfence();
    }
}
