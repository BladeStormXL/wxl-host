// CullFrustum, SSE2 variant: 4-wide AABB-vs-6-planes p-vertex culling compiled without /arch
// (MSVC's SSE2 base on x86 and x64). Uses exact non-FMA operation tree ((nx*px)+(ny*py))+((nz*pz)+d) >= 0.0f
// for bit-exact parity with Scalar, AVX2, and AVX-512.

#pragma fp_contract(off)

#include "Variants.hpp"

#include <immintrin.h>
#include <string.h>

namespace wxl::host::kernels::variants
{
    static const int32_t kLaneLut4[16][4] = {
        { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 0, 1, 0, 0 },
        { 2, 0, 0, 0 }, { 0, 2, 0, 0 }, { 1, 2, 0, 0 }, { 0, 1, 2, 0 },
        { 3, 0, 0, 0 }, { 0, 3, 0, 0 }, { 1, 3, 0, 0 }, { 0, 1, 3, 0 },
        { 2, 3, 0, 0 }, { 0, 2, 3, 0 }, { 1, 2, 3, 0 }, { 0, 1, 2, 3 },
    };

    static const uint8_t kPopcnt4[16] = {
        0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4
    };

    static bool TestBoxScalarSse2(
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

    size_t CullFrustumIndicesSse2(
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

        __m128 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm_set1_ps(nx[p]);
            vNy[p] = _mm_set1_ps(ny[p]);
            vNz[p] = _mm_set1_ps(nz[p]);
            vD[p]  = _mm_set1_ps(d[p]);
        }
        const __m128 vZero = _mm_setzero_ps();

        size_t outCount = 0;
        size_t i        = 0;
        for (; i + 4 <= count; i += 4)
        {
            __m128 alive = _mm_cmpge_ps(
                _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(vNx[0], _mm_loadu_ps(px[0] + i)),
                               _mm_mul_ps(vNy[0], _mm_loadu_ps(py[0] + i))),
                    _mm_add_ps(_mm_mul_ps(vNz[0], _mm_loadu_ps(pz[0] + i)), vD[0])),
                vZero);

            for (int p = 1; p < 6; ++p)
            {
                const __m128 t0   = _mm_mul_ps(vNx[p], _mm_loadu_ps(px[p] + i));
                const __m128 t1   = _mm_mul_ps(vNy[p], _mm_loadu_ps(py[p] + i));
                const __m128 t2   = _mm_mul_ps(vNz[p], _mm_loadu_ps(pz[p] + i));
                const __m128 s0   = _mm_add_ps(t0, t1);
                const __m128 s1   = _mm_add_ps(t2, vD[p]);
                const __m128 dist = _mm_add_ps(s0, s1);
                alive             = _mm_and_ps(alive, _mm_cmpge_ps(dist, vZero));
            }

            const uint32_t m = static_cast<uint32_t>(_mm_movemask_ps(alive));
            if (m != 0u)
            {
                const __m128i offs = _mm_loadu_si128(reinterpret_cast<const __m128i*>(kLaneLut4[m]));
                const __m128i idx  = _mm_add_epi32(offs, _mm_set1_epi32(static_cast<int>(i)));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(outIndices + outCount), idx);
                outCount += kPopcnt4[m];
            }
        }

        for (; i < count; ++i)
        {
            if (TestBoxScalarSse2(nx, ny, nz, d, px, py, pz, i))
            {
                outIndices[outCount++] = static_cast<uint32_t>(i);
            }
        }
        return outCount;
    }

    void CullFrustumMaskSse2(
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

        __m128 vNx[6], vNy[6], vNz[6], vD[6];
        for (int p = 0; p < 6; ++p)
        {
            vNx[p] = _mm_set1_ps(nx[p]);
            vNy[p] = _mm_set1_ps(ny[p]);
            vNz[p] = _mm_set1_ps(nz[p]);
            vD[p]  = _mm_set1_ps(d[p]);
        }
        const __m128  vZero    = _mm_setzero_ps();
        const __m128i vOneByte = _mm_set1_epi8(1);

        size_t i = 0;
        for (; i + 4 <= count; i += 4)
        {
            __m128 alive = _mm_cmpge_ps(
                _mm_add_ps(
                    _mm_add_ps(_mm_mul_ps(vNx[0], _mm_loadu_ps(px[0] + i)),
                               _mm_mul_ps(vNy[0], _mm_loadu_ps(py[0] + i))),
                    _mm_add_ps(_mm_mul_ps(vNz[0], _mm_loadu_ps(pz[0] + i)), vD[0])),
                vZero);

            for (int p = 1; p < 6; ++p)
            {
                const __m128 t0   = _mm_mul_ps(vNx[p], _mm_loadu_ps(px[p] + i));
                const __m128 t1   = _mm_mul_ps(vNy[p], _mm_loadu_ps(py[p] + i));
                const __m128 t2   = _mm_mul_ps(vNz[p], _mm_loadu_ps(pz[p] + i));
                const __m128 s0   = _mm_add_ps(t0, t1);
                const __m128 s1   = _mm_add_ps(t2, vD[p]);
                const __m128 dist = _mm_add_ps(s0, s1);
                alive             = _mm_and_ps(alive, _mm_cmpge_ps(dist, vZero));
            }

            const __m128i m32    = _mm_castps_si128(alive);
            const __m128i m16    = _mm_packs_epi32(m32, m32);
            const __m128i m8     = _mm_packs_epi16(m16, m16);
            const __m128i b4     = _mm_and_si128(m8, vOneByte);
            const int     packed = _mm_cvtsi128_si32(b4);
            memcpy(outMask + i, &packed, 4);
        }

        for (; i < count; ++i)
        {
            outMask[i] = TestBoxScalarSse2(nx, ny, nz, d, px, py, pz, i) ? 1u : 0u;
        }
    }
}
