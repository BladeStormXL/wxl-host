// CullFrustum, AVX-512 variant: 16-wide AABB-vs-6-planes p-vertex culling compiled with /arch:AVX512
// (AVX-512 F, CD, BW, DQ, VL). Uses hardware vpcompressd (_mm512_mask_compressstoreu_epi32) and masked tail
// loads/stores, with exact non-FMA operation tree ((nx*px)+(ny*py))+((nz*pz)+d) >= 0.0f for bit-exact parity.

#pragma fp_contract(off)

#include "Variants.hpp"

#include <immintrin.h>

namespace wxl::host::kernels::variants
{
    size_t CullFrustumIndicesAvx512(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices)
    {
        if (count == 0) return 0;

        const float* const px[6] = {
            nx[0] >= 0.0f ? maxX : minX, nx[1] >= 0.0f ? maxX : minX, nx[2] >= 0.0f ? maxX : minX,
            nx[3] >= 0.0f ? maxX : minX, nx[4] >= 0.0f ? maxX : minX, nx[5] >= 0.0f ? maxX : minX,
        };
        const float* const py[6] = {
            ny[0] >= 0.0f ? maxY : minY, ny[1] >= 0.0f ? maxY : minY, ny[2] >= 0.0f ? maxY : minY,
            ny[3] >= 0.0f ? maxY : minY, ny[4] >= 0.0f ? maxY : minY, ny[5] >= 0.0f ? maxY : minY,
        };
        const float* const pz[6] = {
            nz[0] >= 0.0f ? maxZ : minZ, nz[1] >= 0.0f ? maxZ : minZ, nz[2] >= 0.0f ? maxZ : minZ,
            nz[3] >= 0.0f ? maxZ : minZ, nz[4] >= 0.0f ? maxZ : minZ, nz[5] >= 0.0f ? maxZ : minZ,
        };

        __m512 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm512_set1_ps(nx[p]);
            vNy[p] = _mm512_set1_ps(ny[p]);
            vNz[p] = _mm512_set1_ps(nz[p]);
            vD[p]  = _mm512_set1_ps(d[p]);
        }
        const __m512  vZero        = _mm512_setzero_ps();
        const __m512i vLaneOffsets = _mm512_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);

        size_t outCount = 0;
        size_t i        = 0;
        for (; i + 16 <= count; i += 16)
        {
            __mmask16 alive = 0xFFFFu;
            for (int p = 0; p < 6; ++p)
            {
                const __m512 t0   = _mm512_mul_ps(vNx[p], _mm512_loadu_ps(px[p] + i));
                const __m512 t1   = _mm512_mul_ps(vNy[p], _mm512_loadu_ps(py[p] + i));
                const __m512 t2   = _mm512_mul_ps(vNz[p], _mm512_loadu_ps(pz[p] + i));
                const __m512 s0   = _mm512_add_ps(t0, t1);
                const __m512 s1   = _mm512_add_ps(t2, vD[p]);
                const __m512 dist = _mm512_add_ps(s0, s1);
                alive             = _mm512_mask_cmp_ps_mask(alive, dist, vZero, _CMP_GE_OQ);
            }
            if (alive != 0u)
            {
                const __m512i vIdx       = _mm512_add_epi32(_mm512_set1_epi32(static_cast<int>(i)), vLaneOffsets);
                const __m512i compressed = _mm512_maskz_compress_epi32(alive, vIdx);
                _mm512_storeu_si512(reinterpret_cast<__m512i*>(outIndices + outCount), compressed);
                outCount += static_cast<size_t>(_mm_popcnt_u32(static_cast<uint32_t>(alive)));
            }
        }

        if (i < count)
        {
            const size_t    rem      = count - i;
            const __mmask16 tailMask = static_cast<__mmask16>((1u << rem) - 1u);
            __mmask16       alive    = tailMask;
            for (int p = 0; p < 6; ++p)
            {
                const __m512 t0   = _mm512_mul_ps(vNx[p], _mm512_maskz_loadu_ps(tailMask, px[p] + i));
                const __m512 t1   = _mm512_mul_ps(vNy[p], _mm512_maskz_loadu_ps(tailMask, py[p] + i));
                const __m512 t2   = _mm512_mul_ps(vNz[p], _mm512_maskz_loadu_ps(tailMask, pz[p] + i));
                const __m512 s0   = _mm512_add_ps(t0, t1);
                const __m512 s1   = _mm512_add_ps(t2, vD[p]);
                const __m512 dist = _mm512_add_ps(s0, s1);
                alive             = _mm512_mask_cmp_ps_mask(alive, dist, vZero, _CMP_GE_OQ);
            }
            if (alive != 0u)
            {
                const __m512i vIdx = _mm512_add_epi32(_mm512_set1_epi32(static_cast<int>(i)), vLaneOffsets);
                _mm512_mask_compressstoreu_epi32(outIndices + outCount, alive, vIdx);
                outCount += static_cast<size_t>(_mm_popcnt_u32(static_cast<uint32_t>(alive)));
            }
        }
        return outCount;
    }

    void CullFrustumMaskAvx512(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask)
    {
        if (count == 0) return;

        const float* const px[6] = {
            nx[0] >= 0.0f ? maxX : minX, nx[1] >= 0.0f ? maxX : minX, nx[2] >= 0.0f ? maxX : minX,
            nx[3] >= 0.0f ? maxX : minX, nx[4] >= 0.0f ? maxX : minX, nx[5] >= 0.0f ? maxX : minX,
        };
        const float* const py[6] = {
            ny[0] >= 0.0f ? maxY : minY, ny[1] >= 0.0f ? maxY : minY, ny[2] >= 0.0f ? maxY : minY,
            ny[3] >= 0.0f ? maxY : minY, ny[4] >= 0.0f ? maxY : minY, ny[5] >= 0.0f ? maxY : minY,
        };
        const float* const pz[6] = {
            nz[0] >= 0.0f ? maxZ : minZ, nz[1] >= 0.0f ? maxZ : minZ, nz[2] >= 0.0f ? maxZ : minZ,
            nz[3] >= 0.0f ? maxZ : minZ, nz[4] >= 0.0f ? maxZ : minZ, nz[5] >= 0.0f ? maxZ : minZ,
        };

        __m512 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm512_set1_ps(nx[p]);
            vNy[p] = _mm512_set1_ps(ny[p]);
            vNz[p] = _mm512_set1_ps(nz[p]);
            vD[p]  = _mm512_set1_ps(d[p]);
        }
        const __m512 vZero = _mm512_setzero_ps();

        size_t i = 0;
        for (; i + 16 <= count; i += 16)
        {
            __mmask16 alive = 0xFFFFu;
            for (int p = 0; p < 6; ++p)
            {
                const __m512 t0   = _mm512_mul_ps(vNx[p], _mm512_loadu_ps(px[p] + i));
                const __m512 t1   = _mm512_mul_ps(vNy[p], _mm512_loadu_ps(py[p] + i));
                const __m512 t2   = _mm512_mul_ps(vNz[p], _mm512_loadu_ps(pz[p] + i));
                const __m512 s0   = _mm512_add_ps(t0, t1);
                const __m512 s1   = _mm512_add_ps(t2, vD[p]);
                const __m512 dist = _mm512_add_ps(s0, s1);
                alive             = _mm512_mask_cmp_ps_mask(alive, dist, vZero, _CMP_GE_OQ);
            }
            const __m128i bytes = _mm_maskz_set1_epi8(alive, 1);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(outMask + i), bytes);
        }

        if (i < count)
        {
            const size_t    rem      = count - i;
            const __mmask16 tailMask = static_cast<__mmask16>((1u << rem) - 1u);
            __mmask16       alive    = tailMask;
            for (int p = 0; p < 6; ++p)
            {
                const __m512 t0   = _mm512_mul_ps(vNx[p], _mm512_maskz_loadu_ps(tailMask, px[p] + i));
                const __m512 t1   = _mm512_mul_ps(vNy[p], _mm512_maskz_loadu_ps(tailMask, py[p] + i));
                const __m512 t2   = _mm512_mul_ps(vNz[p], _mm512_maskz_loadu_ps(tailMask, pz[p] + i));
                const __m512 s0   = _mm512_add_ps(t0, t1);
                const __m512 s1   = _mm512_add_ps(t2, vD[p]);
                const __m512 dist = _mm512_add_ps(s0, s1);
                alive             = _mm512_mask_cmp_ps_mask(alive, dist, vZero, _CMP_GE_OQ);
            }
            const __m128i bytes = _mm_maskz_set1_epi8(alive, 1);
            _mm_mask_storeu_epi8(outMask + i, tailMask, bytes);
        }
    }
}
