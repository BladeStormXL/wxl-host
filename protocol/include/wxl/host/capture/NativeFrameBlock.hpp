// SPDX-License-Identifier: GPL-3.0-or-later
// The world's frame block of the GX stream (kChunkNativeFrame, wxl.gxnative version 3 and later): its record, its
// check, decoder and writer, and the eye of a view matrix. Header-only, x86 (the terminal writes it) and x64 (the
// engine reads it).

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

    inline constexpr uint32_t kNativeFrameAbi = 1;

    /// NativeFrameRecord::event.
    enum NativeFrameEvent : uint32_t {
        /// CGWorldFrame::OnWorldRender 0x004F8EA0 begins (wxl-core's OnWorldRender event): the world's view and projection
        /// are on the device (CGWorldFrame::OnWorldUpdate's SetupWorldProjection), the world not drawn yet.
        kNativeFrameWorldBegin = 1,
        /// It has returned (OnWorldSceneEnd: the world, its liquids, particles and FFX's glow drawn, the names not yet).
        kNativeFrameWorldEnd   = 2,
    };

    /// NativeFrameRecord::flags.
    enum NativeFrameFlags : uint32_t {
        kNativeFrameWorld      = 1u << 0,  ///< view, projection and viewport are the world's (else: zeros, no world this frame)
        kNativeFrameKnownFlags = kNativeFrameWorld,
    };

    /// What the terminal knows of the world at its begin and end (both carry the same block, read at the begin).
    struct NativeFrameRecord {
        uint32_t abi;            ///< kNativeFrameAbi
        uint32_t event;          ///< NativeFrameEvent
        uint32_t clientFrame;    ///< CGxDevice's frame count (+0xF68)
        uint32_t flags;          ///< NativeFrameFlags
        double   seconds;        ///< the terminal's clock (QueryPerformanceCounter since it started), never wrapped
        /// The world's view, row-major (D3D's row vectors: p_view = p_world * view): the device's GxXform_View (CGxDevice
        /// xforms[10], the camera's turn alone: the client draws the world about the camera) with the eye's translation.
        float    view[16];
        float    projection[16]; ///< CGxDevice::m_projNative (+0xFC8): what the world's programs draw with
        float    viewport[6];    ///< the world's GX viewport: x_l, x_h, y_l, y_h (0..1 of the target, y from its bottom), z_l, z_h
        float    camera[3];      ///< the eye in the world, yards (CGCamera::m_position)
        float    deltaSeconds;   ///< seconds since the world's last begin (0 the first time)
    };
    static_assert(sizeof(NativeFrameRecord) == 192, "NativeFrameRecord is part of the stream's format");
    static_assert(offsetof(NativeFrameRecord, seconds) == 16 && offsetof(NativeFrameRecord, viewport) == 152);

    /// Why @p record cannot be a frame block the engine reads, or null.
    inline const char* NativeFrameInvalid(const NativeFrameRecord& record) {
        if (record.abi != kNativeFrameAbi) return "unknown frame block version (abi)";
        if (record.event != kNativeFrameWorldBegin && record.event != kNativeFrameWorldEnd) return "unknown frame block event";
        if (record.flags & ~static_cast<uint32_t>(kNativeFrameKnownFlags)) return "unknown frame block flags";
        if (!(record.seconds >= 0.0) || !(record.deltaSeconds >= 0.0f)) return "a frame block's clock negative or not a number";
        if (record.flags & kNativeFrameWorld) {
            const float* all[] = { record.view, record.projection };
            for (const float* m : all)
                for (int i = 0; i < 16; ++i)
                    if (!(m[i] == m[i]) || m[i] > 3.0e38f || m[i] < -3.0e38f) return "a frame block's matrix not finite";
            const float* v = record.viewport;
            if (!(v[0] >= 0.0f && v[1] > v[0] && v[1] <= 1.0f && v[2] >= 0.0f && v[3] > v[2] && v[3] <= 1.0f))
                return "a frame block's viewport empty or outside 0..1";
            if (!(v[4] >= 0.0f && v[5] > v[4] && v[5] <= 1.0f)) return "a frame block's depth range empty or outside 0..1";
        }
        return nullptr;
    }

    inline bool DecodeNativeFrame(const uint8_t* body, size_t size, NativeFrameRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(NativeFrameRecord)) {
            why = size < sizeof(NativeFrameRecord) ? "frame block shorter than its record" : "frame block longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return (why = NativeFrameInvalid(out)) == nullptr;
    }

    inline void WriteNativeFrame(Writer& out, const NativeFrameRecord& record) {
        const size_t start = out.Begin(kChunkNativeFrame);
        out.PutRecord(record);
        out.End(start);
    }

    /// The eye of a row-major view matrix (row vectors, an affine transform: p_view = p * view): -t * R^T.
    inline void NativeEyeOf(const float (&view)[16], float (&eye)[3]) {
        const float tx = view[12], ty = view[13], tz = view[14];
        for (int i = 0; i < 3; ++i) eye[i] = -(tx * view[i * 4 + 0] + ty * view[i * 4 + 1] + tz * view[i * 4 + 2]);
    }

} // namespace wxl::host::capture
