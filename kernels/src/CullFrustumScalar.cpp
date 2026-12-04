// CullFrustum, scalar reference variant: tests world-space AABBs against 6 frustum planes using the
// p-vertex formulation ((nx * px) + (ny * py)) + ((nz * pz) + d) >= 0.0f with FMA contraction disabled so Scalar,
// SSE2, AVX2, and AVX-512 produce bit-exact identical results.

#pragma fp_contract(off)

#include "Variants.hpp"

namespace wxl::host::kernels::variants
{
    size_t CullFrustumIndicesScalar(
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

        size_t outCount = 0;
#if defined(__clang__)
#pragma clang loop vectorize(disable)
#else
#pragma loop(no_vector)
#endif
        for (size_t i = 0; i < count; ++i)
        {
            bool visible = true;
            for (int p = 0; p < 6; ++p)
            {
                const float t0   = nx[p] * px[p][i];
                const float t1   = ny[p] * py[p][i];
                const float t2   = nz[p] * pz[p][i];
                const float s0   = t0 + t1;
                const float s1   = t2 + d[p];
                const float dist = s0 + s1;
                if (!(dist >= 0.0f))
                {
                    visible = false;
                    break;
                }
            }
            if (visible) outIndices[outCount++] = static_cast<uint32_t>(i);
        }
        return outCount;
    }

    void CullFrustumMaskScalar(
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

#if defined(__clang__)
#pragma clang loop vectorize(disable)
#else
#pragma loop(no_vector)
#endif
        for (size_t i = 0; i < count; ++i)
        {
            uint8_t visible = 1u;
            for (int p = 0; p < 6; ++p)
            {
                const float t0   = nx[p] * px[p][i];
                const float t1   = ny[p] * py[p][i];
                const float t2   = nz[p] * pz[p][i];
                const float s0   = t0 + t1;
                const float s1   = t2 + d[p];
                const float dist = s0 + s1;
                if (!(dist >= 0.0f))
                {
                    visible = 0u;
                    break;
                }
            }
            outMask[i] = visible;
        }
    }
}
