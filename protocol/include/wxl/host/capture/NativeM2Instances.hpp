// SPDX-License-Identifier: GPL-3.0-or-later
// The native M2 chunks that place models in the scene: a model's registration ('M2MD'), the instance upserts ('M2IN'),
// the per-pass visibility draw ('M2DR') and the clear ('M2CL'). Their decoders and writers, header-only, x86 and x64.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/NativeM2Encoding.hpp"
#include "wxl/host/capture/NativeM2Types.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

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

} // namespace wxl::host::capture
