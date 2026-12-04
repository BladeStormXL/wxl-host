// The engine's task-set table (TaskSets.hpp).

#include "TaskSets.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

namespace wxl::host::runtime
{
    /// A task set: the scheduler's range splitting over a function of the caller.
    class TaskSet final : public enki::ITaskSet
    {
    public:
        TaskSet(WXL_HostTaskFn fn, void* user, uint32_t setSize, uint32_t minRange)
            : enki::ITaskSet(setSize, minRange), m_fn(fn), m_user(user)
        {
        }

        WXL_HostTaskFn Body() const { return m_fn; }

        void ExecuteRange(enki::TaskSetPartition range, uint32_t threadNum) override { m_fn(m_user, range.start, range.end, threadNum); }

    private:
        WXL_HostTaskFn m_fn;
        void*          m_user;
    };

    namespace
    {
        /// The open object behind the C table (one engine per process).
        std::atomic<TaskSets*> g_active{ nullptr };

        /// False once the scheduler is going away: a thread that ends then leaves its registration alone.
        std::atomic<bool> g_registrationsLive{ false };

        /// Deregisters a thread that EnsureRegistered registered, when the thread ends.
        struct ThreadRegistration
        {
            enki::TaskScheduler* scheduler = nullptr;

            ~ThreadRegistration()
            {
                if (scheduler && g_registrationsLive.load(std::memory_order_acquire)) scheduler->DeRegisterExternalTaskThread();
            }
        };

        void WaitUntilComplete(enki::TaskScheduler& tasks, bool registered, TaskSet& set)
        {
            if (set.GetIsComplete()) return;
            if (registered)
            {
                tasks.WaitforTask(&set);
                return;
            }
            while (!set.GetIsComplete()) Sleep(1);
        }
    }

    TaskSets::TaskSets(enki::TaskScheduler& tasks) : m_tasks(tasks)
    {
        m_table.structSize     = sizeof(m_table);
        m_table.apiVersion     = WXL_HOST_SCHEDULER_API_VERSION;
        m_table.GetWorkerCount = &TaskSets::GetWorkerCount;
        m_table.GetThreadCount = &TaskSets::GetThreadCount;
        m_table.Submit         = &TaskSets::Submit;
        m_table.IsComplete     = &TaskSets::IsComplete;
        m_table.Wait           = &TaskSets::Wait;
    }

    TaskSets::~TaskSets()
    {
        Close();
    }

    void TaskSets::Open()
    {
        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_stopping = false;
        }
        g_registrationsLive.store(true, std::memory_order_release);
        g_active.store(this, std::memory_order_release);
    }

    void TaskSets::Close()
    {
        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_stopping = true;
        }
        Drain([](WXL_HostTaskFn) { return true; });
        TaskSets* self = this;
        if (g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel))
            g_registrationsLive.store(false, std::memory_order_release);
    }

    void TaskSets::Drain(const std::function<bool(WXL_HostTaskFn)>& owns)
    {
        std::vector<TaskSet*> pending;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            for (auto it = m_sets.begin(); it != m_sets.end();)
            {
                if (owns((*it)->Body()))
                {
                    pending.push_back(*it);
                    it = m_sets.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
        if (pending.empty()) return;
        const bool registered = EnsureRegistered();
        for (TaskSet* set : pending)
        {
            WaitUntilComplete(m_tasks, registered, *set);
            delete set;
        }
    }

    bool TaskSets::EnsureRegistered()
    {
        if (m_tasks.GetThreadNum() != enki::NO_THREAD_NUM) return true;
        if (!g_registrationsLive.load(std::memory_order_acquire)) return false;
        thread_local ThreadRegistration registration;
        if (!m_tasks.RegisterExternalTaskThread()) return false;
        registration.scheduler = &m_tasks;
        return true;
    }

    uint32_t __cdecl TaskSets::GetWorkerCount()
    {
        const TaskSets* self = g_active.load(std::memory_order_acquire);
        return self ? self->m_tasks.GetConfig().numTaskThreadsToCreate : 0u;
    }

    uint32_t __cdecl TaskSets::GetThreadCount()
    {
        const TaskSets* self = g_active.load(std::memory_order_acquire);
        return self ? self->m_tasks.GetNumTaskThreads() + 1u : 0u;
    }

    WXL_HostTaskSet* __cdecl TaskSets::Submit(WXL_HostTaskFn fn, void* user, uint32_t setSize, uint32_t minRange)
    {
        TaskSets* self = g_active.load(std::memory_order_acquire);
        if (!self || !fn || setSize == 0) return nullptr;
        auto set = std::make_unique<TaskSet>(fn, user, setSize, std::max(1u, minRange));
        {
            std::lock_guard<std::mutex> guard(self->m_lock);
            if (self->m_stopping) return nullptr;
            self->m_sets.insert(set.get());
        }
        TaskSet* raw = set.release();
        if (self->EnsureRegistered())
            self->m_tasks.AddTaskSetToPipe(raw);
        else
            fn(user, 0u, setSize, self->m_tasks.GetNumTaskThreads());  // no free slot: the whole set runs here
        return reinterpret_cast<WXL_HostTaskSet*>(raw);
    }

    int __cdecl TaskSets::IsComplete(const WXL_HostTaskSet* set)
    {
        return set && reinterpret_cast<const TaskSet*>(set)->GetIsComplete() ? 1 : 0;
    }

    void __cdecl TaskSets::Wait(WXL_HostTaskSet* handle)
    {
        TaskSets* self = g_active.load(std::memory_order_acquire);
        auto*     set  = reinterpret_cast<TaskSet*>(handle);
        if (!self || !set) return;
        {
            std::lock_guard<std::mutex> guard(self->m_lock);
            if (!self->m_sets.contains(set)) return;
        }
        WaitUntilComplete(self->m_tasks, self->EnsureRegistered(), *set);
        {
            std::lock_guard<std::mutex> guard(self->m_lock);
            if (self->m_sets.erase(set) == 0) return;
        }
        delete set;
    }
}
