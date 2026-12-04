// The engine's job scheduler (Scheduler.hpp).

#include "wxl/host/runtime/Scheduler.hpp"

#include "TaskSets.hpp"

#include <algorithm>
#include <string>

namespace wxl::host::runtime
{
    Scheduler::Scheduler() : m_sets(std::make_unique<TaskSets>(m_tasks)) {}

    Scheduler::~Scheduler()
    {
        Stop();
    }

    const WXL_HostSchedulerApi* Scheduler::Table() const
    {
        return m_sets->Table();
    }

    void Scheduler::DrainTaskSets(const std::function<bool(WXL_HostTaskFn)>& owns)
    {
        m_sets->Drain(owns);
    }

    void Scheduler::Start(const ThreadPlan& plan, const IoPlan& io, uint32_t externalThreads)
    {
        if (m_started) return;
        m_plan         = io;
        m_plan.latency = std::max(1u, io.latency);
        enki::TaskSchedulerConfig config;
        config.numTaskThreadsToCreate = plan.workers;
        config.numExternalTaskThreads = m_plan.latency + m_plan.bulk + externalThreads;
        m_tasks.Initialize(config);
        m_sets->Open();
        m_workers  = plan.workers;
        m_stopping = false;
        m_started  = true;
        for (uint32_t i = 0; i < m_plan.latency; ++i) m_io.emplace_back([this, i] { IoLoop(IoLane::Latency, i); });
        for (uint32_t i = 0; i < m_plan.bulk; ++i) m_io.emplace_back([this, i] { IoLoop(IoLane::Bulk, i); });
    }

    void Scheduler::Stop()
    {
        if (!m_started) return;
        AcquireSRWLockExclusive(&m_lock);
        m_stopping = true;
        ReleaseSRWLockExclusive(&m_lock);
        for (Lane& lane : m_lanes) WakeAllConditionVariable(&lane.ready);
        for (std::thread& t : m_io)
            if (t.joinable()) t.join();
        m_io.clear();
        m_sets->Close();
        m_tasks.WaitforAllAndShutdown();
        m_started = false;
    }

    uint64_t Scheduler::SubmitIo(IoLane lane, std::function<void()> job, uint64_t bytes)
    {
        if (m_plan.bulk == 0) lane = IoLane::Latency;  // one lane only (the plan of a slow disk, or forced)
        AcquireSRWLockExclusive(&m_lock);
        Lane&          own   = m_lanes[static_cast<uint32_t>(lane)];
        const uint64_t ahead = own.bytes;
        own.queue.push_back(Item{ std::move(job), bytes });
        own.bytes += bytes;
        own.peak = std::max<uint32_t>(own.peak, static_cast<uint32_t>(own.queue.size()));
        // A latency job wakes a latency thread, or else an idle bulk thread (bulk threads help the latency lane
        // when theirs is empty); a bulk job wakes a bulk thread only.
        Lane&               bulk = m_lanes[static_cast<uint32_t>(IoLane::Bulk)];
        CONDITION_VARIABLE* wake = &own.ready;
        if (lane == IoLane::Latency && own.idle == 0 && bulk.idle > 0) wake = &bulk.ready;
        ReleaseSRWLockExclusive(&m_lock);
        WakeConditionVariable(wake);
        return ahead;
    }

    uint64_t Scheduler::QueuedBytes(IoLane lane)
    {
        if (m_plan.bulk == 0) lane = IoLane::Latency;
        AcquireSRWLockShared(&m_lock);
        const uint64_t bytes = m_lanes[static_cast<uint32_t>(lane)].bytes;
        ReleaseSRWLockShared(&m_lock);
        return bytes;
    }

    Scheduler::LaneDepth Scheduler::TakeDepth(IoLane lane)
    {
        AcquireSRWLockExclusive(&m_lock);
        Lane&     own = m_lanes[static_cast<uint32_t>(lane)];
        LaneDepth depth{ static_cast<uint32_t>(own.queue.size()), own.peak };
        own.peak = depth.now;
        ReleaseSRWLockExclusive(&m_lock);
        return depth;
    }

    bool Scheduler::TakeLocked(IoLane own, Item& item)
    {
        Lane* order[2] = { &m_lanes[static_cast<uint32_t>(own)], nullptr };
        if (own == IoLane::Bulk) order[1] = &m_lanes[static_cast<uint32_t>(IoLane::Latency)];
        for (Lane* lane : order)
        {
            if (!lane || lane->queue.empty()) continue;
            item = std::move(lane->queue.front());
            lane->queue.pop_front();
            lane->bytes -= item.bytes;
            return true;
        }
        return false;
    }

    void Scheduler::IoLoop(IoLane own, uint32_t index)
    {
        const wchar_t* name = own == IoLane::Latency ? L"wxl-host-io-latency-" : L"wxl-host-io-bulk-";
        SetThreadDescription(GetCurrentThread(), (name + std::to_wstring(index)).c_str());
        m_tasks.RegisterExternalTaskThread();
        Lane& mine = m_lanes[static_cast<uint32_t>(own)];
        for (;;)
        {
            Item item;
            AcquireSRWLockExclusive(&m_lock);
            bool got = TakeLocked(own, item);
            while (!got && !m_stopping)
            {
                ++mine.idle;
                SleepConditionVariableSRW(&mine.ready, &m_lock, INFINITE, 0);
                --mine.idle;
                got = TakeLocked(own, item);
            }
            ReleaseSRWLockExclusive(&m_lock);
            if (!got) break;  // stopping, and nothing left
            item.job();
        }
        m_tasks.DeRegisterExternalTaskThread();
    }
}
