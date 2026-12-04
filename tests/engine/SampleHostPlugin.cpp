// SPDX-License-Identifier: GPL-3.0-or-later
// Sample x64 host plugin DLL compiled solely against the public C ABI (wxl/HostPluginApi.h).

#include "wxl/HostPluginApi.h"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace
{
    constexpr uint16_t kMsgPing         = 900;
    constexpr uint16_t kMsgPong         = 901;
    constexpr uint16_t kCallLeaseEcho   = 902;
    constexpr uint16_t kCallQueryState  = 903;
    constexpr uint32_t kServiceMagic    = 0x57584C31u;

    struct SampleService
    {
        uint32_t magic;
    };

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

    struct PluginState
    {
        const WXL_HostApi*     host = nullptr;
        SampleService          svc{ kServiceMagic };
        std::atomic<uint32_t>  startedCount{ 0 };
        std::atomic<uint32_t>  lastFrame{ 0 };
        uint32_t               hasScheduler       = 0;
        uint32_t               hasFiles           = 0;
        uint32_t               serviceRoundTripOk = 0;
        uint32_t               badVersionNullOk   = 0;
    };

    PluginState g_state;

    void __cdecl OnPingMessage(void* user, uint16_t /*id*/, const void* payload, uint32_t bytes)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || bytes > 256) return;
        uint8_t out[256] = {};
        const auto* in   = static_cast<const uint8_t*>(payload);
        for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(in[i] ^ 0x5Au);
        s->host->PostToTerminal(kMsgPong, out, bytes);
    }

    void __cdecl OnLeaseEchoCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;

        uint32_t requestedBytes = 4096u;
        uint32_t seed           = 0x33u;
        if (call->requestBytes >= 8u && call->request)
        {
            const auto* words = static_cast<const uint32_t*>(call->request);
            requestedBytes    = words[0];
            seed              = words[1];
        }

        WXL_HostLease lease{};
        if (!s->host->AllocateLease(requestedBytes, 2000u, &lease) || !lease.data)
        {
            s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        auto* dst = static_cast<uint8_t*>(lease.data);
        for (uint32_t i = 0; i < requestedBytes; ++i) dst[i] = static_cast<uint8_t>((i + seed) & 0xFFu);

        LeaseReplyHeader hdr{ kServiceMagic, requestedBytes, seed, 0u };
        s->host->CompleteCallWithLease(call, 0u, &hdr, sizeof(hdr), &lease);
    }

    void __cdecl OnQueryStateCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;
        StateReply reply{};
        reply.startedCount       = s->startedCount.load(std::memory_order_acquire);
        reply.lastFrame          = s->lastFrame.load(std::memory_order_acquire);
        reply.hasScheduler       = s->hasScheduler;
        reply.hasFiles           = s->hasFiles;
        reply.serviceRoundTripOk = s->serviceRoundTripOk;
        reply.badVersionNullOk   = s->badVersionNullOk;
        s->host->CompleteCall(call, 0u, &reply, sizeof(reply));
    }

    int __cdecl OnStart(void* user)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host) return 0;
        s->startedCount.fetch_add(1u, std::memory_order_acq_rel);
        s->hasScheduler = s->host->GetService(WXL_HOST_SVC_SCHEDULER, 1u) != nullptr ? 1u : 0u;
        s->hasFiles     = s->host->GetService(WXL_HOST_SVC_FILES, 1u) != nullptr ? 1u : 0u;

        s->host->PublishService("test.sample.service", 1u, &s->svc);
        const auto* resolved  = static_cast<const SampleService*>(s->host->GetService("test.sample.service", 1u));
        s->serviceRoundTripOk = (resolved && resolved->magic == kServiceMagic) ? 1u : 0u;
        s->badVersionNullOk   = s->host->GetService("test.sample.service", 2u) == nullptr ? 1u : 0u;

        if (!s->host->RegisterMessage(kMsgPing, &OnPingMessage, s)) return 0;
        if (!s->host->RegisterCall(kCallLeaseEcho, &OnLeaseEchoCall, s)) return 0;
        if (!s->host->RegisterCall(kCallQueryState, &OnQueryStateCall, s)) return 0;
        s->host->Log(WXL_HOST_LOG_INFO, "sample-plugin", "started cleanly");
        return 1;
    }

    void __cdecl OnStop(void* user)
    {
        auto* s = static_cast<PluginState*>(user);
        if (s && s->host) s->host->Log(WXL_HOST_LOG_INFO, "sample-plugin", "stopped cleanly");
    }

    void __cdecl OnFrameEnd(void* user, uint32_t frame)
    {
        auto* s = static_cast<PluginState*>(user);
        if (s) s->lastFrame.store(frame, std::memory_order_release);
    }
}

extern "C" __declspec(dllexport) int __cdecl WXL_HostPluginEntry(const WXL_HostApi* host, WXL_HostPluginDesc* outDesc)
{
    if (!host || host->apiVersion != WXL_HOST_PLUGIN_API_VERSION || !outDesc) return 0;
    g_state.host         = host;
    outDesc->name        = "sample-plugin";
    outDesc->order       = 250u;
    outDesc->user        = &g_state;
    outDesc->OnStart     = &OnStart;
    outDesc->OnStop      = &OnStop;
    outDesc->OnFrameEnd  = &OnFrameEnd;
    return 1;
}
