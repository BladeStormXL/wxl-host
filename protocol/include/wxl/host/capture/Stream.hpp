// Streaming reader of a .gxcap/.mscap capture (Format.hpp), header-only for x86 and x64.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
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

    /// The states the deltas apply to: the structures themselves, decoded in place and handed to the sink as they are.
    struct StreamState {
        DeviceState state = {};
        RenderState states[kRenderStates] = {};

        void Reset() {
            state = {};
            std::memset(states, 0, sizeof(states));
        }
    };

    /// The runs of a kChunkDataPatch applied to @p range, the reader's copy of the pool at @p record's offset (at least
    /// record.size bytes). False if a run lies outside the range or the bytes are short.
    inline bool ApplyDataPatch(const DataRecord& record, uint32_t runs, const uint8_t* bytes, size_t size, uint8_t* range) {
        size_t at = 0;
        for (uint32_t i = 0; i < runs; ++i) {
            uint32_t offset = 0, length = 0;
            if (size - at < 8) {
                return false;
            }
            std::memcpy(&offset, bytes + at, 4);
            std::memcpy(&length, bytes + at + 4, 4);
            at += 8;
            if (offset > record.size || length > record.size - offset || size - at < length) {
                return false;
            }
            std::memcpy(range + offset, bytes + at, length);
            at += length;
        }
        return true;
    }

    namespace detail {
        struct SpanCursor {
            const uint8_t* data;
            size_t         size;
            size_t         at = 0;

            bool Take(void* out, size_t n) {
                if (size - at < n) {
                    return false;
                }
                std::memcpy(out, data + at, n);
                at += n;
                return true;
            }

            template <class T>
            bool Take(T& out) {
                return Take(&out, sizeof(T));
            }

            const uint8_t* Slice(size_t n) {
                if (size - at < n) {
                    return nullptr;
                }
                const uint8_t* ptr = data + at;
                at += n;
                return ptr;
            }
        };

        inline bool ApplyDelta(SpanCursor& c, void* targetBytes, size_t targetSize, std::string* error) {
            uint8_t* const target = static_cast<uint8_t*>(targetBytes);
            uint32_t total = 0;
            uint32_t runs = 0;
            if (!c.Take(total) || !c.Take(runs) || total != targetSize) {
                if (error) *error = "delta with an invalid size";
                return false;
            }
            for (uint32_t i = 0; i < runs; i++) {
                uint32_t offset = 0;
                uint32_t length = 0;
                if (!c.Take(offset) || !c.Take(length) || offset > total || length > total - offset ||
                    !c.Take(target + offset, length)) {
                    if (error) *error = "delta run out of bounds";
                    return false;
                }
            }
            return true;
        }

        /// A delta over a byte copy of the state (the capture bench keeps its own).
        inline bool ApplyDelta(SpanCursor& c, std::vector<uint8_t>& target, std::string* error) {
            return ApplyDelta(c, target.data(), target.size(), error);
        }
    } // namespace detail

    inline bool ReadChunk(const ChunkHeader& chunk, const uint8_t* payload, StreamState& st, StreamSink& sink, bool& ended,
                          std::string* error = nullptr) {
        auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };

        ended = false;
        detail::SpanCursor c{ payload, chunk.size, 0 };
        bool ok = true;

        switch (chunk.id) {
            case kChunkState:
                ok = detail::ApplyDelta(c, &st.state, sizeof(st.state), error);
                if (ok) {
                    ok = sink.OnState(st.state);
                }
                break;

            case kChunkRenderStates:
                ok = detail::ApplyDelta(c, st.states, sizeof(st.states), error);
                if (ok) {
                    ok = sink.OnRenderStates(st.states);
                }
                break;

                case kChunkRegisters: {
                    RegisterFile files[2] = {};
                    if (!c.Take(files[0]) || !c.Take(files[1])) {
                        return fail("truncated REGS chunk");
                    }
                    ok = sink.OnRegisters(files);
                    break;
                }

                case kChunkConstants: {
                    uint32_t target = 0, first = 0, rows = 0;
                    if (!c.Take(target) || !c.Take(first) || !c.Take(rows) || target > 1 || first > kRegisterRows ||
                        rows > kRegisterRows - first) {
                        return fail("invalid CONS chunk");
                    }
                    const uint8_t* ptr = c.Slice(static_cast<size_t>(rows) * 16);
                    if (!ptr) {
                        return fail("truncated CONS chunk");
                    }
                    ok = sink.OnConstants(target, first, rows, reinterpret_cast<const float*>(ptr));
                    break;
                }

                case kChunkGamma: {
                    const uint8_t* ptr = c.Slice(3 * 256 * sizeof(uint16_t));
                    if (!ptr) {
                        return fail("truncated GAMA chunk");
                    }
                    ok = sink.OnGamma(reinterpret_cast<const uint16_t*>(ptr));
                    break;
                }

                case kChunkShader: {
                    ShaderRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated SHDR chunk");
                    }
                    const uint8_t* nameBytes = c.Slice(rec.nameLength);
                    const uint8_t* codeBytes = c.Slice(rec.codeSize);
                    if (!nameBytes || !codeBytes) {
                        return fail("truncated SHDR body");
                    }
                    ok = sink.OnShader(rec, std::string_view(reinterpret_cast<const char*>(nameBytes), rec.nameLength), codeBytes);
                    break;
                }

                case kChunkTexture: {
                    TextureRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated TEX chunk");
                    }
                    std::vector<TextureLevelView> levels;
                    levels.reserve(rec.levels);
                    for (uint32_t i = 0; i < rec.levels; i++) {
                        TextureLevel lvl = {};
                        if (!c.Take(lvl)) {
                            return fail("truncated TEX level");
                        }
                        const uint8_t* lvlBytes = c.Slice(lvl.size);
                        if (!lvlBytes) {
                            return fail("truncated TEX bytes");
                        }
                        levels.push_back({ lvl, lvlBytes });
                    }
                    ok = sink.OnTexture(rec, levels);
                    break;
                }

                case kChunkPool: {
                    PoolRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated POOL chunk");
                    }
                    ok = sink.OnPool(rec);
                    break;
                }

                case kChunkBuffer: {
                    BufferRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated BUF chunk");
                    }
                    ok = sink.OnBuffer(rec);
                    break;
                }

                case kChunkData: {
                    DataRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated DATA chunk");
                    }
                    const uint8_t* ptr = nullptr;
                    if (rec.known) {
                        ptr = c.Slice(rec.size);
                        if (!ptr) {
                            return fail("truncated DATA bytes");
                        }
                    }
                    ok = sink.OnData(rec, ptr);
                    break;
                }

                case kChunkDataPatch: {
                    DataRecord rec = {};
                    uint32_t runs = 0;
                    if (!c.Take(rec) || !c.Take(runs)) {
                        return fail("truncated DPAT chunk");
                    }
                    ok = sink.OnDataPatch(rec, runs, c.data + c.at, c.size - c.at);
                    if (!ok && error && error->empty()) {
                        *error = "chunk DPAT (pool bytes patched) not read by this reader";
                    }
                    break;
                }

                case kChunkClear: {
                    uint32_t mask = 0, argb = 0;
                    if (!c.Take(mask) || !c.Take(argb)) {
                        return fail("truncated CLR chunk");
                    }
                    ok = sink.OnClear(mask, argb);
                    break;
                }

                case kChunkDraw: {
                    DrawRecord rec = {};
                    if (!c.Take(rec)) {
                        return fail("truncated DRAW chunk");
                    }
                    ok = sink.OnDraw(rec);
                    break;
                }

                case kChunkTarget: {
                    uint32_t buffer = 0, plane = 0;
                    uint64_t textureId = 0;
                    if (!c.Take(buffer) || !c.Take(plane) || !c.Take(textureId)) {
                        return fail("truncated RTGT chunk");
                    }
                    ok = sink.OnTarget(buffer, plane, textureId);
                    break;
                }

                case kChunkCopy: {
                    uint64_t destId = 0;
                    int32_t params[8] = {};
                    if (!c.Take(destId) || !c.Take(params)) {
                        return fail("truncated COPY chunk");
                    }
                    ok = sink.OnCopy(destId, params);
                    break;
                }

                case kChunkStretch: {
                    uint64_t destId = 0;
                    int32_t destRect[4] = {}, srcRect[4] = {};
                    uint32_t level = 0, face = 0;
                    if (!c.Take(destId) || !c.Take(destRect) || !c.Take(srcRect) || !c.Take(level) || !c.Take(face)) {
                        return fail("truncated STRC chunk");
                    }
                    ok = sink.OnStretch(destId, destRect, srcRect, level, face);
                    break;
                }

                case kChunkShot: {
                    uint32_t w = 0, h = 0;
                    if (!c.Take(w) || !c.Take(h)) {
                        return fail("truncated SHOT chunk");
                    }
                    const size_t bytes = static_cast<size_t>(w) * h * 4;
                    const uint8_t* ptr = c.Slice(bytes);
                    if (!ptr) {
                        return fail("truncated SHOT pixels");
                    }
                    ok = sink.OnShot(w, h, reinterpret_cast<const uint32_t*>(ptr));
                    break;
                }

            case kChunkEnd: {
                EndRecord rec = {};
                if (!c.Take(rec)) {
                    return fail("truncated END chunk");
                }
                ok = sink.OnEnd(rec);
                if (ok) {
                    ended = true;
                }
                break;
            }

            case kChunkMirrorFrame: {
                uint32_t frame = 0, w = 0, h = 0, slot = 0;
                uint64_t qpc = 0;
                if (!c.Take(frame) || !c.Take(w) || !c.Take(h) || !c.Take(slot) || !c.Take(qpc)) {
                    return fail("truncated MFRM chunk");
                }
                ok = sink.OnMirrorFrame(frame, w, h, slot, qpc);
                break;
            }

            case kChunkDestroyPool: {
                uint64_t poolId = 0;
                if (!c.Take(poolId)) {
                    return fail("truncated DPOL chunk");
                }
                ok = sink.OnDestroyPool(poolId);
                break;
            }

            case kChunkDestroyTex: {
                uint64_t texId = 0;
                if (!c.Take(texId)) {
                    return fail("truncated DTEX chunk");
                }
                ok = sink.OnDestroyTexture(texId);
                break;
            }

            case kChunkNativePass: {
                // Never a reason to stop the stream by itself (a pass refused is said and skipped).
                NativePassView pass;
                const char*    why = nullptr;
                ok = DecodeNativePass(payload, chunk.size, pass, why) ? sink.OnNativePass(pass) : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeFrame: {
                // As a pass, never a reason to stop the stream by itself.
                NativeFrameRecord frame;
                const char*       why = nullptr;
                ok = DecodeNativeFrame(payload, chunk.size, frame, why) ? sink.OnNativeFrame(frame) : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkSceneTag: {
                SceneTagRecord rec;
                const char*    why = nullptr;
                ok = DecodeSceneTag(payload, chunk.size, rec, why) ? sink.OnSceneTag(rec.tag) : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeEnv: {
                NativeEnvRecord env;
                const char*     why = nullptr;
                ok = DecodeNativeEnv(payload, chunk.size, env, why) ? sink.OnNativeEnv(env) : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeLights: {
                const NativePointLight* lights = nullptr;
                uint32_t                count  = 0;
                const char*             why    = nullptr;
                ok = DecodeNativeLights(payload, chunk.size, lights, count, why) ? sink.OnNativeLights(lights, count)
                                                                                 : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2Model: {
                NativeM2ModelView model;
                const char*       why = nullptr;
                ok = DecodeNativeM2Model(payload, chunk.size, model, why) ? sink.OnNativeM2Model(model)
                                                                          : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2Instances: {
                const NativeM2InstanceRecord* records = nullptr;
                uint32_t                      count   = 0;
                const char*                   why     = nullptr;
                ok = DecodeNativeM2Instances(payload, chunk.size, records, count, why) ? sink.OnNativeM2Instances(records, count)
                                                                                       : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2Draw: {
                NativeM2DrawHeader hdr;
                const uint64_t*    bits = nullptr;
                const char*        why  = nullptr;
                ok = DecodeNativeM2Draw(payload, chunk.size, hdr, bits, why) ? sink.OnNativeM2Draw(hdr, bits)
                                                                             : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2Clear: {
                if (chunk.size != 0u) {
                    ok = sink.OnNativePassRefused(chunk.size, "M2CL chunk must be 0 bytes");
                } else {
                    ok = sink.OnNativeM2Clear();
                }
                break;
            }

            case kChunkNativeM2SubmeshVis: {
                const NativeM2SubmeshVisRecord* records = nullptr;
                uint32_t                        count   = 0;
                const char*                     why     = nullptr;
                ok = DecodeNativeM2SubmeshVis(payload, chunk.size, records, count, why)
                         ? sink.OnNativeM2SubmeshVis(records, count)
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2Anim: {
                const NativeM2AnimRecord* records = nullptr;
                uint32_t                  count   = 0;
                const char*               why     = nullptr;
                ok = DecodeNativeM2Anim(payload, chunk.size, records, count, why)
                         ? sink.OnNativeM2Anim(records, count)
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2TexOverrides: {
                std::vector<NativeM2TexOverrideView> entries;
                const char*                          why = nullptr;
                ok = DecodeNativeM2TexOverrides(payload, chunk.size, entries, why)
                         ? sink.OnNativeM2TexOverrides(entries.data(), static_cast<uint32_t>(entries.size()))
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2SplitAnim: {
                const NativeM2SplitAnimRecord* records = nullptr;
                uint32_t                       count   = 0;
                const char*                    why     = nullptr;
                ok = DecodeNativeM2SplitAnim(payload, chunk.size, records, count, why)
                         ? sink.OnNativeM2SplitAnim(records, count)
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2BoneOverrides: {
                uint32_t                         slotId  = 0u;
                const NativeM2BoneOverrideEntry* entries = nullptr;
                uint32_t                         count   = 0u;
                const char*                      why     = nullptr;
                ok = DecodeNativeM2BoneOverrides(payload, chunk.size, slotId, entries, count, why)
                         ? sink.OnNativeM2BoneOverrides(slotId, entries, count)
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            case kChunkNativeM2ModelTint: {
                const NativeM2ModelTintRecord* records = nullptr;
                uint32_t                       count   = 0u;
                const char*                    why     = nullptr;
                ok = DecodeNativeM2ModelTint(payload, chunk.size, records, count, why)
                         ? sink.OnNativeM2ModelTint(records, count)
                         : sink.OnNativePassRefused(chunk.size, why);
                break;
            }

            default:
                break;
        }

        return ok;
    }

    inline bool ReadStream(const uint8_t* data, size_t size, StreamSink& sink, std::string* error = nullptr) {
        auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };

        if (!data || size < sizeof(FileHeader)) {
            return fail("capture too short for a FileHeader");
        }

        FileHeader header = {};
        std::memcpy(&header, data, sizeof(header));
        if (header.magic != kMagic) {
            return fail("MSCP magic absent");
        }
        if (header.version != kVersion) {
            return fail("unsupported capture version");
        }
        if (header.headerSize < sizeof(FileHeader) || header.headerSize > size) {
            return fail("invalid headerSize");
        }
        if (!sink.OnHeader(header)) {
            return false;
        }

        StreamState st;
        size_t at = header.headerSize;
        while (at < size) {
            if (size - at < sizeof(ChunkHeader)) {
                return fail("truncated ChunkHeader");
            }
            ChunkHeader chunk = {};
            std::memcpy(&chunk, data + at, sizeof(chunk));
            at += sizeof(chunk);
            if (chunk.size > size - at) {
                return fail("chunk body out of bounds");
            }

            bool ended = false;
            if (!ReadChunk(chunk, data + at, st, sink, ended, error)) {
                return false;
            }
            if (ended) {
                return true;
            }
            at += (static_cast<size_t>(chunk.size) + 3u) & ~size_t(3);
        }

        return true;
    }

} // namespace wxl::host::capture
