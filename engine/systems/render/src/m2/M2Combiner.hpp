/// Internal WoW MD20/MD21 batch combiner, UV slot, and opaque/transparent draw filtering helpers.

#pragma once

#include <cstdint>

#include "wxl/host/assets/M2Asset.hpp"

namespace wxl::host::render::m2::detail {

    /// Resolves a WoW M2 batch combiner & UV slots into M2GpuBatch::shaderId / texCoordSlots.
    /// Handles both WotLK MD20 (SubstituteSimpleShaders) and retail MD21 (packed shaderId + empty texUnitLookup).
    void ResolveBatchCombiner(const assets::M2ModelData& m,
                              const assets::M2Batch& b,
                              uint16_t blendMode,
                              uint16_t& outShaderId,
                              int16_t (&outTexCoords)[4],
                              bool& outSkipBatch) noexcept;

    /// Returns true if a batch belongs to the native Opaque/AlphaKey depth-writing pass.
    bool ShouldDrawOpaqueBatch(const assets::M2ModelData& m,
                               const assets::M2Batch& b,
                               uint16_t& outMatFlags,
                               uint16_t& outBlendMode) noexcept;

    /// Returns true if a batch belongs to the sorted transparent pass (blendMode 2..6).
    bool ShouldDrawTransparentBatch(const assets::M2ModelData& m,
                                    const assets::M2Batch& b,
                                    uint16_t& outMatFlags,
                                    uint16_t& outBlendMode) noexcept;

} // namespace wxl::host::render::m2::detail
