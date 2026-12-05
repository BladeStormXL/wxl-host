// SPDX-License-Identifier: GPL-3.0-or-later
// The native M2 chunks that carry an instance slot's state: submesh visibility ('M2SV'), animation ('M2AN'), texture
// overrides ('M2TX'), upper-body animation and Follow-parent link ('M2SB'), bone overrides ('M2BO') and tints ('M2MT').
// Their decoders and writers, header-only, x86 and x64.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/NativeM2Encoding.hpp"
#include "wxl/host/capture/NativeM2Types.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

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
