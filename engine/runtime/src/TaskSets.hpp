// The engine's task-set table: the task-set entries of WXL_HostSchedulerApi (HostPluginApi.h) over the engine's task scheduler.
// The engine's libraries and the plugins submit work through this table alone, so no type of the scheduler crosses a
// library interface: a task set is a function pointer, a user pointer and a size.
//
// The calling thread of Submit and Wait is registered with the scheduler on first use (a slot among the external threads
// the scheduler was started with), and deregistered when the thread ends. A thread that is registered already (the frame
// thread, an I/O thread, a thread registered through Scheduler::RegisterCurrentThread) keeps its registration.
//
// The thread entries (StartThread, ShouldStop, StopThread) of the table are null: the plugin host owns dedicated threads
// and fills them in its own copy of the table.

#pragma once

#include "wxl/HostPluginApi.h"

#include <TaskScheduler.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_set>

namespace wxl::host::runtime
{
    class TaskSet;

    class TaskSets
    {
    public:
        /// `tasks` is the engine's scheduler; it must outlive the object.
        explicit TaskSets(enki::TaskScheduler& tasks);
        ~TaskSets();
        TaskSets(const TaskSets&)            = delete;
        TaskSets& operator=(const TaskSets&) = delete;

        /// The table: valid as long as the object lives. Its entries work between Open and Close (one TaskSets is open at
        /// a time: a table entry carries no instance); outside, Submit returns null and the counts are 0.
        const WXL_HostSchedulerApi* Table() const { return &m_table; }

        /// Starts serving the table. Called once the scheduler runs.
        void Open();

        /// Waits for the sets still pending and releases them, then refuses new sets and stops registering calling
        /// threads. Called before the scheduler stops, when no thread submits any more.
        void Close();

        /// Waits for the pending sets whose body satisfies `owns` and releases them. For the owner of a body that is
        /// going away (a plugin whose module unloads); the other sets are left to their submitters.
        void Drain(const std::function<bool(WXL_HostTaskFn)>& owns);

    private:
        static uint32_t __cdecl         GetWorkerCount();
        static uint32_t __cdecl         GetThreadCount();
        static WXL_HostTaskSet* __cdecl Submit(WXL_HostTaskFn fn, void* user, uint32_t setSize, uint32_t minRange);
        static int __cdecl              IsComplete(const WXL_HostTaskSet* set);
        static void __cdecl             Wait(WXL_HostTaskSet* set);

        /// True when the calling thread may use the scheduler (registering it when needed).
        bool EnsureRegistered();

        enki::TaskScheduler&         m_tasks;
        WXL_HostSchedulerApi         m_table{};
        std::mutex                   m_lock;
        std::unordered_set<TaskSet*> m_sets;
        bool                         m_stopping = true;
    };
}
