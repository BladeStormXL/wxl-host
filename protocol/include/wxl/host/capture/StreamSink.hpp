// The callbacks of the capture reader (Stream.hpp), header-only for x86 and x64: one per chunk, each with a default
// that reads on.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>
#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/NativeM2.hpp"
#include "wxl/host/capture/NativePass.hpp"

namespace wxl::host::capture {

    struct TextureLevelView {
        TextureLevel header;
        const uint8_t* bytes;
    };

    /// Callbacks called in the stream's order. Any false return interrupts the read.
    struct StreamSink {
        virtual ~StreamSink() = default;
        virtual bool OnHeader(const FileHeader&) { return true; }
        virtual bool OnState(const DeviceState&) { return true; }
        virtual bool OnRenderStates(const RenderState (&)[kRenderStates]) { return true; }
        virtual bool OnRegisters(const RegisterFile (&)[2]) { return true; }
        virtual bool OnConstants(uint32_t /*target*/, uint32_t /*first*/, uint32_t /*rows*/, const float* /*data*/) { return true; }
        virtual bool OnGamma(const uint16_t* /*rgb3x256*/) { return true; }
        virtual bool OnShader(const ShaderRecord&, std::string_view /*name*/, const uint8_t* /*code*/) { return true; }
        virtual bool OnTexture(const TextureRecord&, const std::vector<TextureLevelView>& /*levels*/) { return true; }
        virtual bool OnPool(const PoolRecord&) { return true; }
        virtual bool OnBuffer(const BufferRecord&) { return true; }
        virtual bool OnData(const DataRecord&, const uint8_t* /*bytesOrNull*/) { return true; }
        /// kChunkDataPatch: @p runs runs in @p bytes (@p size bytes) over the range @p record names; ApplyDataPatch
        /// applies them to the reader's copy of the pool. A reader that does not hold the pools' bytes cannot read it.
        virtual bool OnDataPatch(const DataRecord&, uint32_t /*runs*/, const uint8_t* /*bytes*/, size_t /*size*/) { return false; }
        virtual bool OnClear(uint32_t /*mask*/, uint32_t /*argb*/) { return true; }
        virtual bool OnDraw(const DrawRecord&) { return true; }
        virtual bool OnTarget(uint32_t /*buffer*/, uint32_t /*plane*/, uint64_t /*textureId*/) { return true; }
        virtual bool OnCopy(uint64_t /*destId*/, const int32_t (&/*params*/)[8]) { return true; }
        virtual bool OnStretch(uint64_t /*destId*/, const int32_t (&/*destRect*/)[4], const int32_t (&/*srcRect*/)[4],
                               uint32_t /*level*/, uint32_t /*face*/) { return true; }
        virtual bool OnShot(uint32_t /*width*/, uint32_t /*height*/, const uint32_t* /*bgra*/) { return true; }
        virtual bool OnEnd(const EndRecord&) { return true; }
        virtual bool OnMirrorFrame(uint32_t /*frame*/, uint32_t /*width*/, uint32_t /*height*/, uint32_t /*slot*/, uint64_t /*requestQpc*/) { return true; }
        virtual bool OnDestroyPool(uint64_t /*poolId*/) { return true; }
        virtual bool OnDestroyTexture(uint64_t /*textureId*/) { return true; }
        /// kChunkNativePass: a pass decoded and checked (NativePass.hpp), valid for this call only.
        virtual bool OnNativePass(const NativePassView&) { return true; }
        /// kChunkNativePass that breaks the rules: its body's @p size and the reason. The stream goes on: return false
        /// only to stop it on purpose.
        virtual bool OnNativePassRefused(uint32_t /*size*/, std::string_view /*why*/) { return true; }
        /// kChunkNativeFrame: the world's frame block, decoded and checked (NativePass.hpp). One that breaks
        /// the rules comes to OnNativePassRefused, as a pass does.
        virtual bool OnNativeFrame(const NativeFrameRecord&) { return true; }
        /// kChunkSceneTag: semantic 8-bit stencil tag for subsequent backbuffer draws.
        virtual bool OnSceneTag(uint32_t /*tag*/) { return true; }
        /// kChunkNativeEnv: per-frame sun/moon/sky/fog/skybox environment block.
        virtual bool OnNativeEnv(const NativeEnvRecord&) { return true; }
        /// kChunkNativeLights: per-frame shared point/spot lights (pointer valid for this call only).
        virtual bool OnNativeLights(const NativePointLight* /*lights*/, uint32_t /*count*/) { return true; }
        /// kChunkNativeM2Model: static M2 model registration (valid for this call only).
        virtual bool OnNativeM2Model(const NativeM2ModelView&) { return true; }
        /// kChunkNativeM2Instances: delta batch of 64-byte static M2 instance upserts.
        virtual bool OnNativeM2Instances(const NativeM2InstanceRecord* /*records*/, uint32_t /*count*/) { return true; }
        /// kChunkNativeM2Draw: per-frame visibility bitset emitted at CM2Scene::Draw(0) exit.
        virtual bool OnNativeM2Draw(const NativeM2DrawHeader&, const uint64_t* /*visibleBits*/) { return true; }
        /// kChunkNativeM2Clear: WorldLeave / reset chunk clearing active native M2 instances.
        virtual bool OnNativeM2Clear() { return true; }
        /// Receives a delta batch of per-slot 256-bit submesh visibility masks (kChunkNativeM2SubmeshVis).
        virtual bool OnNativeM2SubmeshVis(const NativeM2SubmeshVisRecord* /*records*/, uint32_t /*count*/) { return true; }
        /// Receives a delta batch of per-slot live animation sequence and cross-fade states (kChunkNativeM2Anim).
        virtual bool OnNativeM2Anim(const NativeM2AnimRecord* /*records*/, uint32_t /*count*/) { return true; }
        /// Receives a delta batch of per-slot replaceable texture overrides (kChunkNativeM2TexOverrides).
        virtual bool OnNativeM2TexOverrides(const NativeM2TexOverrideView* /*entries*/, uint32_t /*count*/) { return true; }
        /// Receives a delta batch of split-body upper animation tracks and Follow-parent bindings (kChunkNativeM2SplitAnim).
        virtual bool OnNativeM2SplitAnim(const NativeM2SplitAnimRecord* /*records*/, uint32_t /*count*/) { return true; }
        /// Receives per-slot procedural bone transform overrides (kChunkNativeM2BoneOverrides).
        virtual bool OnNativeM2BoneOverrides(uint32_t /*slotId*/, const NativeM2BoneOverrideEntry* /*entries*/, uint32_t /*count*/) { return true; }
        /// Receives a delta batch of per-slot diffuse and emissive color tints (kChunkNativeM2ModelTint).
        virtual bool OnNativeM2ModelTint(const NativeM2ModelTintRecord* /*records*/, uint32_t /*count*/) { return true; }
    };

} // namespace wxl::host::capture
