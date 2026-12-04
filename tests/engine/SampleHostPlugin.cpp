// SPDX-License-Identifier: GPL-3.0-or-later
// Sample x64 host plugin DLL compiled solely against the public C ABI (wxl/HostPluginApi.h), version 2: messages, calls,
// leases, the files, scheduler and settings, dedicated threads and a shared channel with its x86 side (the test).

#include "SamplePluginProtocol.hpp"
#include "wxl/HostPluginApi.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace
{
    using namespace sample;

    struct SampleService
    {
        uint32_t magic;
    };

    struct PluginState
    {
        const WXL_HostApi*          host      = nullptr;
        const WXL_HostFilesApi*     files     = nullptr;
        const WXL_HostSchedulerApi* scheduler = nullptr;
        SampleService               svc{ kServiceMagic };
        std::atomic<uint32_t>       startedCount{ 0 };
        std::atomic<uint32_t>       lastFrame{ 0 };
        std::atomic<uint32_t>       chainReadyCalls{ 0 };
        std::atomic<uint32_t>       lateChainReadyCalls{ 0 };
        std::atomic<uint32_t>       settingsUpdates{ 0 };
        std::atomic<uint32_t>       threadWakes{ 0 };
        std::atomic<uint32_t>       echoValue{ 0 };
        std::atomic<bool>           workerExited{ false };
        uint32_t                    hasScheduler       = 0;
        uint32_t                    hasFiles           = 0;
        uint32_t                    serviceRoundTripOk = 0;
        uint32_t                    badVersionNullOk   = 0;
        uint32_t                    oldVersionsNullOk  = 0;
        uint32_t                    channelCreated     = 0;
        uint32_t                    entryGreetingOk    = 0;
        WXL_HostSharedChannel       channel{};
        WXL_HostThread*             worker = nullptr;

        // What the settings said at the last change, read under the lock: OnSettings runs on another thread than the calls.
        std::mutex settingsLock;
        uint32_t   greetingLen = 0;
        uint32_t   number      = 0;
        uint32_t   emptyLen    = 0;
        uint32_t   bigLen      = 0;
        char       greeting[64]{};
    };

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

    volatile uint32_t* Ring(PluginState& s)
    {
        return static_cast<volatile uint32_t*>(s.channel.base);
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

    // ---- Files --------------------------------------------------------------------------------------------------

    void __cdecl OnChainReady(void* user)
    {
        static_cast<PluginState*>(user)->chainReadyCalls.fetch_add(1u, std::memory_order_acq_rel);
    }

    void __cdecl OnLateChainReady(void* user)
    {
        static_cast<PluginState*>(user)->lateChainReadyCalls.fetch_add(1u, std::memory_order_acq_rel);
    }

    struct ListSink
    {
        uint32_t count     = 0;
        uint32_t stopAfter = 0;
        char     first[128]{};
    };

    int __cdecl OnListed(void* user, const char* path)
    {
        auto* sink = static_cast<ListSink*>(user);
        if (sink->count == 0) std::strncpy(sink->first, path, sizeof(sink->first) - 1);
        ++sink->count;
        return sink->stopAfter && sink->count >= sink->stopAfter ? 1 : 0;
    }

    bool PatternOk(const uint8_t* data, uint32_t offset, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
            if (data[i] != FixtureByte(offset + i)) return false;
        return true;
    }

    uint32_t ListCount(const WXL_HostFilesApi& files, const char* prefix, const char* extension, uint32_t stopAfter, ListSink* out)
    {
        ListSink sink;
        sink.stopAfter   = stopAfter;
        const uint32_t n = files.List(prefix, extension, &OnListed, &sink);
        if (out) *out = sink;
        return n;
    }

    void __cdecl OnFilesCheckCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;
        if (!s->files)
        {
            s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        const WXL_HostFilesApi& f = *s->files;
        FilesReply              r{};
        r.chainReady = f.IsChainReady() ? 1u : 0u;

        // A callback registered once the chain is ready runs before the registration returns.
        const uint32_t lateBefore = s->lateChainReadyCalls.load(std::memory_order_acquire);
        r.lateRegistered          = f.OnChainReady(&OnLateChainReady, s) ? 1u : 0u;
        r.lateCalledAtOnce        = s->lateChainReadyCalls.load(std::memory_order_acquire) - lateBefore;

        uint8_t  buf[512] = {};
        uint32_t got      = 0;
        uint64_t size     = 0;
        r.sizeOk              = f.GetFileSize(kFixtureA, &size) && size == kFixtureASize ? 1u : 0u;
        r.fullReadOk          = f.ReadFile(kFixtureA, buf, sizeof(buf), &got) && got == kFixtureASize && PatternOk(buf, 0, got) ? 1u : 0u;
        got                   = 0;
        r.tooSmallReportsSize = !f.ReadFile(kFixtureA, buf, 100, &got) && got == kFixtureASize ? 1u : 0u;

        std::memset(buf, 0, sizeof(buf));
        got                 = 0;
        r.rangeOk           = f.ReadRange(kFixtureA, 100, buf, 50, &got) && got == 50 && PatternOk(buf, 100, 50) ? 1u : 0u;
        got                 = 0;
        const int clamped   = f.ReadRange(kFixtureA, 290, buf, 50, &got);
        r.rangeClampedBytes = clamped && PatternOk(buf, 290, got) ? got : 0xFFFFFFFFu;
        got                 = 99;
        r.rangeAtEndOk      = f.ReadRange(kFixtureA, kFixtureASize, buf, 10, &got) && got == 0 ? 1u : 0u;
        r.rangePastEndFails = !f.ReadRange(kFixtureA, kFixtureASize + 1, buf, 10, &got) ? 1u : 0u;
        r.missingFails      = !f.ReadRange(kFixtureMissing, 0, buf, 10, &got) ? 1u : 0u;

        char              path[WXL_HOST_FILES_PATH_BYTES] = {};
        WXL_HostFileStamp stamp{};
        r.looseOk = f.GetLoose(kFixtureA, path, sizeof(path), &stamp) && path[0] != '\0' && std::strstr(path, "wxltest_a.bls") &&
                            stamp.size == kFixtureASize && stamp.writeTime != 0
                        ? 1u
                        : 0u;
        WXL_HostFileStamp onlyStamp{};
        r.looseStampOnlyOk   = f.GetLoose(kFixtureA, nullptr, 0, &onlyStamp) && onlyStamp.size == kFixtureASize ? 1u : 0u;
        r.looseTooSmallFails = !f.GetLoose(kFixtureA, path, 4, nullptr) ? 1u : 0u;
        r.looseMissingFails  = !f.GetLoose(kFixtureMissing, path, sizeof(path), nullptr) ? 1u : 0u;

        ListSink first;
        r.listCount       = ListCount(f, "shaders\\", ".bls", 0, &first);
        r.listFirstOk     = std::strcmp(first.first, kFixtureAListed) == 0 ? 1u : 0u;
        r.listNoDotCount  = ListCount(f, "Shaders/", "BLS", 0, nullptr);
        r.listPrefixCount = ListCount(f, "shaders\\pixel", nullptr, 0, nullptr);
        r.listStopCount   = ListCount(f, "shaders\\", ".bls", 1, nullptr);
        r.listNoneCount   = ListCount(f, "shaders\\", ".nope", 0, nullptr);
        r.listNullFails   = f.List("shaders\\", ".bls", nullptr, nullptr) == WXL_HOST_FILES_LIST_FAILED ? 1u : 0u;
        s->host->CompleteCall(call, 0u, &r, sizeof(r));
    }

    void __cdecl OnStampQueryCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call || !s->files)
        {
            if (s && s->host && call) s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        StampReply        reply{};
        WXL_HostFileStamp stamp{};
        reply.ok        = s->files->GetLoose(kFixtureB, nullptr, 0, &stamp) ? 1u : 0u;
        reply.size      = stamp.size;
        reply.writeTime = stamp.writeTime;
        s->host->CompleteCall(call, 0u, &reply, sizeof(reply));
    }

    // ---- Scheduler and threads ----------------------------------------------------------------------------------

    struct TaskContext
    {
        std::atomic<uint32_t> items{ 0 };
        std::atomic<uint32_t> badIndex{ 0 };
        uint32_t              threadCount = 0;
    };

    void __cdecl TaskBody(void* user, uint32_t start, uint32_t end, uint32_t threadIndex)
    {
        auto* ctx = static_cast<TaskContext*>(user);
        if (threadIndex >= ctx->threadCount) ctx->badIndex.fetch_add(1u, std::memory_order_relaxed);
        ctx->items.fetch_add(end - start, std::memory_order_relaxed);
    }

    /// A short dedicated thread the scheduler check starts and stops: it submits a task set itself, then loops until asked.
    struct TempThread
    {
        const WXL_HostSchedulerApi* scheduler = nullptr;
        TaskContext                 tasks;
        std::atomic<bool>           started{ false };
        std::atomic<bool>           exited{ false };
        std::atomic<bool>           woken{ false };
        std::atomic<bool>           submitOk{ false };
    };

    void __cdecl TempMain(void* user, WXL_HostThread* self)
    {
        auto* t = static_cast<TempThread*>(user);
        if (WXL_HostTaskSet* set = t->scheduler->Submit(&TaskBody, &t->tasks, 1000u, 1u))
        {
            t->scheduler->Wait(set);
            t->submitOk.store(t->tasks.items.load() == 1000u && t->tasks.badIndex.load() == 0u);
        }
        t->started.store(true, std::memory_order_release);
        while (!t->scheduler->ShouldStop(self)) Sleep(1);
        t->exited.store(true, std::memory_order_release);
    }

    void __cdecl TempWake(void* user)
    {
        static_cast<TempThread*>(user)->woken.store(true, std::memory_order_release);
    }

    void __cdecl WorkerMain(void* user, WXL_HostThread* self)
    {
        auto* s = static_cast<PluginState*>(user);
        while (!s->scheduler->ShouldStop(self))
        {
            WaitForSingleObject(static_cast<HANDLE>(s->channel.eventForX64), INFINITE);
            if (s->scheduler->ShouldStop(self)) break;
            volatile uint32_t* ring  = Ring(*s);
            const uint32_t     value = ring[kRingValueWord];
            s->echoValue.store(value, std::memory_order_release);
            ring[kRingEchoWord] = ~value;
            s->threadWakes.fetch_add(1u, std::memory_order_acq_rel);
            SetEvent(static_cast<HANDLE>(s->channel.eventForX86));
        }
        s->workerExited.store(true, std::memory_order_release);
    }

    void __cdecl WorkerWake(void* user)
    {
        SetEvent(static_cast<HANDLE>(static_cast<PluginState*>(user)->channel.eventForX64));
    }

    void __cdecl OnSchedulerCheckCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;
        if (!s->scheduler)
        {
            s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        const WXL_HostSchedulerApi& sched = *s->scheduler;
        SchedulerReply              r{};
        r.workers     = sched.GetWorkerCount();
        r.threadCount = sched.GetThreadCount();

        TaskContext tasks;
        tasks.threadCount = r.threadCount;
        if (WXL_HostTaskSet* set = sched.Submit(&TaskBody, &tasks, 100000u, 64u))
        {
            sched.Wait(set);
            r.submitOk  = 1u;
            r.itemsDone = tasks.items.load();
            r.badIndex  = tasks.badIndex.load();
        }
        r.zeroSizeNull = sched.Submit(&TaskBody, &tasks, 0u, 1u) == nullptr ? 1u : 0u;
        r.nullFnNull   = sched.Submit(nullptr, &tasks, 10u, 1u) == nullptr ? 1u : 0u;

        TaskContext small;
        small.threadCount = r.threadCount;
        if (WXL_HostTaskSet* set = sched.Submit(&TaskBody, &small, 1u, 1u))
        {
            for (int i = 0; i < 2000 && !sched.IsComplete(set); ++i) Sleep(1);
            r.pollOk = sched.IsComplete(set) ? 1u : 0u;
            sched.Wait(set);
        }

        // The worker thread of OnStart lives: its name is taken. A second thread starts, submits, and is stopped here.
        WXL_HostThreadDesc desc{};
        desc.structSize = sizeof(desc);
        desc.name       = "sample-worker";
        desc.Run        = &WorkerMain;
        desc.user       = s;
        r.duplicateRefused = sched.StartThread(&desc) == nullptr ? 1u : 0u;

        TempThread temp;
        temp.scheduler         = s->scheduler;
        temp.tasks.threadCount = r.threadCount;
        desc.name              = "sample-temp";
        desc.Run               = &TempMain;
        desc.RequestStop       = &TempWake;
        desc.user              = &temp;
        if (WXL_HostThread* thread = sched.StartThread(&desc))
        {
            for (int i = 0; i < 2000 && !temp.started.load(std::memory_order_acquire); ++i) Sleep(1);
            sched.StopThread(thread);
            r.explicitStopOk = temp.exited.load(std::memory_order_acquire) ? 1u : 0u;
            r.wakeCalled     = temp.woken.load(std::memory_order_acquire) ? 1u : 0u;
            r.threadSubmitOk = temp.submitOk.load(std::memory_order_acquire) ? 1u : 0u;
        }
        s->host->CompleteCall(call, 0u, &r, sizeof(r));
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
