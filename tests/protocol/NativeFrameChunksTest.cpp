// The frame-level chunks of the native stream (wxl/host/capture/NativePass.hpp): the world's frame block, the scene
// tag, the environment and the lights, written, read, refused when they break a rule, and skipped by a reader that
// does not know them. Part of the native pass test (NativePassTest.cpp).

#include <doctest/doctest.h>

#include "NativePassTestSupport.hpp"

#include "wxl/host/capture/NativePass.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/capture/Writer.hpp"

#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace wxl::host::capture::tests;

TEST_CASE("native frame block: written, read, and refused when it breaks a rule")
{
    cap::NativeFrameRecord f{};
    f.abi         = cap::kNativeFrameAbi;
    f.event       = cap::kNativeFrameWorldBegin;
    f.clientFrame = 77;
    f.flags       = cap::kNativeFrameWorld;
    f.seconds     = 7200.123456789;  // past 3600 s: never wrapped
    f.deltaSeconds = 0.016f;
    // A view: the eye at (3, -4, 5), WoW's axes turned (x forward, z up) to row vectors.
    const float rot[9] = { 0, 0, 1, -1, 0, 0, 0, 1, 0 };
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) f.view[i * 4 + j] = rot[i * 3 + j];
    const float eye[3] = { 3, -4, 5 };
    for (int j = 0; j < 3; ++j) f.view[12 + j] = -(eye[0] * rot[0 * 3 + j] + eye[1] * rot[1 * 3 + j] + eye[2] * rot[2 * 3 + j]);
    f.view[15] = 1;
    f.projection[0] = 1.104f, f.projection[5] = 1.9626f, f.projection[10] = 1.000286f, f.projection[11] = 1, f.projection[14] = -0.2001f;
    const float vp[6] = { 0, 1, 0, 1, 0, 0.94f };
    std::memcpy(f.viewport, vp, sizeof vp);
    cap::NativeEyeOf(f.view, f.camera);
    CHECK(f.camera[0] == doctest::Approx(3.0f));
    CHECK(f.camera[1] == doctest::Approx(-4.0f));
    CHECK(f.camera[2] == doctest::Approx(5.0f));
    CHECK(cap::NativeFrameInvalid(f) == nullptr);

    cap::Writer out;
    cap::WriteNativeFrame(out, f);
    const std::vector<uint8_t> clear = ClearChunk();
    std::vector<uint8_t>       bytes = out.Bytes();
    bytes.insert(bytes.end(), clear.begin(), clear.end());
    Seen s;
    REQUIRE(ReadAll(bytes, s));
    REQUIRE(s.frames.size() == 1);
    CHECK(std::memcmp(&s.frames[0], &f, sizeof f) == 0);
    CHECK(s.frames[0].seconds == 7200.123456789);
    CHECK(s.clears == 1);

    auto refused = [&](cap::NativeFrameRecord bad) {
        cap::Writer w;
        cap::WriteNativeFrame(w, bad);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.frames.empty());
        return r.refusals.empty() ? std::string() : r.refusals.front();
    };
    cap::NativeFrameRecord b = f;
    b.event = 3;
    CHECK(refused(b) == "unknown frame block event");
    b = f;
    b.viewport[5] = 1.5f;
    CHECK(refused(b) == "a frame block's depth range empty or outside 0..1");
    b = f;
    b.view[3] = std::numeric_limits<float>::quiet_NaN();
    CHECK(refused(b) == "a frame block's matrix not finite");
    b = f;
    b.flags = 2;
    CHECK(refused(b) == "unknown frame block flags");

    // A reader without the chunk's case reads on: OnNativeFrame's default.
    struct Old final : cap::StreamSink
    {
        uint32_t clears = 0;
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    } old;
    REQUIRE(ReadAll(bytes, old));
    CHECK(old.clears == 1);
}

