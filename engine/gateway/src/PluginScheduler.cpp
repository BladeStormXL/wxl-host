// SPDX-License-Identifier: GPL-3.0-or-later
// The scheduler service of the plugin host (PluginScheduler.hpp).

#include "PluginScheduler.hpp"

#include "PluginText.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

namespace wxl::host::gateway::plugins
{
    /// A dedicated thread: the host's std::thread around the plugin's body.
    class DedicatedThread
    {
    public:
        DedicatedThread(std::string name, void* module, const WXL_HostThreadDesc& desc)
            : m_name(std::move(name)), m_module(module), m_run(desc.Run), m_wake(desc.RequestStop), m_user(desc.user)
        {
        }

        void Start()
        {
            m_thread = std::thread([this] {
                const std::wstring wide = Utf8ToWide(m_name.c_str());
                if (!wide.empty()) SetThreadDescription(GetCurrentThread(), wide.c_str());
                m_run(m_user, reinterpret_cast<WXL_HostThread*>(this));
            });
        }

        /// Sets the stop flag, calls the wake callback once, and joins unless called from the thread itself.
        void Stop()
        {
            m_stop.store(true, std::memory_order_release);
            std::call_once(m_wakeOnce, [this] {
                if (m_wake) m_wake(m_user);
            });
            if (m_thread.joinable() && m_thread.get_id() != std::this_thread::get_id()) m_thread.join();
        }

        bool               ShouldStop() const { return m_stop.load(std::memory_order_acquire); }
        bool               OnCurrentThread() const { return m_thread.get_id() == std::this_thread::get_id(); }
        const std::string& Name() const { return m_name; }
        void*              Module() const { return m_module; }

    private:
        std::string          m_name;
        void*                m_module;
        WXL_HostThreadFn     m_run;
        WXL_HostThreadWakeFn m_wake;
        void*                m_user;
        std::atomic<bool>    m_stop{ false };
        std::once_flag       m_wakeOnce;
        std::thread          m_thread;
    };

    namespace
    {
        /// The service behind the C table (one host per process).
        std::atomic<SchedulerService*> g_active{ nullptr };

        /// The module that holds an address (a plugin's thread body), or null.
        void* ModuleOf(const void* address)
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(address), &module))
                return nullptr;
            return module;
        }
    }

    SchedulerService::SchedulerService(runtime::Scheduler& scheduler) : m_scheduler(scheduler)
    {
        const WXL_HostSchedulerApi& tasks = *scheduler.Table();
        m_table.structSize                = sizeof(m_table);
        m_table.apiVersion                = WXL_HOST_SCHEDULER_API_VERSION;
        m_table.GetWorkerCount            = tasks.GetWorkerCount;
        m_table.GetThreadCount            = tasks.GetThreadCount;
        m_table.Submit                    = tasks.Submit;
        m_table.IsComplete                = tasks.IsComplete;
        m_table.Wait                      = tasks.Wait;
        m_table.StartThread               = &SchedulerService::StartThread;
        m_table.ShouldStop                = &SchedulerService::ShouldStop;
        m_table.StopThread                = &SchedulerService::StopThread;
        g_active.store(this, std::memory_order_release);
    }

    SchedulerService::~SchedulerService()
    {
        Shutdown();
        SchedulerService* self = this;
        g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
    }

    void SchedulerService::StopThreadsOf(void* module)
    {
        std::vector<std::unique_ptr<DedicatedThread>> stopping;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            for (auto it = m_threads.begin(); it != m_threads.end();)
            {
                if ((*it)->Module() == module)
                {
                    stopping.push_back(std::move(*it));
                    it = m_threads.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
        for (auto it = stopping.rbegin(); it != stopping.rend(); ++it) (*it)->Stop();
    }

    void SchedulerService::Drain(const std::vector<void*>& modules)
    {
        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_stopping = true;
        }
        m_scheduler.DrainTaskSets([&modules](WXL_HostTaskFn fn) {
            void* module = ModuleOf(reinterpret_cast<const void*>(fn));
            return module && std::find(modules.begin(), modules.end(), module) != modules.end();
        });
    }

    void SchedulerService::Shutdown()
    {
        std::vector<std::unique_ptr<DedicatedThread>> remaining;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_stopping = true;
            remaining.swap(m_threads);
        }
        for (auto it = remaining.rbegin(); it != remaining.rend(); ++it) (*it)->Stop();
    }

    WXL_HostThread* __cdecl SchedulerService::StartThread(const WXL_HostThreadDesc* desc)
    {
        SchedulerService* self = g_active.load(std::memory_order_acquire);
        if (!self || !desc || desc->structSize < sizeof(WXL_HostThreadDesc) || !desc->Run || !desc->name || !desc->name[0]) return nullptr;
        void* module = ModuleOf(reinterpret_cast<const void*>(desc->Run));
        auto  thread = std::make_unique<DedicatedThread>(desc->name, module, *desc);

        std::lock_guard<std::mutex> guard(self->m_lock);
        if (self->m_stopping) return nullptr;
        for (const auto& live : self->m_threads)
            if (live->Module() == module && live->Name() == thread->Name()) return nullptr;
        DedicatedThread* raw = thread.get();
        self->m_threads.push_back(std::move(thread));
        raw->Start();
        return reinterpret_cast<WXL_HostThread*>(raw);
    }

    int __cdecl SchedulerService::ShouldStop(const WXL_HostThread* thread)
    {
        return !thread || reinterpret_cast<const DedicatedThread*>(thread)->ShouldStop() ? 1 : 0;
    }

    void __cdecl SchedulerService::StopThread(WXL_HostThread* handle)
    {
        SchedulerService* self = g_active.load(std::memory_order_acquire);
        auto*             live = reinterpret_cast<DedicatedThread*>(handle);
        if (!self || !live) return;
        std::unique_ptr<DedicatedThread> owned;
        bool                             onSelf = false;
        {
            std::lock_guard<std::mutex> guard(self->m_lock);
            const auto it = std::find_if(self->m_threads.begin(), self->m_threads.end(), [live](const auto& held) { return held.get() == live; });
            if (it == self->m_threads.end()) return;
            onSelf = live->OnCurrentThread();
            if (!onSelf)
            {
                owned = std::move(*it);
                self->m_threads.erase(it);
            }
        }
        if (onSelf)
        {
            live->Stop();  // the body asks to stop itself: flag and wake only, the host joins it later
            return;
        }
        owned->Stop();
    }
}
