// SPDX-License-Identifier: GPL-3.0-or-later
// The scheduler service of the plugin host (WXL_HOST_SVC_SCHEDULER, version 2): the host's job scheduler for x64 plugins
// through a C table, and the dedicated threads the host creates, owns and joins for them. No C++ type of the scheduler
// crosses the plugin boundary: a task set is a function pointer, a user pointer and a size.
//
// The task-set entries of the table are the engine's own (runtime::Scheduler::Table): the plugins and the engine's
// libraries share one task-set table. The calling thread of Submit and Wait is registered with the scheduler on first
// use (a slot among PluginHost::kTaskThreads), and deregistered when it ends. This service adds the thread entries: a
// dedicated thread is owned by the plugin whose module holds its body, found from the body's address, since a service
// table carries no caller identity.

#pragma once

#include "wxl/HostPluginApi.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace wxl::host::runtime
{
    class Scheduler;
}

namespace wxl::host::gateway::plugins
{
    class DedicatedThread;

    class SchedulerService
    {
    public:
        /// `scheduler` is the engine's scheduler, started; it must outlive the service. The table takes its task-set
        /// entries from the scheduler's table.
        explicit SchedulerService(runtime::Scheduler& scheduler);
        ~SchedulerService();
        SchedulerService(const SchedulerService&)            = delete;
        SchedulerService& operator=(const SchedulerService&) = delete;

        /// The table published under WXL_HOST_SVC_SCHEDULER.
        const WXL_HostSchedulerApi* Table() const { return &m_table; }

        /// Asks every dedicated thread whose body lives in `module` to stop and joins them, last started first. Called
        /// before the plugin's OnStop, and again after it for the threads OnStop itself started; also when a load fails.
        void StopThreadsOf(void* module);

        /// Waits for the task sets whose body lives in one of `modules` (the sets plugins left pending) and releases
        /// them, then refuses new dedicated threads. Called once the plugins stopped, before their modules are unloaded.
        void Drain(const std::vector<void*>& modules);

        /// Joins the dedicated threads still running (before the scheduler itself stops).
        void Shutdown();

    private:
        static WXL_HostThread* __cdecl StartThread(const WXL_HostThreadDesc* desc);
        static int __cdecl             ShouldStop(const WXL_HostThread* thread);
        static void __cdecl            StopThread(WXL_HostThread* thread);

        runtime::Scheduler&                           m_scheduler;
        WXL_HostSchedulerApi                          m_table{};
        std::mutex                                    m_lock;
        std::vector<std::unique_ptr<DedicatedThread>> m_threads;
        bool                                          m_stopping = false;
    };
}
