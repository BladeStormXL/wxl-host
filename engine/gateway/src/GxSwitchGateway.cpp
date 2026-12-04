// The switch's gateway (GxSwitchGateway.hpp): the terminal's messages, kept as pending requests until the gateway's
// thread takes them, that thread (one session at a time, switch/SwitchSession.cpp), the answer to RenderGpuQuery, and
// the periodic lines.

#include "wxl/host/gateway/GxSwitchGateway.hpp"

#include "switch/SwitchStats.hpp"
#include "switch/SwitchStatus.hpp"

#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/GxSession.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/transport/Atomic.hpp"

#include <TaskScheduler.h>

#include <windows.h>

namespace wxl::host::gateway
{
    void GxSwitchGateway::Pending::CloseHandles()
    {
        if (handle0) CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle0)));
        if (handle1) CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle1)));
        handle0 = 0;
        handle1 = 0;
    }

    GxSwitchGateway::GxSwitchGateway(link::EngineLink& link, GxSwitchOptions options)
        : m_link(link), m_options(std::move(options)), m_status(std::make_unique<sw::SwitchStatus>(link)),
          m_stats(std::make_unique<sw::SwitchStats>())
    {
    }

    GxSwitchGateway::~GxSwitchGateway() { Stop(); }

    void GxSwitchGateway::SignalCloseLocked()
    {
        if (m_activeCtrl) transport::StoreRelease(m_activeCtrl->closed, 1u);
        if (m_activeDataEvent) SetEvent(static_cast<HANDLE>(m_activeDataEvent));
    }

    void GxSwitchGateway::Register()
    {
        m_link.OnMessage(protocol::MessageId::RenderGpuQuery, [this](const transport::RecordView&) {
            {
                std::lock_guard guard(m_lock);
                m_pending.gpuQuery = true;
            }
            m_wake.notify_all();
        });

        // A start ends the running session (its stream is closed) and replaces a start or a resize not taken yet.
        m_link.OnMessage(protocol::MessageId::GxSwitchStart, [this](const transport::RecordView& record) {
            const auto* start = record.As<protocol::GxSwitchStart>();
            if (!start || (start->streamNameBytes % 2) || record.size < sizeof(*start) + start->streamNameBytes) return;
            const auto*  stmPtr = reinterpret_cast<const wchar_t*>(record.payload + sizeof(*start));
            std::wstring streamName(stmPtr, start->streamNameBytes / 2);
            {
                std::lock_guard guard(m_lock);
                if (m_pending.start || m_pending.resize) m_pending.CloseHandles();
                m_pending.start       = true;
                m_pending.resize      = false;
                m_pending.stop        = false;
                m_pending.streamName  = std::move(streamName);
                m_pending.streamBytes = start->streamSectionBytes;
                m_pending.width       = start->width;
                m_pending.height      = start->height;
                m_pending.keyedMutex  = start->keyedMutex;
                m_pending.flags       = start->flags;
                m_pending.handle0     = start->sharedHandle0.value;
                m_pending.handle1     = start->sharedHandle1.value;
                SignalCloseLocked();
            }
            m_wake.notify_all();
        });

        // A resize is taken by the session between two frames, once the ring is empty (WaitBetweenFrames).
        m_link.OnMessage(protocol::MessageId::GxSwitchResize, [this](const transport::RecordView& record) {
            const auto* rsz = record.As<protocol::GxSwitchResize>();
            if (!rsz) return;
            {
                std::lock_guard guard(m_lock);
                if (m_pending.resize) m_pending.CloseHandles();
                m_pending.resize     = true;
                m_pending.width      = rsz->width;
                m_pending.height     = rsz->height;
                m_pending.keyedMutex = rsz->keyedMutex;
                m_pending.handle0    = rsz->sharedHandle0.value;
                m_pending.handle1    = rsz->sharedHandle1.value;
                if (m_activeDataEvent) SetEvent(static_cast<HANDLE>(m_activeDataEvent));
            }
            m_wake.notify_all();
        });

        m_link.OnMessage(protocol::MessageId::GxSwitchStop, [this](const transport::RecordView&) {
            {
                std::lock_guard guard(m_lock);
                if (m_pending.start || m_pending.resize) m_pending.CloseHandles();
                m_pending.start  = false;
                m_pending.resize = false;
                m_pending.stop   = true;
                SignalCloseLocked();
            }
            m_wake.notify_all();
        });

        m_thread = std::jthread([this](std::stop_token stop) { Loop(stop); });
    }

    void GxSwitchGateway::Stop()
    {
        if (!m_thread.joinable()) return;
        m_thread.request_stop();
        {
            std::lock_guard guard(m_lock);
            SignalCloseLocked();
            m_wake.notify_all();
        }
        m_thread.join();
    }

    void GxSwitchGateway::HandleGpuQuery()
    {
        if (m_options.probeDone.valid()) m_options.probeDone.wait();

        protocol::RenderGpuReply reply{};
        std::string              text;
        if (m_options.probeResult)
        {
            const render::ProbeResult& r = *m_options.probeResult;
            reply.floorMet               = r.floorMet ? 1u : 0u;
            reply.keyedMutex             = r.floorMet && r.chosen.caps.win32KeyedMutex ? 1u : 0u;
            reply.luidLow                = static_cast<uint32_t>(r.chosen.luid & 0xFFFFFFFFull);
            reply.luidHigh               = static_cast<int32_t>(static_cast<uint32_t>(r.chosen.luid >> 32));
            text                         = r.floorMet ? r.line : (r.fatalReason.empty() ? r.line : r.fatalReason);
        }
        else
        {
            text = "no probe result";
        }
        sw::PostWithText(m_link, reply, text);
        foundation::Log::Info("host: gx switch: RenderGpuReply floorMet={} keyedMutex={} LUID={:08x}:{:08x} ({})", reply.floorMet,
                              reply.keyedMutex, static_cast<uint32_t>(reply.luidHigh), reply.luidLow, text);
    }

    // The gateway's thread: waits for a request, answers a GPU query, runs one session at a time (RunSession returns
    // when the session ends: a stop, a new start, a failure, or the engine's stop).
    void GxSwitchGateway::Loop(std::stop_token stop)
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-gx-switch");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        const bool registeredTaskThread =
            m_options.taskScheduler ? m_options.taskScheduler->RegisterExternalTaskThread() : false;
        std::stop_callback wake(stop, [this] {
            std::lock_guard guard(m_lock);
            SignalCloseLocked();
            m_wake.notify_all();
        });

        while (!stop.stop_requested())
        {
            bool    doQuery = false;
            Pending req;
            {
                std::unique_lock guard(m_lock);
                m_wake.wait(guard,
                            [&] { return stop.stop_requested() || m_pending.gpuQuery || m_pending.start || m_pending.stop; });
                if (stop.stop_requested()) break;
                if (m_pending.gpuQuery)
                {
                    m_pending.gpuQuery = false;
                    doQuery            = true;
                }
                if (m_pending.stop && !m_pending.start)
                {
                    m_pending.stop = false;
                    m_status->Stopped("GxSwitchStop");
                }
                if (m_pending.start)
                {
                    req               = m_pending;
                    m_pending.start   = false;
                    m_pending.stop    = false;
                    m_pending.handle0 = 0;
                    m_pending.handle1 = 0;
                }
            }
            if (doQuery) HandleGpuQuery();
            if (req.start) RunSession(stop, std::move(req));
        }

        if (registeredTaskThread && m_options.taskScheduler)
        {
            m_options.taskScheduler->DeRegisterExternalTaskThread();
        }
    }

    void GxSwitchGateway::LogPeriodic() { m_stats->LogPeriodic(m_active); }
}
