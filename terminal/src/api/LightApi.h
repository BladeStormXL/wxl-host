// SPDX-License-Identifier: GPL-3.0-or-later
// Consumer copy of the "wxl.light" service C ABI (wxl-db2 / wxl-modern-adt): retail lighting tables & skybox state.

#ifndef WXL_LIGHT_API_H
#define WXL_LIGHT_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WXL_LIGHT_API_NAME    "wxl.light"
#define WXL_LIGHT_API_VERSION 4

typedef struct WXL_LightRgb
{
    float r, g, b;
} WXL_LightRgb;

typedef struct WXL_LightState
{
    int      valid;
    uint32_t lightId;
    uint32_t paramsId;

    WXL_LightRgb direct, ambient;
    WXL_LightRgb skyTop, skyMiddle, skyBand1, skyBand2, skySmog, skyFog;
    WXL_LightRgb sunColor, cloudSunColor, cloudEmissive, cloudLayer1Ambient, cloudLayer2Ambient;
    WXL_LightRgb oceanClose, oceanFar, riverClose, riverFar;
    WXL_LightRgb horizonAmbient, groundAmbient;
    WXL_LightRgb endFogColor, sunFogColor, fogHeightColor, endFogHeightColor;

    float shadowOpacity;
    float fogEnd, fogScaler, fogDensity;
    float fogHeight, fogHeightScaler, fogHeightDensity;
    float fogZScalar, mainFogStartDist, mainFogEndDist;
    float sunFogAngle, sunFogStrength, cloudDensity;
    float endFogColorDistance, fogStartOffset;
    float fogHeightCoefficients[4];
    float mainFogCoefficients[4];
    float heightDensityFogCoeff[4];

    uint32_t colorGradingFdid, darkerColorGradingFdid;

    uint32_t lightSkyboxId, cloudTypeId, paramsFlags;
    float glow, highlightSky;
    float waterShallowAlpha, waterDeepAlpha;
    float oceanShallowAlpha, oceanDeepAlpha;
    float sunPolar, sunAzimuth;
    float sunAttenuationStart, sunAttenuationEnd;
    float overrideSunPosition[3];
    float overrideCelestialSphere[3];

    uint32_t skyboxFdid, celestialSkyboxFdid, skyboxFlags;
} WXL_LightState;

typedef struct WXL_ZoneLightHit
{
    uint32_t zoneId;
    uint32_t lightId;
    uint32_t paramsId;
    float    depth;
} WXL_ZoneLightHit;

typedef struct WXL_LightApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    int(__cdecl* StatusLoaded)(void);
    int(__cdecl* StatusFailed)(void);
    const char*(__cdecl* StatusError)(void);
    void(__cdecl* StatusCounts)(uint32_t* lights, uint32_t* data, uint32_t* params, uint32_t* skyboxes);

    int(__cdecl* Evaluate)(int mapId, const float worldPos[3], float timeHalfMinutes, WXL_LightState* out);
    int(__cdecl* Current)(WXL_LightState* out);

    void(__cdecl* SetMapOverride)(int mapId);
    int(__cdecl* MapOverride)(void);

    void(__cdecl* SetTimeOverride)(float timeHalfMinutes);
    float(__cdecl* TimeOverride)(void);
    float(__cdecl* WorldTimeHalfMinutes)(void);

    int(__cdecl* EvaluateParams)(uint32_t paramsId, float timeHalfMinutes, WXL_LightState* out);
    uint32_t(__cdecl* ZoneLightsAt)(int mapId, const float worldPos[3], float margin, WXL_ZoneLightHit* out, uint32_t max);
    uint32_t(__cdecl* ZoneLightIds)(int mapId, uint32_t* out, uint32_t max);
} WXL_LightApi;

#ifdef __cplusplus
}
#endif

#endif // WXL_LIGHT_API_H
