// CullFrustum, AVX2 variant: 8-wide AABB-vs-6-planes p-vertex culling compiled with /arch:AVX2.
// Uses exact non-FMA operation tree ((nx*px)+(ny*py))+((nz*pz)+d) >= 0.0f for bit-exact parity with Scalar,
// SSE2, and AVX-512, and keeps every helper static so wxl-host-kernels-odr sees only wxl::host::kernels::variants::*.

#pragma fp_contract(off)

#include "Variants.hpp"

#include <immintrin.h>

namespace wxl::host::kernels::variants
{
    struct LaneLut8
    {
        uint8_t lane[256][8];
    };

    static constexpr LaneLut8 MakeLaneLut8()
    {
        LaneLut8 lut{};
        for (uint32_t m = 0; m < 256u; ++m)
        {
            uint32_t dst = 0;
            for (uint32_t b = 0; b < 8u; ++b)
            {
                if ((m & (1u << b)) != 0u)
                {
                    lut.lane[m][dst++] = static_cast<uint8_t>(b);
                }
            }
        }
        return lut;
    }

    static constexpr LaneLut8 kLaneLut8 = MakeLaneLut8();

    static bool TestBoxScalarAvx2(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* const px[6], const float* const py[6], const float* const pz[6],
        size_t i)
    {
        for (int p = 0; p < 6; ++p)
        {
            const float t0   = nx[p] * px[p][i];
            const float t1   = ny[p] * py[p][i];
            const float t2   = nz[p] * pz[p][i];
            const float s0   = t0 + t1;
            const float s1   = t2 + d[p];
            const float dist = s0 + s1;
            if (!(dist >= 0.0f)) return false;
        }
        return true;
    }

    size_t CullFrustumIndicesAvx2(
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

        __m256 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm256_set1_ps(nx[p]);
            vNy[p] = _mm256_set1_ps(ny[p]);
            vNz[p] = _mm256_set1_ps(nz[p]);
            vD[p]  = _mm256_set1_ps(d[p]);
        }
        const __m256 vZero = _mm256_setzero_ps();

        size_t outCount = 0;
        size_t i        = 0;
        for (; i + 8 <= count; i += 8)
        {
            __m256 alive = _mm256_cmp_ps(
                _mm256_add_ps(
                    _mm256_add_ps(_mm256_mul_ps(vNx[0], _mm256_loadu_ps(px[0] + i)),
                                  _mm256_mul_ps(vNy[0], _mm256_loadu_ps(py[0] + i))),
                    _mm256_add_ps(_mm256_mul_ps(vNz[0], _mm256_loadu_ps(pz[0] + i)), vD[0])),
                vZero, _CMP_GE_OQ);

            for (int p = 1; p < 6; ++p)
            {
                const __m256 t0   = _mm256_mul_ps(vNx[p], _mm256_loadu_ps(px[p] + i));
                const __m256 t1   = _mm256_mul_ps(vNy[p], _mm256_loadu_ps(py[p] + i));
                const __m256 t2   = _mm256_mul_ps(vNz[p], _mm256_loadu_ps(pz[p] + i));
                const __m256 s0   = _mm256_add_ps(t0, t1);
                const __m256 s1   = _mm256_add_ps(t2, vD[p]);
                const __m256 dist = _mm256_add_ps(s0, s1);
                alive             = _mm256_and_ps(alive, _mm256_cmp_ps(dist, vZero, _CMP_GE_OQ));
            }

            const uint32_t m = static_cast<uint32_t>(_mm256_movemask_ps(alive));
            if (m != 0u)
            {
                const __m128i lut8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(kLaneLut8.lane[m]));
                const __m256i offs = _mm256_cvtepu8_epi32(lut8);
                const __m256i idx  = _mm256_add_epi32(offs, _mm256_set1_epi32(static_cast<int>(i)));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(outIndices + outCount), idx);
                outCount += static_cast<size_t>(_mm_popcnt_u32(m));
            }
        }

        for (; i < count; ++i)
        {
            if (TestBoxScalarAvx2(nx, ny, nz, d, px, py, pz, i))
            {
                outIndices[outCount++] = static_cast<uint32_t>(i);
            }
        }
        return outCount;
    }

    void CullFrustumMaskAvx2(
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

        __m256 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm256_set1_ps(nx[p]);
            vNy[p] = _mm256_set1_ps(ny[p]);
            vNz[p] = _mm256_set1_ps(nz[p]);
            vD[p]  = _mm256_set1_ps(d[p]);
        }
        const __m256  vZero    = _mm256_setzero_ps();
        const __m128i vOneByte = _mm_set1_epi8(1);

        size_t i = 0;
        for (; i + 8 <= count; i += 8)
        {
            __m256 alive = _mm256_cmp_ps(
                _mm256_add_ps(
                    _mm256_add_ps(_mm256_mul_ps(vNx[0], _mm256_loadu_ps(px[0] + i)),
                                  _mm256_mul_ps(vNy[0], _mm256_loadu_ps(py[0] + i))),
                    _mm256_add_ps(_mm256_mul_ps(vNz[0], _mm256_loadu_ps(pz[0] + i)), vD[0])),
                vZero, _CMP_GE_OQ);

            for (int p = 1; p < 6; ++p)
            {
                const __m256 t0   = _mm256_mul_ps(vNx[p], _mm256_loadu_ps(px[p] + i));
                const __m256 t1   = _mm256_mul_ps(vNy[p], _mm256_loadu_ps(py[p] + i));
                const __m256 t2   = _mm256_mul_ps(vNz[p], _mm256_loadu_ps(pz[p] + i));
                const __m256 s0   = _mm256_add_ps(t0, t1);
                const __m256 s1   = _mm256_add_ps(t2, vD[p]);
                const __m256 dist = _mm256_add_ps(s0, s1);
                alive             = _mm256_and_ps(alive, _mm256_cmp_ps(dist, vZero, _CMP_GE_OQ));
            }

            const __m256i m32 = _mm256_castps_si256(alive);
            const __m128i lo  = _mm256_castsi256_si128(m32);
            const __m128i hi  = _mm256_extracti128_si256(m32, 1);
            const __m128i m16 = _mm_packs_epi32(lo, hi);
            const __m128i m8  = _mm_packs_epi16(m16, m16);
            const __m128i b8  = _mm_and_si128(m8, vOneByte);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(outMask + i), b8);
        }

        for (; i < count; ++i)
        {
            outMask[i] = TestBoxScalarAvx2(nx, ny, nz, d, px, py, pz, i) ? 1u : 0u;
        }
    }
}
