// SPDX-License-Identifier: GPL-3.0-or-later
// The semantic scene tags (kChunkSceneTag), the per-frame environment block (kChunkNativeEnv) and the shared point
// lights (kChunkNativeLights) of the GX stream, wxl.gxnative version 4: their records, checks, decoders and writers.
// Header-only, x86 (the terminal writes them) and x64 (the engine reads them).

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

    /// Semantic 8-bit stencil categories written on backbuffer draws (bits 0..5 = category, bit 6 = indoor).
    enum SceneTagCategory : uint32_t {
        kSceneTagSky         = 0u,
        kSceneTagTerrain     = 1u,
        kSceneTagWmo         = 2u,
        kSceneTagM2          = 3u,
        kSceneTagCharacters  = 4u,
        kSceneTagWater       = 5u,
        kSceneTagTransparent = 6u,
        kSceneTagIndoorBit   = 0x40u,
    };

    /// kChunkSceneTag ('STAG'): semantic 8-bit stencil tag for subsequent backbuffer draws.
    struct SceneTagRecord {
        uint32_t tag; ///< low 8 bits written to stencil (0..6 | 0x40 indoor)
    };
    static_assert(sizeof(SceneTagRecord) == 4, "SceneTagRecord is part of the stream's format");

    inline bool DecodeSceneTag(const uint8_t* body, size_t size, SceneTagRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(SceneTagRecord)) {
            why = size < sizeof(SceneTagRecord) ? "scene tag shorter than its record" : "scene tag longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return true;
    }

    inline void WriteSceneTag(Writer& out, uint32_t tag) {
        const SceneTagRecord rec{ tag & 0xFFu };
        const size_t         start = out.Begin(kChunkSceneTag);
        out.PutRecord(rec);
        out.End(start);
    }

    inline constexpr uint32_t kNativeEnvAbi = 1;

    /// NativeEnvRecord::flags (and NativeFrame::skybox.w).
    enum NativeEnvFlags : uint32_t {
        kNativeEnvValid           = 1u << 0,
        kNativeEnvFromRetailLight = 1u << 1,
        kNativeEnvHasOverrideSun  = 1u << 2,
        kNativeEnvIndoor          = 1u << 3,
        kNativeEnvKnownFlags      = kNativeEnvValid | kNativeEnvFromRetailLight | kNativeEnvHasOverrideSun | kNativeEnvIndoor,
    };

    /// kChunkNativeEnv ('NENV'): per-frame environment block (sun/moon/sky/fog/skybox), cross-arch POD.
    struct NativeEnvRecord {
        uint32_t abi;              ///< kNativeEnvAbi (1)
        uint32_t flags;            ///< NativeEnvFlags
        uint32_t reserved[2];      ///< 0
        float    sunDir[4];        ///< world-space unit vector towards sun; w = sunDir.z (elevation) or attenuation
        float    moonDir[4];       ///< world-space unit vector towards moon/secondary light; w = sunMoonPath
        float    sunColor[4];      ///< linear RGB, w = glow
        float    directColor[4];   ///< linear RGB, w = shadowOpacity
        float    ambientColor[4];  ///< linear RGB, w = cloudDensity
        float    skyTop[4];        ///< linear RGB, w = 0
        float    skyMiddle[4];     ///< linear RGB, w = 0
        float    skyBand1[4];      ///< linear RGB, w = 0
        float    skyBand2[4];      ///< linear RGB, w = 0
        float    skySmog[4];       ///< linear RGB, w = 0
        float    skyFog[4];        ///< linear RGB, w = 0
        float    fogColor[4];      ///< linear RGB, w = interiorFogBlend
        float    fogParams[4];     ///< fogStart, fogEnd, fogDensity, farClip
        float    weather[4];       ///< weatherIntensity, stormBlend, showSky, dayProgression
        uint32_t skybox[4];        ///< skyboxFdid, celestialSkyboxFdid, skyboxFlags, envFlags
    };
    static_assert(sizeof(NativeEnvRecord) == 256, "NativeEnvRecord is part of the stream's format");
    static_assert(offsetof(NativeEnvRecord, sunDir) == 16 && offsetof(NativeEnvRecord, skybox) == 240);

    inline const char* NativeEnvInvalid(const NativeEnvRecord& record) {
        if (record.abi != kNativeEnvAbi) return "unknown environment block version (abi)";
        if (record.flags & ~static_cast<uint32_t>(kNativeEnvKnownFlags)) return "unknown environment block flags";
        if (record.reserved[0] != 0 || record.reserved[1] != 0) return "environment block reserved words not 0";
        const float* rows[] = {
            record.sunDir, record.moonDir, record.sunColor, record.directColor, record.ambientColor,
            record.skyTop, record.skyMiddle, record.skyBand1, record.skyBand2, record.skySmog, record.skyFog,
            record.fogColor, record.fogParams, record.weather
        };
        for (const float* row : rows)
            for (int i = 0; i < 4; ++i)
                if (!(row[i] == row[i]) || row[i] > 3.0e38f || row[i] < -3.0e38f) return "environment block float not finite";
        return nullptr;
    }

    inline bool DecodeNativeEnv(const uint8_t* body, size_t size, NativeEnvRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(NativeEnvRecord)) {
            why = size < sizeof(NativeEnvRecord) ? "environment block shorter than its record" : "environment block longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return (why = NativeEnvInvalid(out)) == nullptr;
    }

    inline void WriteNativeEnv(Writer& out, const NativeEnvRecord& record) {
        const size_t start = out.Begin(kChunkNativeEnv);
        out.PutRecord(record);
        out.End(start);
    }

    inline constexpr uint32_t kNativeLightsAbi      = 1;
    inline constexpr uint32_t kNativeLightsMaxCount = 2048;

    /// kChunkNativeLights ('NLGT') header, followed by count * NativePointLight.
    struct NativeLightsHeader {
        uint32_t abi;         ///< kNativeLightsAbi (1)
        uint32_t count;       ///< 0..kNativeLightsMaxCount
        uint32_t reserved[2]; ///< 0
    };
    static_assert(sizeof(NativeLightsHeader) == 16, "NativeLightsHeader is part of the stream's format");

    /// Shared GPU point/spot light record (48 bytes, exact layout match with the renderer's GPU point light).
    struct NativePointLight {
        float    position[3]; ///< world-space position (yards)
        float    radius;      ///< influence radius (yards; <= 0 disables)
        float    color[3];    ///< linear RGB
        float    intensity;   ///< luminous intensity multiplier
        uint32_t flags;       ///< light type and behavior flags
        uint32_t pad[3];      ///< reserved / spot cone parameters
    };
    static_assert(sizeof(NativePointLight) == 48, "NativePointLight is part of the stream's format");

    inline bool DecodeNativeLights(const uint8_t* body, size_t size, const NativePointLight*& lights, uint32_t& count, const char*& why) {
        why    = nullptr;
        lights = nullptr;
        count  = 0;
        if (size < sizeof(NativeLightsHeader)) {
            why = "lights chunk shorter than its header";
            return false;
        }
        NativeLightsHeader hdr = {};
        std::memcpy(&hdr, body, sizeof hdr);
        if (hdr.abi != kNativeLightsAbi) {
            why = "unknown lights chunk version (abi)";
            return false;
        }
        if (hdr.reserved[0] != 0 || hdr.reserved[1] != 0) {
            why = "lights chunk reserved words not 0";
            return false;
        }
        if (hdr.count > kNativeLightsMaxCount) {
            why = "lights chunk exceeds maximum count";
            return false;
        }
        const size_t expected = sizeof(NativeLightsHeader) + static_cast<size_t>(hdr.count) * sizeof(NativePointLight);
        if (size != expected) {
            why = size < expected ? "lights chunk shorter than its count" : "lights chunk longer than its count";
            return false;
        }
        count  = hdr.count;
        lights = count ? reinterpret_cast<const NativePointLight*>(body + sizeof(NativeLightsHeader)) : nullptr;
        return true;
    }

    inline void WriteNativeLights(Writer& out, const NativePointLight* lights, uint32_t count) {
        NativeLightsHeader hdr = {};
        hdr.abi                = kNativeLightsAbi;
        hdr.count              = count;
        const size_t start     = out.Begin(kChunkNativeLights);
        out.PutRecord(hdr);
        if (count && lights) out.Put(lights, static_cast<size_t>(count) * sizeof(NativePointLight));
        out.End(start);
    }

} // namespace wxl::host::capture
