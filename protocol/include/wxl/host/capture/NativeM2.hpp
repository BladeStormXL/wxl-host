/// Binary codec functions for the native Vulkan M2 capture stream chunks.
/// Includes NativeM2Types.hpp so callers need only include this header.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/NativeM2Types.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

    namespace detail {

        /// Reads a uint16 length-prefixed UTF-8 string view from a chunk payload.
        inline bool ReadLenString(const uint8_t* body, size_t size, size_t& at, std::string_view& out, const char*& why) {
            if (size - at < 2u) {
                why = "M2MD string length truncated";
                return false;
            }
            uint16_t len = 0u;
            std::memcpy(&len, body + at, 2u);
            at += 2u;
            if (len > kNativeM2MaxPathBytes) {
                why = "M2MD string exceeds maximum path length";
                return false;
            }
            if (size - at < len) {
                why = "M2MD string payload truncated";
                return false;
            }
            out = std::string_view(reinterpret_cast<const char*>(body + at), len);
            at += len;
            return true;
        }

        /// Writes a uint16 length-prefixed UTF-8 string to the capture writer.
        inline void WriteLenString(Writer& out, std::string_view str) {
            const uint16_t len = static_cast<uint16_t>(str.size());
            out.Put(&len, 2u);
            if (len > 0u) {
                out.Put(str.data(), len);
            }
        }

        /// Decodes a fixed-size POD record batch preceded by an { abi, count } header.
        template <typename HeaderT, typename RecordT>
        inline bool DecodeRecordBatch(const uint8_t* body,
                                      size_t size,
                                      uint32_t maxCount,
                                      const RecordT*& records,
                                      uint32_t& count,
                                      const char*& why) {
            why     = nullptr;
            records = nullptr;
            count   = 0u;
            if (!body || size < sizeof(HeaderT)) {
                why = "M2 batch chunk shorter than header";
                return false;
            }
            HeaderT hdr = {};
            std::memcpy(&hdr, body, sizeof(hdr));
            if (hdr.abi != kNativeM2Abi) {
                why = "M2 batch chunk unknown abi";
                return false;
            }
            if (hdr.count > maxCount) {
                why = "M2 batch chunk count exceeds maximum";
                return false;
            }
            const size_t expected = sizeof(HeaderT) + static_cast<size_t>(hdr.count) * sizeof(RecordT);
            if (size != expected) {
                why = size < expected ? "M2 batch chunk shorter than count" : "M2 batch chunk longer than count";
                return false;
            }
            count   = hdr.count;
            records = count ? reinterpret_cast<const RecordT*>(body + sizeof(HeaderT)) : nullptr;
            return true;
        }

        /// Serializes a fixed-size POD record batch preceded by an { abi, count } header.
        template <typename HeaderT, typename RecordT>
        inline void WriteRecordBatch(Writer& out, uint32_t chunkId, const RecordT* records, uint32_t count) {
            HeaderT hdr = {};
            hdr.abi     = kNativeM2Abi;
            hdr.count   = count;
            const size_t start = out.Begin(chunkId);
            out.PutRecord(hdr);
            if (count > 0u && records) {
                out.Put(records, static_cast<size_t>(count) * sizeof(RecordT));
            }
            out.End(start);
        }

    } // namespace detail

    /// Decodes a kChunkNativeM2Model ('M2MD') payload into a validated non-owning model view.
    inline bool DecodeNativeM2Model(const uint8_t* body, size_t size, NativeM2ModelView& out, const char*& why) {
        why = nullptr;
        out = {};
        if (!body || size < sizeof(NativeM2ModelHeader)) {
            why = "M2MD chunk shorter than header";
            return false;
        }
        std::memcpy(&out.header, body, sizeof(NativeM2ModelHeader));
        const NativeM2ModelHeader& h = out.header;
        if (h.abi != kNativeM2Abi) {
            why = "M2MD unknown abi";
            return false;
        }
        if (h.flags != 0u || h.reserved != 0u) {
            why = "M2MD non-zero flags or reserved field";
            return false;
        }
        if (h.modelKey == 0u || h.m2PathLen == 0u || h.m2PathLen > kNativeM2MaxPathBytes) {
            why = "M2MD invalid modelKey or m2PathLen";
            return false;
        }
        if (h.skinCount > kNativeM2MaxSkins || h.textureCount > kNativeM2MaxTextures) {
            why = "M2MD skinCount or textureCount exceeds protocol limit";
            return false;
        }

        size_t at = sizeof(NativeM2ModelHeader);
        if (!detail::ReadLenString(body, size, at, out.m2Path, why)) {
            return false;
        }
        if (out.m2Path.size() != h.m2PathLen) {
            why = "M2MD m2Path length mismatch";
            return false;
        }
        for (uint16_t i = 0u; i < h.skinCount; ++i) {
            if (!detail::ReadLenString(body, size, at, out.skinPaths[i], why)) {
                return false;
            }
        }
        for (uint16_t i = 0u; i < h.textureCount; ++i) {
            if (!detail::ReadLenString(body, size, at, out.texturePaths[i], why)) {
                return false;
            }
        }
        if (at != size) {
            why = "M2MD trailing bytes after strings";
            return false;
        }
        return true;
    }

    /// Serializes a model registration record as a kChunkNativeM2Model ('M2MD') chunk.
    inline void WriteNativeM2Model(Writer& out,
                                   uint64_t modelKey,
                                   std::string_view m2Path,
                                   const std::string_view* skinPaths,
                                   uint16_t skinCount,
                                   const std::string_view* texturePaths,
                                   uint16_t textureCount) {
        NativeM2ModelHeader hdr = {};
        hdr.abi          = kNativeM2Abi;
        hdr.flags        = 0u;
        hdr.modelKey     = modelKey;
        hdr.m2PathLen    = static_cast<uint16_t>(m2Path.size());
        hdr.skinCount    = skinCount;
        hdr.textureCount = textureCount;
        hdr.reserved     = 0u;

        const size_t start = out.Begin(kChunkNativeM2Model);
        out.PutRecord(hdr);
        detail::WriteLenString(out, m2Path);
        for (uint16_t i = 0u; i < skinCount; ++i) {
            detail::WriteLenString(out, skinPaths ? skinPaths[i] : std::string_view{});
        }
        for (uint16_t i = 0u; i < textureCount; ++i) {
            detail::WriteLenString(out, texturePaths ? texturePaths[i] : std::string_view{});
        }
        out.End(start);
    }

    /// Decodes a kChunkNativeM2Instances ('M2IN') payload into a validated record span.
    inline bool DecodeNativeM2Instances(const uint8_t* body,
                                        size_t size,
                                        const NativeM2InstanceRecord*& records,
                                        uint32_t& count,
                                        const char*& why) {
        return detail::DecodeRecordBatch<NativeM2InstancesHeader>(
            body, size, kNativeM2MaxInstancesPerChunk, records, count, why);
    }

    /// Serializes a delta batch of instance upserts as a kChunkNativeM2Instances ('M2IN') chunk.
    inline void WriteNativeM2Instances(Writer& out, const NativeM2InstanceRecord* records, uint32_t count) {
        detail::WriteRecordBatch<NativeM2InstancesHeader>(out, kChunkNativeM2Instances, records, count);
    }

    /// Decodes a kChunkNativeM2Draw ('M2DR') payload into its header and visibility bitset span.
    inline bool DecodeNativeM2Draw(const uint8_t* body,
                                   size_t size,
                                   NativeM2DrawHeader& hdr,
                                   const uint64_t*& visibleBits,
                                   const char*& why) {
        why         = nullptr;
        hdr         = {};
        visibleBits = nullptr;
        if (!body || size < sizeof(NativeM2DrawHeader)) {
            why = "M2DR chunk shorter than header";
            return false;
        }
        std::memcpy(&hdr, body, sizeof(hdr));
        if (hdr.abi != kNativeM2Abi) {
            why = "M2DR unknown abi";
            return false;
        }
        if (hdr.flags & ~static_cast<uint32_t>(kNativeM2DrawKnownFlags)) {
            why = "M2DR unknown flags";
            return false;
        }
        if ((hdr.flags & kNativeM2DrawHasAnimTime) == 0u && hdr.animTimeMs != 0u) {
            why = "M2DR animTimeMs non-zero without HasAnimTime flag";
            return false;
        }
        if (hdr.wordCount > kNativeM2MaxDrawWords) {
            why = "M2DR wordCount exceeds maximum";
            return false;
        }
        const size_t expected = sizeof(NativeM2DrawHeader) + static_cast<size_t>(hdr.wordCount) * sizeof(uint64_t);
        if (size != expected) {
            why = size < expected ? "M2DR chunk shorter than wordCount" : "M2DR chunk longer than wordCount";
            return false;
        }
        visibleBits = hdr.wordCount ? reinterpret_cast<const uint64_t*>(body + sizeof(NativeM2DrawHeader)) : nullptr;
        return true;
    }

    /// Serializes a draw pass header and visibility bitset as a kChunkNativeM2Draw ('M2DR') chunk.
    inline void WriteNativeM2Draw(Writer& out, const NativeM2DrawHeader& hdrIn, const uint64_t* visibleBits) {
        NativeM2DrawHeader hdr = hdrIn;
        hdr.abi        = kNativeM2Abi;
        hdr.flags      = hdrIn.flags & kNativeM2DrawKnownFlags;
        hdr.animTimeMs = (hdr.flags & kNativeM2DrawHasAnimTime) ? hdrIn.animTimeMs : 0u;
        hdr.fogPad     = 0.0f;
        const size_t start = out.Begin(kChunkNativeM2Draw);
        out.PutRecord(hdr);
        if (hdr.wordCount > 0u && visibleBits) {
            out.Put(visibleBits, static_cast<size_t>(hdr.wordCount) * sizeof(uint64_t));
        }
        out.End(start);
    }

    /// Serializes a draw pass with flags and visibility bitset using default lighting fields.
    inline void WriteNativeM2Draw(Writer& out, uint32_t flags, const uint64_t* visibleBits, uint32_t wordCount) {
        NativeM2DrawHeader hdr = {};
        hdr.flags     = flags;
        hdr.wordCount = wordCount;
        WriteNativeM2Draw(out, hdr, visibleBits);
    }

    /// Serializes an empty kChunkNativeM2Clear ('M2CL') chunk to reset active host slots.
    inline void WriteNativeM2Clear(Writer& out) {
        const size_t start = out.Begin(kChunkNativeM2Clear);
        out.End(start);
    }

    /// Decodes a kChunkNativeM2SubmeshVis ('M2SV') payload into a validated record span.
    inline bool DecodeNativeM2SubmeshVis(const uint8_t* body,
                                         size_t size,
                                         const NativeM2SubmeshVisRecord*& records,
                                         uint32_t& count,
                                         const char*& why) {
        const NativeM2SubmeshVisRecord* recs = nullptr;
        uint32_t                        cnt  = 0u;
        if (!detail::DecodeRecordBatch<NativeM2SubmeshVisHeader>(
                body, size, kNativeM2MaxSubmeshVisPerChunk, recs, cnt, why)) {
            records = nullptr;
            count   = 0u;
            return false;
        }
        for (uint32_t i = 0u; i < cnt; ++i) {
            if ((recs[i].flags & ~static_cast<uint8_t>(kNativeM2SubmeshVisKnownFlags)) != 0u) {
                why     = "M2SV record has unknown flags";
                records = nullptr;
                count   = 0u;
                return false;
            }
        }
        records = recs;
        count   = cnt;
        return true;
    }

    /// Serializes a delta batch of submesh visibility records as a kChunkNativeM2SubmeshVis chunk.
    inline void WriteNativeM2SubmeshVis(Writer& out, const NativeM2SubmeshVisRecord* records, uint32_t count) {
        detail::WriteRecordBatch<NativeM2SubmeshVisHeader>(out, kChunkNativeM2SubmeshVis, records, count);
    }

    /// Decodes a kChunkNativeM2Anim ('M2AN') payload into a validated record span.
    inline bool DecodeNativeM2Anim(const uint8_t* body,
                                   size_t size,
                                   const NativeM2AnimRecord*& records,
                                   uint32_t& count,
                                   const char*& why) {
        const NativeM2AnimRecord* recs = nullptr;
        uint32_t                  cnt  = 0u;
        if (!detail::DecodeRecordBatch<NativeM2AnimHeader>(body, size, kNativeM2MaxAnimPerChunk, recs, cnt, why)) {
            records = nullptr;
            count   = 0u;
            return false;
        }
        for (uint32_t i = 0u; i < cnt; ++i) {
            if ((recs[i].flags & ~static_cast<uint8_t>(kNativeM2AnimKnownFlags)) != 0u) {
                why     = "M2AN record has unknown flags";
                records = nullptr;
                count   = 0u;
                return false;
            }
        }
        records = recs;
        count   = cnt;
        return true;
    }

    /// Serializes a delta batch of live animation state records as a kChunkNativeM2Anim chunk.
    inline void WriteNativeM2Anim(Writer& out, const NativeM2AnimRecord* records, uint32_t count) {
        detail::WriteRecordBatch<NativeM2AnimHeader>(out, kChunkNativeM2Anim, records, count);
    }

    /// Decodes a kChunkNativeM2TexOverrides ('M2TX') payload into a vector of validated non-owning views.
    inline bool DecodeNativeM2TexOverrides(const uint8_t* body,
                                           size_t size,
                                           std::vector<NativeM2TexOverrideView>& out,
                                           const char*& why) {
        why = nullptr;
        out.clear();
        if (!body || size < sizeof(NativeM2TexOverridesHeader)) {
            why = "M2TX chunk shorter than header";
            return false;
        }
        NativeM2TexOverridesHeader hdr = {};
        std::memcpy(&hdr, body, sizeof(hdr));
        if (hdr.abi != kNativeM2Abi) {
            why = "M2TX unknown abi";
            return false;
        }
        if (hdr.count > kNativeM2MaxTexOverridesPerChunk) {
            why = "M2TX count exceeds maximum";
            return false;
        }
        out.reserve(hdr.count);
        size_t at = sizeof(NativeM2TexOverridesHeader);
        for (uint32_t i = 0u; i < hdr.count; ++i) {
            if (size - at < sizeof(NativeM2TexOverrideEntryHeader)) {
                why = "M2TX entry header truncated";
                return false;
            }
            NativeM2TexOverrideEntryHeader eh = {};
            std::memcpy(&eh, body + at, sizeof(eh));
            at += sizeof(eh);
            if (eh.reserved != 0u || eh.pad[0] != 0u || eh.pad[1] != 0u || eh.pad[2] != 0u) {
                why = "M2TX entry has non-zero reserved field";
                return false;
            }
            if (eh.kind > kNativeM2TexOverrideBlpPath) {
                why = "M2TX entry has unknown kind";
                return false;
            }
            if (eh.kind != kNativeM2TexOverrideClear && eh.texIndex >= kNativeM2MaxTextures) {
                why = "M2TX entry texIndex exceeds protocol limit";
                return false;
            }
            NativeM2TexOverrideView v{};
            v.slotId   = eh.slotId;
            v.texIndex = eh.texIndex;
            v.kind     = eh.kind;
            v.gxTexId  = eh.gxTexId;
            if (eh.kind == kNativeM2TexOverrideBlpPath) {
                if (eh.pathLen == 0u || eh.pathLen > kNativeM2MaxPathBytes) {
                    why = "M2TX BlpPath entry has invalid pathLen";
                    return false;
                }
                if (size - at < eh.pathLen) {
                    why = "M2TX BlpPath payload truncated";
                    return false;
                }
                v.blpPath = std::string_view(reinterpret_cast<const char*>(body + at), eh.pathLen);
                at += eh.pathLen;
            } else if (eh.pathLen != 0u) {
                why = "M2TX non-BlpPath entry has non-zero pathLen";
                return false;
            }
            out.push_back(v);
        }
        if (at != size) {
            why = "M2TX trailing bytes after entries";
            return false;
        }
        return true;
    }

    /// Serializes a delta batch of replaceable texture override entries as a kChunkNativeM2TexOverrides chunk.
    inline void WriteNativeM2TexOverrides(Writer& out, const NativeM2TexOverrideView* entries, uint32_t count) {
        NativeM2TexOverridesHeader hdr = {};
        hdr.abi   = kNativeM2Abi;
        hdr.count = count;
        const size_t start = out.Begin(kChunkNativeM2TexOverrides);
        out.PutRecord(hdr);
        for (uint32_t i = 0u; i < count && entries; ++i) {
            const NativeM2TexOverrideView& e = entries[i];
            NativeM2TexOverrideEntryHeader eh{};
            eh.slotId   = e.slotId;
            eh.texIndex = e.texIndex;
            eh.kind     = e.kind;
            eh.gxTexId  = (e.kind == kNativeM2TexOverrideGxTexId) ? e.gxTexId : 0u;
            eh.pathLen  = (e.kind == kNativeM2TexOverrideBlpPath) ? static_cast<uint16_t>(e.blpPath.size()) : 0u;
            out.PutRecord(eh);
            if (eh.pathLen > 0u) {
                out.Put(e.blpPath.data(), eh.pathLen);
            }
        }
        out.End(start);
    }

    /// Decodes a kChunkNativeM2SplitAnim ('M2SB') payload into a validated record span.
    inline bool DecodeNativeM2SplitAnim(const uint8_t* body,
                                        size_t size,
                                        const NativeM2SplitAnimRecord*& records,
                                        uint32_t& count,
                                        const char*& why) {
        const NativeM2SplitAnimRecord* recs = nullptr;
        uint32_t                       cnt  = 0u;
        if (!detail::DecodeRecordBatch<NativeM2SplitAnimHeader>(
                body, size, kNativeM2MaxSplitAnimPerChunk, recs, cnt, why)) {
            records = nullptr;
            count   = 0u;
            return false;
        }
        for (uint32_t i = 0u; i < cnt; ++i) {
            if ((recs[i].flags & ~static_cast<uint8_t>(kNativeM2SplitKnownFlags)) != 0u) {
                why     = "M2SB record has unknown flags";
                records = nullptr;
                count   = 0u;
                return false;
            }
        }
        records = recs;
        count   = cnt;
        return true;
    }

    /// Serializes a delta batch of split-body and Follow-parent records as a kChunkNativeM2SplitAnim chunk.
    inline void WriteNativeM2SplitAnim(Writer& out, const NativeM2SplitAnimRecord* records, uint32_t count) {
        detail::WriteRecordBatch<NativeM2SplitAnimHeader>(out, kChunkNativeM2SplitAnim, records, count);
    }

    /// Decodes a kChunkNativeM2BoneOverrides ('M2BO') payload for a single slot.
    inline bool DecodeNativeM2BoneOverrides(const uint8_t* body,
                                            size_t size,
                                            uint32_t& outSlotId,
                                            const NativeM2BoneOverrideEntry*& entries,
                                            uint32_t& count,
                                            const char*& why) {
        why       = nullptr;
        outSlotId = 0u;
        entries   = nullptr;
        count     = 0u;
        if (!body || size < sizeof(NativeM2BoneOverridesHeader)) {
            why = "M2BO chunk shorter than header";
            return false;
        }
        NativeM2BoneOverridesHeader hdr = {};
        std::memcpy(&hdr, body, sizeof(hdr));
        if (hdr.abi != kNativeM2Abi) {
            why = "M2BO unknown abi";
            return false;
        }
        if (hdr.reserved != 0u) {
            why = "M2BO non-zero reserved field";
            return false;
        }
        if (hdr.count > kNativeM2MaxBoneOverridesPerSlot) {
            why = "M2BO count exceeds maximum";
            return false;
        }
        const size_t expected = sizeof(NativeM2BoneOverridesHeader) +
                                static_cast<size_t>(hdr.count) * sizeof(NativeM2BoneOverrideEntry);
        if (size != expected) {
            why = size < expected ? "M2BO chunk shorter than count" : "M2BO chunk longer than count";
            return false;
        }
        const auto* recs = hdr.count
                               ? reinterpret_cast<const NativeM2BoneOverrideEntry*>(body + sizeof(NativeM2BoneOverridesHeader))
                               : nullptr;
        for (uint32_t i = 0u; i < hdr.count; ++i) {
            if ((recs[i].flags & ~static_cast<uint16_t>(kNativeM2BoneOverrideKnownFlags)) != 0u) {
                why = "M2BO entry has unknown flags";
                return false;
            }
        }
        outSlotId = hdr.slotId;
        count     = hdr.count;
        entries   = recs;
        return true;
    }

    /// Serializes a per-slot procedural bone transform override list as a kChunkNativeM2BoneOverrides chunk.
    inline void WriteNativeM2BoneOverrides(Writer& out,
                                           uint32_t slotId,
                                           const NativeM2BoneOverrideEntry* entries,
                                           uint16_t count) {
        NativeM2BoneOverridesHeader hdr = {};
        hdr.abi      = kNativeM2Abi;
        hdr.slotId   = slotId;
        hdr.count    = count;
        hdr.reserved = 0u;
        const size_t start = out.Begin(kChunkNativeM2BoneOverrides);
        out.PutRecord(hdr);
        if (count > 0u && entries) {
            out.Put(entries, static_cast<size_t>(count) * sizeof(NativeM2BoneOverrideEntry));
        }
        out.End(start);
    }

    /// Decodes a kChunkNativeM2ModelTint ('M2MT') payload into a validated record span.
    inline bool DecodeNativeM2ModelTint(const uint8_t* body,
                                        size_t size,
                                        const NativeM2ModelTintRecord*& records,
                                        uint32_t& count,
                                        const char*& why) {
        const NativeM2ModelTintRecord* recs = nullptr;
        uint32_t                       cnt  = 0u;
        if (!detail::DecodeRecordBatch<NativeM2ModelTintHeader>(
                body, size, kNativeM2MaxModelTintPerChunk, recs, cnt, why)) {
            records = nullptr;
            count   = 0u;
            return false;
        }
        for (uint32_t i = 0u; i < cnt; ++i) {
            if ((recs[i].flags & ~static_cast<uint32_t>(kNativeM2TintKnownFlags)) != 0u) {
                why     = "M2MT record has unknown flags";
                records = nullptr;
                count   = 0u;
                return false;
            }
        }
        records = recs;
        count   = cnt;
        return true;
    }

    /// Serializes a delta batch of model tint records as a kChunkNativeM2ModelTint chunk.
    inline void WriteNativeM2ModelTint(Writer& out, const NativeM2ModelTintRecord* records, uint32_t count) {
        detail::WriteRecordBatch<NativeM2ModelTintHeader>(out, kChunkNativeM2ModelTint, records, count);
    }

} // namespace wxl::host::capture
