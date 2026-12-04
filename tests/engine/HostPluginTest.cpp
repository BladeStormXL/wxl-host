// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end integration test for dynamic x64 host plugin loading, services, and bidirectional plugin IPC.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "wxl/host/terminal/TerminalLink.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace
{
    std::wstring g_enginePath;
    std::string  g_pluginPathUtf8;

    constexpr uint16_t kMsgPing        = 900;
    constexpr uint16_t kMsgPong        = 901;
    constexpr uint16_t kCallLeaseEcho  = 902;
    constexpr uint16_t kCallQueryState = 903;
    constexpr uint32_t kServiceMagic   = 0x57584C31u;

    struct LeaseReplyHeader
    {
        uint32_t magic;
        uint32_t byteCount;
        uint32_t xorSeed;
        uint32_t reserved;
    };

    struct StateReply
    {
        uint32_t startedCount;
        uint32_t lastFrame;
        uint32_t hasScheduler;
        uint32_t hasFiles;
        uint32_t serviceRoundTripOk;
        uint32_t badVersionNullOk;
    };

    std::string PathToUtf8(const std::filesystem::path& p)
    {
        const std::u8string u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
}

TEST_CASE("host plugin loader: dynamic load, services, bidirectional messages, arena lease call, and frame hook")
{
    REQUIRE_FALSE(g_enginePath.empty());
    REQUIRE_FALSE(g_pluginPathUtf8.empty());

    wxl::host::terminal::TerminalLink   link;
    wxl::host::terminal::StartOptions   opts;
    opts.enginePath     = g_enginePath;
    opts.extraArguments = L"--workers 2 --render-probe off --file-trace off";

    std::string error;
    REQUIRE_MESSAGE(link.Start(opts, error), error);

    // 1. Missing DLL fails cleanly without crashing the host.
    std::string badErr;
    CHECK_FALSE(link.LoadPlugin("Z:\\does_not_exist\\missing_plugin64.dll", badErr));
    CHECK_FALSE(badErr.empty());

    // 2. Dynamic load of wxl-host-sample-plugin64.dll succeeds and is idempotent.
    REQUIRE_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), error), error);
    REQUIRE_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), error), error);

    // 3. Fire-and-forget bidirectional plugin IPC (900 -> 901).
    struct PongCapture
    {
        std::atomic<bool> received{ false };
        uint32_t          bytes = 0;
        uint8_t           data[64]{};
    } pong;

    REQUIRE(link.OnPluginMessage(
        kMsgPong,
        [](void* user, uint16_t id, const void* payload, uint32_t bytes) {
            auto* cap = static_cast<PongCapture*>(user);
            if (id != kMsgPong || bytes > sizeof(cap->data)) return;
            std::memcpy(cap->data, payload, bytes);
            cap->bytes = bytes;
            cap->received.store(true, std::memory_order_release);
        },
        &pong));

    const uint8_t pingPayload[16] = { 0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
                                      0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F };
    REQUIRE(link.Post(kMsgPing, pingPayload, sizeof(pingPayload)));

    for (int i = 0; i < 200 && !pong.received.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    REQUIRE(pong.received.load(std::memory_order_acquire));
    REQUIRE(pong.bytes >= sizeof(pingPayload));
    for (size_t i = 0; i < sizeof(pingPayload); ++i)
        CHECK(pong.data[i] == static_cast<uint8_t>(pingPayload[i] ^ 0x5Au));

    // 4. Synchronous plugin call with inline reply + 128 KiB shared-memory arena lease (902).
    const uint32_t       reqWords[2] = { 128u * 1024u, 0x7Bu };
    LeaseReplyHeader     hdr{};
    uint32_t             replyBytes = 0;
    std::vector<uint8_t> arenaBuf(128u * 1024u);
    uint32_t             dataBytes = 0;

    const auto callStatus = link.CallCopy(kCallLeaseEcho, reqWords, sizeof(reqWords), &hdr, sizeof(hdr), &replyBytes,
                                          arenaBuf.data(), static_cast<uint32_t>(arenaBuf.size()), &dataBytes);
    REQUIRE(callStatus == wxl::host::transport::CallStatus::Ok);
    REQUIRE(replyBytes == sizeof(hdr));
    CHECK(hdr.magic == kServiceMagic);
    CHECK(hdr.byteCount == 128u * 1024u);
    CHECK(hdr.xorSeed == 0x7Bu);
    REQUIRE(dataBytes == 128u * 1024u);
    bool patternOk = true;
    for (uint32_t i = 0; i < dataBytes; ++i)
    {
        if (arenaBuf[i] != static_cast<uint8_t>((i + 0x7Bu) & 0xFFu))
        {
            patternOk = false;
            break;
        }
    }
    CHECK(patternOk);

    // 5. FrameEnd hook + built-in host services + inter-plugin service registry (903).
    link.FrameBegin(42u, 16667u);
    link.FrameEnd(42u);

    StateReply state{};
    uint32_t   stateBytes = 0;
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        const auto st = link.CallCopy(kCallQueryState, nullptr, 0u, &state, sizeof(state), &stateBytes, nullptr, 0u, nullptr);
        REQUIRE(st == wxl::host::transport::CallStatus::Ok);
        if (state.lastFrame == 42u) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(state.startedCount == 1u);
    CHECK(state.lastFrame == 42u);
    CHECK(state.hasScheduler == 1u);
    CHECK(state.hasFiles == 1u);
    CHECK(state.serviceRoundTripOk == 1u);
    CHECK(state.badVersionNullOk == 1u);

    link.Stop();
}

int wmain(int argc, wchar_t** argv)
{
    std::vector<std::string> narrowArgs;
    std::vector<const char*> ptrs;
    narrowArgs.reserve(static_cast<size_t>(argc));

    for (int i = 0; i < argc; ++i)
    {
        if (std::wcscmp(argv[i], L"--engine") == 0 && i + 1 < argc)
        {
            g_enginePath = argv[++i];
            continue;
        }
        if (std::wcscmp(argv[i], L"--plugin") == 0 && i + 1 < argc)
        {
            g_pluginPathUtf8 = PathToUtf8(std::filesystem::path(argv[++i]));
            continue;
        }
        narrowArgs.push_back(PathToUtf8(std::filesystem::path(argv[i])));
    }
    for (const auto& s : narrowArgs) ptrs.push_back(s.c_str());

    doctest::Context ctx;
    ctx.applyCommandLine(static_cast<int>(ptrs.size()), ptrs.data());
    return ctx.run();
}