TEST_CASE("SceneFrame v4 chunks: STAG, NENV, NLGT round-trip, validation, and backward-compatible skipping")
{
    cap::Writer out;
    cap::WriteSceneTag(out, cap::kSceneTagTerrain);
    cap::WriteSceneTag(out, cap::kSceneTagWmo | cap::kSceneTagIndoorBit);

    cap::NativeEnvRecord env{};
    env.abi          = cap::kNativeEnvAbi;
    env.flags        = cap::kNativeEnvValid | cap::kNativeEnvFromRetailLight | cap::kNativeEnvHasOverrideSun;
    env.sunDir[0]    = 0.0f;
    env.sunDir[1]    = 0.6f;
    env.sunDir[2]    = 0.8f;
    env.sunDir[3]    = 0.8f;
    env.sunColor[0]  = 1.0f;
    env.sunColor[1]  = 0.9f;
    env.sunColor[2]  = 0.7f;
    env.sunColor[3]  = 1.25f;
    env.skyTop[2]    = 0.45f;
    env.skybox[0]    = 12345u;
    env.skybox[1]    = 67890u;
    env.skybox[2]    = 3u;
    env.skybox[3]    = env.flags;
    CHECK(cap::NativeEnvInvalid(env) == nullptr);
    cap::WriteNativeEnv(out, env);

    cap::NativePointLight lights[2]{};
    lights[0] = { { 10.0f, 20.0f, 30.0f }, 15.0f, { 1.0f, 0.5f, 0.1f }, 2.5f, 1u, { 0, 0, 0 } };
    lights[1] = { { -5.0f, 2.0f, 8.0f }, 25.0f, { 0.2f, 0.4f, 1.0f }, 1.2f, 2u, { 0, 0, 0 } };
    cap::WriteNativeLights(out, lights, 2);

    const std::vector<uint8_t> clear = ClearChunk();
    std::vector<uint8_t>       bytes = out.Bytes();
    bytes.insert(bytes.end(), clear.begin(), clear.end());

    Seen s;
    REQUIRE(ReadAll(bytes, s));
    CHECK(s.refusals.empty());
    REQUIRE(s.tags.size() == 2);
    CHECK(s.tags[0] == cap::kSceneTagTerrain);
    CHECK(s.tags[1] == (cap::kSceneTagWmo | cap::kSceneTagIndoorBit));
    REQUIRE(s.envs.size() == 1);
    CHECK(std::memcmp(&s.envs[0], &env, sizeof env) == 0);
    REQUIRE(s.lightLists.size() == 1);
    REQUIRE(s.lightLists[0].size() == 2);
    CHECK(std::memcmp(s.lightLists[0].data(), lights, sizeof lights) == 0);
    CHECK(s.clears == 1);

    // Invalid env / lights chunks are refused cleanly without stopping the stream.
    {
        cap::NativeEnvRecord badEnv = env;
        badEnv.sunDir[0]            = std::numeric_limits<float>::quiet_NaN();
        cap::Writer w;
        cap::WriteNativeEnv(w, badEnv);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.envs.empty());
        REQUIRE(r.refusals.size() == 1);
        CHECK(r.refusals[0] == "environment block float not finite");
    }
    {
        cap::Writer            w;
        cap::NativeLightsHeader hdr{ cap::kNativeLightsAbi, cap::kNativeLightsMaxCount + 1u, { 0, 0 } };
        const size_t           st = w.Begin(cap::kChunkNativeLights);
        w.PutRecord(hdr);
        w.End(st);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.lightLists.empty());
        REQUIRE(r.refusals.size() == 1);
        CHECK(r.refusals[0] == "lights chunk exceeds maximum count");
    }

    // A sink with default no-op handlers skips STAG/NENV/NLGT seamlessly.
    struct Old final : cap::StreamSink
    {
        uint32_t clears = 0;
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    } old;
    REQUIRE(ReadAll(bytes, old));
    CHECK(old.clears == 1);
}
