// The engine's job scheduler: enkiTS for the CPU jobs (W workers from the thread plan, three priorities), and
// two queues served by I/O threads for blocking work (file reads).
// See wxl_docs: host/architecture/threading.md#engine-threads and host/architecture/threading.md#scheduler-and-priorities.
//
// Why not enkiTS pinned tasks for the I/O threads: a pinned task must
// outlive its run and be added from a thread enkiTS knows, so each blocking read would need an owned task
// object; a plain queue takes a closure from any thread (the request thread, a worker) and a read is long
// (tens of microseconds to milliseconds), so one lock per item costs nothing measurable. The I/O threads are
// still registered with enkiTS: a read may spawn CPU jobs (decompression).
//
// The two lanes (Storage.hpp IoPlan): a latency thread serves the latency lane only, so a small request
// never waits behind a large read; a bulk thread serves the bulk lane, and the latency lane when its own is empty.

#pragma once

#include "wxl/HostPluginApi.h"
#include "wxl/host/runtime/Storage.hpp"
#include "wxl/host/runtime/Topology.hpp"

#include <windows.h>

#include <TaskScheduler.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace wxl::host::runtime
{
    enum class IoLane : uint8_t
    {
        Latency = 0,
        Bulk    = 1,
    };

    class TaskSets;

    class Scheduler
    {
    public:
        Scheduler();
        Scheduler(const Scheduler&)            = delete;
        Scheduler& operator=(const Scheduler&) = delete;
        ~Scheduler();

        /// Starts W workers and the I/O threads of `io`. The calling thread becomes enkiTS thread 0 (the frame
        /// thread). externalThreads: other engine threads that will call RegisterCurrentThread.
        void Start(const ThreadPlan& plan, const IoPlan& io, uint32_t externalThreads);
        void Stop();

        /// Lets a thread of ours (the request thread) add enkiTS tasks.
        bool RegisterCurrentThread() { return m_tasks.RegisterExternalTaskThread(); }
        void DeregisterCurrentThread() { m_tasks.DeRegisterExternalTaskThread(); }

        /// The engine's task-set table (HostPluginApi.h): the one way the engine's libraries and the plugins run
        /// parallel work. Valid as long as the scheduler lives; its entries work between Start and Stop (Submit returns
        /// null outside), and a thread that submits or waits is registered on first use. The thread entries are null.
        /// One scheduler serves its table at a time.
        const WXL_HostSchedulerApi* Table() const;

        /// Waits for the pending task sets whose body satisfies `owns` and releases them. For the owner of a body that
        /// is going away (a plugin whose module unloads); the sets of other submitters are left alone.
        void DrainTaskSets(const std::function<bool(WXL_HostTaskFn)>& owns);

        /// Runs `job` on an I/O thread of `lane`. Any thread. `bytes`: what the job reads, for the queue's measure.
        /// Returns the bytes already queued ahead of it in that lane.
        uint64_t SubmitIo(IoLane lane, std::function<void()> job, uint64_t bytes = 0);

        /// Bytes queued now in a lane (a measure: may change at once).
        uint64_t QueuedBytes(IoLane lane);

        uint32_t      Workers() const { return m_workers; }
        uint32_t      IoThreads() const { return static_cast<uint32_t>(m_io.size()); }
        const IoPlan& Io() const { return m_plan; }

        /// Jobs waiting now in a lane, and the deepest it got since the last call (for the periodic line).
        struct LaneDepth
        {
            uint32_t now = 0, peak = 0;
        };
        LaneDepth TakeDepth(IoLane lane);

    private:
        struct Item
        {
            std::function<void()> job;
            uint64_t              bytes = 0;
        };
        struct Lane
        {
            std::deque<Item>   queue;
            uint64_t           bytes = 0;  ///< queued bytes
            uint32_t           peak  = 0;
            uint32_t           idle  = 0;  ///< its threads asleep
            CONDITION_VARIABLE ready = CONDITION_VARIABLE_INIT;
        };

        void IoLoop(IoLane own, uint32_t index);
        bool TakeLocked(IoLane own, Item& item);

        enki::TaskScheduler       m_tasks;
        std::unique_ptr<TaskSets> m_sets;
        std::vector<std::thread>  m_io;
        Lane                      m_lanes[2];
        SRWLOCK                   m_lock     = SRWLOCK_INIT;
        bool                      m_stopping = false;
        bool                      m_started  = false;
        uint32_t                  m_workers  = 0;
        IoPlan                    m_plan;
    };
}
