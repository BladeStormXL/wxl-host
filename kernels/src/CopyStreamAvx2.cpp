// CopyStream, Avx2 variant: non-temporal stores (VMOVNTDQ ymm, 32 bytes (AVX)) in whole 64-byte lines, compiled with /arch:AVX2.
// A non-temporal store does not read the destination's line first and goes to the write-combining buffers (Intel SDM
// vol. 1, 10.4.6.2 "Caching of Temporal vs. Non-Temporal Data"; vol. 3A, 11.3.1): what a copy into memory the GPU reads
// wants. The head up to the first 64-byte boundary of the destination and the tail are plain memcpy; the whole copy
// is fenced (SFENCE) before return, as non-temporal stores are weakly ordered.

#include "Variants.hpp"

#include <immintrin.h>
#include <string.h>

namespace wxl::host::kernels::variants
{
    void CopyStreamAvx2(void* destination, const void* source, size_t size)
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
            const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s + 0));
            const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s + 32));
            _mm256_stream_si256(reinterpret_cast<__m256i*>(d + 0), v0);
            _mm256_stream_si256(reinterpret_cast<__m256i*>(d + 32), v1);
        }
        memcpy(d, s, size);
        _mm_sfence();
    }
}
