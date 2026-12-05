// SPDX-License-Identifier: GPL-3.0-or-later
// Sample x64 host plugin DLL compiled solely against the public C ABI (wxl/HostPluginApi.h), version 2: messages, calls,
// leases, the files, scheduler and settings, dedicated threads and a shared channel with its x86 side (the test).
// This part: the state, the messages, the settings, the lifecycle and the entry point; the files checks are in
// SamplePluginFiles.cpp, the scheduler and threads checks in SamplePluginScheduler.cpp.

#include "SampleHostPluginInternal.hpp"
#include "SamplePluginProtocol.hpp"
#include "wxl/HostPluginApi.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace sample::detail
{
    volatile uint32_t* Ring(PluginState& s)
    {
        return static_cast<volatile uint32_t*>(s.channel.base);
    }
}

namespace
{
    using namespace sample;
    using namespace sample::detail;

    PluginState g_state;

    void ReadSettings(PluginState& s)
    {
        char           greeting[sizeof(s.greeting)] = {};
        char           number[16]                   = {};
        const uint32_t greetingLen                  = s.host->GetSetting("greeting", greeting, sizeof(greeting));
        const uint32_t numberLen                    = s.host->GetSetting("number", number, sizeof(number));
        const uint32_t emptyLen                     = s.host->GetSetting("empty", nullptr, 0);
        const uint32_t bigLen                       = s.host->GetSetting("big", nullptr, 0);

        std::lock_guard<std::mutex> guard(s.settingsLock);
        s.greetingLen = greetingLen;
        s.number      = numberLen == WXL_HOST_SETTING_ABSENT ? 0xFFFFFFFFu : static_cast<uint32_t>(std::strtoul(number, nullptr, 10));
        s.emptyLen    = emptyLen;
        s.bigLen      = bigLen;
        std::memcpy(s.greeting, greeting, sizeof(s.greeting));
    }

