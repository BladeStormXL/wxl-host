// SPDX-License-Identifier: GPL-3.0-or-later
// The sample x64 host plugin's scheduler and threads checks (SampleHostPluginInternal.hpp): task sets, a short
// dedicated thread started and stopped by the check, and the worker thread that answers the x86 side's values.

#include "SampleHostPluginInternal.hpp"
#include "SamplePluginProtocol.hpp"
#include "wxl/HostPluginApi.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace
{
    using namespace sample;
    using namespace sample::detail;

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
}

namespace sample::detail
{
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
}
