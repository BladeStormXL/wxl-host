// SPDX-License-Identifier: GPL-3.0-or-later
// The internals of the sample x64 host plugin, shared by its three parts: the messages, settings and lifecycle with the
// entry point (SampleHostPlugin.cpp), the files checks (SamplePluginFiles.cpp) and the scheduler and threads checks
// (SamplePluginScheduler.cpp). The plugin's state and the functions one part hands to the host for another.

#pragma once

#include "SamplePluginProtocol.hpp"
#include "wxl/HostPluginApi.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace sample::detail
{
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

    volatile uint32_t* Ring(PluginState& s);

    // Files (SamplePluginFiles.cpp).
    void __cdecl OnChainReady(void* user);
    void __cdecl OnFilesCheckCall(void* user, const WXL_HostCallContext* call);
    void __cdecl OnStampQueryCall(void* user, const WXL_HostCallContext* call);

    // Scheduler and threads (SamplePluginScheduler.cpp).
    void __cdecl WorkerMain(void* user, WXL_HostThread* self);
    void __cdecl WorkerWake(void* user);
    void __cdecl OnSchedulerCheckCall(void* user, const WXL_HostCallContext* call);
}