    // ---- Messages and the first calls ---------------------------------------------------------------------------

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
        reply.oldVersionsNullOk  = s->oldVersionsNullOk;
        reply.chainReady         = s->files && s->files->IsChainReady() ? 1u : 0u;
        reply.chainReadyCalls    = s->chainReadyCalls.load(std::memory_order_acquire);
        reply.channelCreated     = s->channelCreated;
        reply.threadWakes        = s->threadWakes.load(std::memory_order_acquire);
        reply.echoValue          = s->echoValue.load(std::memory_order_acquire);
        s->host->CompleteCall(call, 0u, &reply, sizeof(reply));
    }

    // ---- Settings -----------------------------------------------------------------------------------------------

    void __cdecl OnSettings(void* user)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host) return;
        ReadSettings(*s);
        s->settingsUpdates.fetch_add(1u, std::memory_order_acq_rel);
    }

    void __cdecl OnSettingsQueryCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;
        SettingsReply reply{};
        reply.settingsUpdates = s->settingsUpdates.load(std::memory_order_acquire);
        reply.entryGreetingOk = s->entryGreetingOk;
        reply.missingAbsent   = s->host->GetSetting("no-such-key", nullptr, 0) == WXL_HOST_SETTING_ABSENT ? 1u : 0u;
        reply.truncLen        = s->host->GetSetting("greeting", reply.trunc, 4);
        {
            std::lock_guard<std::mutex> guard(s->settingsLock);
            reply.greetingLen = s->greetingLen;
            reply.number      = s->number;
            reply.emptyLen    = s->emptyLen;
            reply.bigLen      = s->bigLen;
            std::memcpy(reply.greeting, s->greeting, sizeof(reply.greeting));
        }
        s->host->CompleteCall(call, 0u, &reply, sizeof(reply));
    }

    // ---- Lifecycle ----------------------------------------------------------------------------------------------

    int __cdecl OnStart(void* user)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host) return 0;
        s->startedCount.fetch_add(1u, std::memory_order_acq_rel);
        s->scheduler = static_cast<const WXL_HostSchedulerApi*>(s->host->GetService(WXL_HOST_SVC_SCHEDULER, WXL_HOST_SCHEDULER_API_VERSION));
        s->files     = static_cast<const WXL_HostFilesApi*>(s->host->GetService(WXL_HOST_SVC_FILES, WXL_HOST_FILES_API_VERSION));
        s->hasScheduler = s->scheduler != nullptr ? 1u : 0u;
        s->hasFiles     = s->files != nullptr ? 1u : 0u;
        const bool oldGone = s->host->GetService(WXL_HOST_SVC_SCHEDULER, 1u) == nullptr && s->host->GetService(WXL_HOST_SVC_FILES, 1u) == nullptr;
        s->oldVersionsNullOk = oldGone ? 1u : 0u;

        s->host->PublishService("test.sample.service", 1u, &s->svc);
        const auto* resolved  = static_cast<const SampleService*>(s->host->GetService("test.sample.service", 1u));
        s->serviceRoundTripOk = (resolved && resolved->magic == kServiceMagic) ? 1u : 0u;
        s->badVersionNullOk   = s->host->GetService("test.sample.service", 2u) == nullptr ? 1u : 0u;

        ReadSettings(*s);
        if (s->files) s->files->OnChainReady(&OnChainReady, s);

        // The channel with the x86 side: the magic and the ready signal, then a dedicated thread that answers values.
        s->channel.structSize = sizeof(s->channel);
        if (!s->host->OpenSharedChannel(kChannel, kChannelBytes, &s->channel)) return 0;
        s->channelCreated        = s->channel.created;
        Ring(*s)[kRingMagicWord] = kRingMagic;
        if (s->scheduler)
        {
            WXL_HostThreadDesc desc{};
            desc.structSize  = sizeof(desc);
            desc.name        = "sample-worker";
            desc.Run         = &WorkerMain;
            desc.RequestStop = &WorkerWake;
            desc.user        = s;
            s->worker        = s->scheduler->StartThread(&desc);
            if (!s->worker) return 0;
        }
        SetEvent(static_cast<HANDLE>(s->channel.eventForX86));

        if (!s->host->RegisterMessage(kMsgPing, &OnPingMessage, s)) return 0;
        if (!s->host->RegisterCall(kCallLeaseEcho, &OnLeaseEchoCall, s)) return 0;
        if (!s->host->RegisterCall(kCallQueryState, &OnQueryStateCall, s)) return 0;
        if (!s->host->RegisterCall(kCallFilesCheck, &OnFilesCheckCall, s)) return 0;
        if (!s->host->RegisterCall(kCallSchedulerCheck, &OnSchedulerCheckCall, s)) return 0;
        if (!s->host->RegisterCall(kCallSettingsQuery, &OnSettingsQueryCall, s)) return 0;
        if (!s->host->RegisterCall(kCallStampQuery, &OnStampQueryCall, s)) return 0;
        s->host->Log(WXL_HOST_LOG_INFO, kPluginName, "started cleanly");
        return 1;
    }

    void __cdecl OnStop(void* user)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host) return;
        // The host joins the dedicated threads before this runs: the stop mark tells the other side it did.
        if (s->channel.base)
        {
            Ring(*s)[kRingStopWord] = s->workerExited.load(std::memory_order_acquire) ? kStopJoined : kStopNotJoined;
            s->host->CloseSharedChannel(&s->channel);
        }
        s->host->Log(WXL_HOST_LOG_INFO, kPluginName, "stopped cleanly");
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
    g_state.host = host;
    // Settings are readable from the entry point on.
    g_state.entryGreetingOk = host->GetSetting("greeting", nullptr, 0) != WXL_HOST_SETTING_ABSENT ? 1u : 0u;
    outDesc->name            = kPluginName;
    outDesc->order           = 250u;
    outDesc->user            = &g_state;
    outDesc->OnStart         = &OnStart;
    outDesc->OnStop          = &OnStop;
    outDesc->OnFrameEnd      = &OnFrameEnd;
    outDesc->protocolVersion = kProtocolVersion;
    outDesc->OnSettings      = &OnSettings;
    return 1;
}
