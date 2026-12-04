// The variants of each kernel, one translation unit each (kernels/CMakeLists.txt gives each its /arch). Declarations
// only: this header is the one thing a variant's unit shares with the rest of the program, so it holds no inline code.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace wxl::host::kernels::variants
{
    uint64_t Hash64Sse2(const void* data, size_t size, uint64_t seed);
    uint64_t Hash64Avx2(const void* data, size_t size, uint64_t seed);
    uint64_t Hash64Avx512(const void* data, size_t size, uint64_t seed);

    uint32_t Crc32cSse2(const void* data, size_t size, uint32_t crc);
    uint32_t Crc32cSse42(const void* data, size_t size, uint32_t crc);

    void CopyStreamSse2(void* destination, const void* source, size_t size);
    void CopyStreamAvx2(void* destination, const void* source, size_t size);
    void CopyStreamAvx512(void* destination, const void* source, size_t size);

    size_t CullFrustumIndicesScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);
    size_t CullFrustumIndicesSse2(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);
    size_t CullFrustumIndicesAvx2(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);
    size_t CullFrustumIndicesAvx512(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint32_t* outIndices);

    void CullFrustumMaskScalar(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);
    void CullFrustumMaskSse2(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);
    void CullFrustumMaskAvx2(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);
    void CullFrustumMaskAvx512(
        const float* nx, const float* ny, const float* nz, const float* d,
        const float* minX, const float* minY, const float* minZ,
        const float* maxX, const float* maxY, const float* maxZ,
        size_t count,
        uint8_t* outMask);

    /// Below this, CopyStream is a plain memcpy (the bench: see wxl_docs: host/kernels.md#bench).
    constexpr size_t kStreamMinimumBytes = 16384;
}
