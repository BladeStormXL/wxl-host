// SPDX-License-Identifier: GPL-3.0-or-later
// The scheduler service of the plugin host (WXL_HOST_SVC_SCHEDULER, version 2): the host's job scheduler for x64 plugins
// through a C table, and the dedicated threads the host creates, owns and joins for them. No C++ type of the scheduler
// crosses the plugin boundary: a task set is a function pointer, a user pointer and a size.
//
// The calling thread of Submit and Wait is registered with the scheduler on first use (a slot among
// PluginHost::kTaskThreads), and deregistered when it ends. A dedicated thread is owned by the plugin whose module
// holds its body, found from the body's address, since a service table carries no caller identity.

#pragma once

#include "wxl/HostPluginApi.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace enki
{
    class TaskScheduler;
}

namespace wxl::host::gateway::plugins
{
    class TaskSet;
    class DedicatedThread;

    class SchedulerService
    {
    public:
        /// `tasks` is the host's scheduler; it must outlive the service.
        explicit SchedulerService(enki::TaskScheduler* tasks);
        ~SchedulerService();
        SchedulerService(const SchedulerService&)            = delete;
        SchedulerService& operator=(const SchedulerService&) = delete;

        /// The table published under WXL_HOST_SVC_SCHEDULER.
        const WXL_HostSchedulerApi* Table() const { return &m_table; }

        /// Asks every dedicated thread whose body lives in `module` to stop and joins them, last started first. Called
        /// before the plugin's OnStop, and again after it for the threads OnStop itself started; also when a load fails.
        void StopThreadsOf(void* module);

        /// Waits for the task sets that plugins left pending and releases them, then refuses new work. Called once
        /// the plugins stopped, before their modules are unloaded.
        void Drain();

        /// Joins the dedicated threads still running and stops registering calling threads (before the scheduler
        /// itself stops).
        void Shutdown();

    private:
        static uint32_t __cdecl         GetWorkerCount();
        static uint32_t __cdecl         GetThreadCount();
        static WXL_HostTaskSet* __cdecl Submit(WXL_HostTaskFn fn, void* user, uint32_t setSize, uint32_t minRange);
        static int __cdecl              IsComplete(const WXL_HostTaskSet* set);
        static void __cdecl             Wait(WXL_HostTaskSet* set);
        static WXL_HostThread* __cdecl  StartThread(const WXL_HostThreadDesc* desc);
        static int __cdecl              ShouldStop(const WXL_HostThread* thread);
        static void __cdecl             StopThread(WXL_HostThread* thread);

        /// True when the calling thread may use the scheduler (registering it when needed).
        bool EnsureRegistered();

        enki::TaskScheduler*                          m_tasks;
        WXL_HostSchedulerApi                          m_table{};
        std::mutex                                    m_lock;
        std::unordered_set<TaskSet*>                  m_sets;
        std::vector<std::unique_ptr<DedicatedThread>> m_threads;
        bool                                          m_stopping = false;
    };
}
