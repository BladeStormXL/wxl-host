// The terminal's end of the link (TerminalLink.hpp): the handlers, the stop, the frames, the failures, and the receiver
// and watch threads. The engine's launch and handshake are in TerminalLinkLaunch.cpp, the plugin requests in
// TerminalLinkPlugins.cpp.

#include "wxl/host/terminal/TerminalLink.hpp"
#include "TerminalLinkInternal.hpp"

#include "wxl/host/protocol/LogText.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace wxl::host::terminal
{
    using namespace wxl::host::transport;
    using namespace detail;

    namespace
    {
        constexpr uint32_t kWatchPeriodMs = 100;   ///< heartbeat period (wxl_docs: host/architecture/lifecycle.md#heartbeat)
        constexpr uint32_t kStopWaitMs    = 2000;  ///< how long Stop waits for the engine to leave (an estimate)
    }

    namespace detail
    {
        std::string Narrow(const char* text, size_t max)
        {
            size_t n = 0;
            while (n < max && text[n]) ++n;
            return std::string(text, n);
        }

        std::string Format(const char* format, ...)
        {
            va_list args;
            va_start(args, format);
            std::string text = protocol::VFormat(format, args);  // sized to the text: an error is never cut
            va_end(args);
            return text;
        }
    }

    TerminalLink::~TerminalLink() { Stop(); }

    void TerminalLink::OnMessage(protocol::MessageId id, MessageHandler handler)
    {
        if (m_handlers.empty()) m_handlers.resize(kHandlerTable);
        const uint32_t i = static_cast<uint32_t>(id);
        if (i < m_handlers.size()) m_handlers[i] = std::move(handler);
    }

    void TerminalLink::Stop()
    {
        if (!m_header || m_stopping.exchange(true)) return;
        StoreRelease(m_header->terminalState, static_cast<uint32_t>(PeerState::Stopping));
        // A launch nobody waited for: the launch thread leaves its handshake wait, the engine goes with the job.
        if (m_cancelLaunch) SetEvent(m_cancelLaunch);
        if (m_launchThread.joinable()) m_launchThread.join();
        if (m_process && WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
        {
            if (m_isReady.load(std::memory_order_acquire)) m_out.Post(protocol::Shutdown{ 0, 0 }, 200);
            if (!m_isReady.load(std::memory_order_acquire) || WaitForSingleObject(m_process, kStopWaitMs) == WAIT_TIMEOUT)
                TerminateJobObject(m_job, 1);
        }
        if (m_in.Valid()) m_in.Interrupt();
        if (m_receiverThread.joinable()) m_receiverThread.join();
        if (m_watchThread.joinable()) m_watchThread.join();
        StoreRelease(m_header->terminalState, static_cast<uint32_t>(PeerState::Stopped));
        if (m_process) CloseHandle(m_process);
        if (m_job) CloseHandle(m_job);
        if (m_cancelLaunch) CloseHandle(m_cancelLaunch);
        m_process      = nullptr;
        m_job          = nullptr;
        m_cancelLaunch = nullptr;
    }

    void TerminalLink::SetActivity(Activity activity)
    {
        if (m_header) StoreRelease(m_header->activity, static_cast<uint32_t>(activity));
    }

    void TerminalLink::FrameBegin(uint32_t frame, uint32_t dtMicros)
    {
        if (!m_header || !EnsureReady()) return;
        StoreRelaxed(m_header->terminalFrame, frame);
        StoreRelease(m_header->inFrame, 1);
        m_out.Post(protocol::FrameBegin{ frame, dtMicros, static_cast<uint64_t>(Clock::Now()) });
    }

    void TerminalLink::FrameEnd(uint32_t frame)
    {
        if (!m_header || !EnsureReady()) return;
        StoreRelease(m_header->inFrame, 0);
        m_out.Post(protocol::FrameEnd{ frame, 0 });
    }

    void TerminalLink::EngineEnded(const char* when)
    {
        if (m_stopping.load(std::memory_order_acquire)) return;
        DWORD code = STILL_ACTIVE;
        if (m_process) GetExitCodeProcess(m_process, &code);
        const std::string fault = m_header ? Narrow(m_header->engineFault, kFaultChars) : std::string();
        Fail(Format("the engine ended %s (exit code %lu%s%s)", when, code, fault.empty() ? "" : ": ", fault.c_str()));
    }

    void TerminalLink::Fail(const std::string& reason)
    {
        if (m_fatalOnce.exchange(true)) return;
        if (m_header)
        {
            std::snprintf(m_header->terminalFault, kFaultChars, "%s", reason.c_str());
            StoreRelease(m_header->terminalState, static_cast<uint32_t>(PeerState::Failed));
        }
        if (m_job) TerminateJobObject(m_job, 1);
        if (m_fatal) m_fatal(reason.c_str());
    }

    void TerminalLink::ReceiverLoop()
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-terminal-receiver");
        SpinBudget budget;
        while (!m_stopping.load(std::memory_order_acquire) && !m_fatalOnce.load(std::memory_order_acquire))
        {
            const uint32_t forced = m_header->forcedSpin;
            budget.SetLevel(forced ? static_cast<SpinLevel>(forced - 1) : static_cast<SpinLevel>(LoadRelaxed(m_header->spinLevel)));
            const uint32_t n = m_in.Drain([this](const RecordView& record) {
                if (record.id >= protocol::plugins::kPluginSlotBase && record.id <= protocol::plugins::kPluginOpcodeMax)
                {
                    const auto& slot = m_pluginHandlers[record.id - protocol::plugins::kPluginSlotBase];
                    if (const auto fn = slot.fn.load(std::memory_order_acquire))
                        fn(slot.user, record.id, record.payload, record.size);
                }
                else if (record.id < m_handlers.size() && m_handlers[record.id])
                {
                    m_handlers[record.id](record);
                }
            });
            if (n) continue;
            if (m_in.Wait(budget, 250) == WaitOutcome::PeerDied) break;  // the watch thread reports it
        }
    }

    void TerminalLink::WatchLoop()
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-terminal-watch");
        const uint32_t timeoutTicks = m_header->heartbeatTimeoutMs / kWatchPeriodMs;
        uint32_t       lastBeat     = LoadRelaxed(m_header->engineHeartbeat);
        uint32_t       stillTicks   = 0;
        bool           paused       = false;
        while (!m_stopping.load(std::memory_order_acquire))
        {
            FetchAdd(m_header->terminalHeartbeat, 1);
            if (WaitForSingleObject(m_process, kWatchPeriodMs) == WAIT_OBJECT_0)
            {
                EngineEnded("unexpectedly");
                return;
            }
            // The engine's heartbeat standing still for the timeout while its process lives is a pause (a debugger on the
            // engine, its dump being written), not its end: the process handle above tells the end. The pause is told
            // and waited for, the calls made meanwhile keeping their own timeouts; one that lasts kPauseGiveUpFactor
            // timeouts without a single beat is given up, as an engine that never comes back. Counted in our own ticks:
            // when the machine sleeps, both sides stop.
            const uint32_t beat  = LoadRelaxed(m_header->engineHeartbeat);
            const uint32_t still = stillTicks;
            stillTicks           = beat == lastBeat ? stillTicks + 1 : 0;
            lastBeat             = beat;
            if (timeoutTicks && !paused && stillTicks >= timeoutTicks)
            {
                paused = true;
                if (m_onPause) m_onPause(true, stillTicks * kWatchPeriodMs);
            }
            else if (paused && stillTicks == 0)
            {
                paused = false;
                if (m_onPause) m_onPause(false, still * kWatchPeriodMs);
            }
            else if (paused && stillTicks >= timeoutTicks * kPauseGiveUpFactor && !m_stopping.load(std::memory_order_acquire))
            {
                Fail(Format("the engine stayed paused for %u ms without a heartbeat, its process alive: given up",
                            stillTicks * kWatchPeriodMs));
                return;
            }
        }
    }
}
