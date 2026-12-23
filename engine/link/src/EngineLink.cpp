// The engine's end of the link (EngineLink.hpp).

#include "wxl/host/link/EngineLink.hpp"

#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/runtime/Topology.hpp"

#include <cstdio>
#include <cstring>

namespace wxl::host::link
{
    using namespace wxl::host::transport;

    namespace
    {
        constexpr uint32_t kHandlerTable  = 1024;  ///< message ids below this have a handler slot (schema ids are small)
        constexpr uint32_t kWatchPeriodMs = 100;   ///< heartbeat period (wxl_docs: host/architecture/lifecycle.md#heartbeat)
        constexpr uint32_t kIdleFrameMs   = 100;   ///< no FrameBegin for this long = the client is idle (an assumption; wxl_docs: host/architecture/adaptive-spin.md)
    }

    EngineLink::~EngineLink()
    {
        RequestStop("destroyed");
        if (m_requestsThread.joinable()) m_requestsThread.join();
        if (m_watchThread.joinable()) m_watchThread.join();
        if (m_terminal) CloseHandle(m_terminal);
    }

    bool EngineLink::Open(const wchar_t* sectionName, uint32_t terminalPid, std::string& error)
    {
        m_messages.resize(kHandlerTable);
        m_calls.resize(kHandlerTable);

        m_terminal = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, terminalPid);
        if (!m_terminal)
        {
            error = std::format("cannot open the terminal process {} (error {})", terminalPid, GetLastError());
            return false;
        }
        if (!m_section.Open(sectionName))
        {
            error = std::format("cannot open the section (error {})", GetLastError());
            return false;
        }
        // The terminal committed the planned layout; commit it in this view too (idempotent).
        m_header = &m_section.Header();
        wchar_t name[128];
        ReadyEventName(name, sectionName);
        m_ready = Event::Open(name);

        if (!m_section.Commit(kHeaderBytes))
        {
            error = "cannot commit the section header";
            return false;
        }
        const Refuse refuse = Validate(*m_header, kSectionBytes);
        m_header->engineProtocolMajor = protocol::kVersionMajor;
        m_header->engineProtocolMinor = protocol::kVersionMinor;
        m_header->engineSchemaHash    = protocol::kSchemaHash;
        m_header->enginePid           = GetCurrentProcessId();
        if (refuse != Refuse::None || m_header->terminalPid != terminalPid)
        {
            m_header->refuse = static_cast<uint32_t>(refuse == Refuse::None ? Refuse::Section : refuse);
            StoreRelease(m_header->engineState, static_cast<uint32_t>(PeerState::Refused));
            if (m_ready.Valid()) m_ready.Set();
            error = std::format("handshake refused: {} (terminal protocol {}.{} schema 0x{:016X}, engine {}.{} schema 0x{:016X})",
                                RefuseName(refuse), m_header->protocolMajor, m_header->protocolMinor, m_header->schemaHash,
                                protocol::kVersionMajor, protocol::kVersionMinor, protocol::kSchemaHash);
            return false;
        }
        if (!m_section.Commit(m_header->committedBytes))
        {
            error = std::format("cannot commit {} bytes of the section (error {})", m_header->committedBytes, GetLastError());
            return false;
        }

        for (uint32_t c = 0; c < kConsumerCount; ++c)
        {
            ConsumerEventName(name, sectionName, c);
            m_consumerEvents[c] = Event::Open(name);
            if (!m_consumerEvents[c].Valid())
            {
                error = std::format("cannot open consumer event {} (error {})", c, GetLastError());
                return false;
            }
        }
        HANDLE slotHandles[kSyncSlots];
        for (uint32_t s = 0; s < kSyncSlots; ++s)
        {
            SlotEventName(name, sectionName, s);
            m_slotEvents[s] = Event::Open(name);
            if (!m_slotEvents[s].Valid())
            {
                error = std::format("cannot open slot event {} (error {})", s, GetLastError());
                return false;
            }
            slotHandles[s] = m_slotEvents[s].Handle();
        }
        if (!m_ready.Valid())
        {
            error = "cannot open the ready event";
            return false;
        }

        void* base = m_section.Base();
        m_in.Init(base, *m_header, kTerminalFirstRing, kTerminalRingCount, BellOf(*m_header, Consumer::EngineIngest),
                  m_consumerEvents[static_cast<uint32_t>(Consumer::EngineIngest)].Handle(), m_terminal);
        m_out.Init(base, *m_header, kEngineFirstRing, kEngineRingCount, BellOf(*m_header, Consumer::TerminalReceiver),
                   m_consumerEvents[static_cast<uint32_t>(Consumer::TerminalReceiver)].Handle(), m_terminal);
        m_slots.Init(base, *m_header, m_consumerEvents[static_cast<uint32_t>(Consumer::EngineRequests)].Handle(), slotHandles,
                     m_terminal);
        m_arena.Init(static_cast<uint8_t*>(base), m_header->arenaOffset, m_header->arenaBytes, ReleaseTable(base, *m_header));
        return true;
    }

    void EngineLink::OnMessage(protocol::MessageId id, MessageHandler handler)
    {
        const uint32_t i = static_cast<uint32_t>(id);
        if (i < m_messages.size()) m_messages[i] = std::move(handler);
    }

    void EngineLink::OnCall(protocol::MessageId kind, CallHandler handler)
    {
        const uint32_t i = static_cast<uint32_t>(kind);
        if (i < m_calls.size()) m_calls[i] = std::move(handler);
    }

    bool EngineLink::OnPluginMessage(uint16_t id, PluginMessageFn fn, void* user)
    {
        if (id < protocol::plugins::kPluginSlotBase || id > protocol::plugins::kPluginOpcodeMax) return false;
        const uint32_t idx = static_cast<uint32_t>(id - protocol::plugins::kPluginSlotBase);
        AcquireSRWLockExclusive(&m_pluginRegLock);
        m_pluginMessages[idx].fn.store(nullptr, std::memory_order_release);
        m_pluginMessages[idx].user = user;
        m_pluginMessages[idx].fn.store(fn, std::memory_order_release);
        ReleaseSRWLockExclusive(&m_pluginRegLock);
        return true;
    }

    bool EngineLink::OnPluginCall(uint16_t kind, PluginCallFn fn, void* user)
    {
        if (kind < protocol::plugins::kPluginSlotBase || kind > protocol::plugins::kPluginOpcodeMax) return false;
        const uint32_t idx = static_cast<uint32_t>(kind - protocol::plugins::kPluginSlotBase);
        AcquireSRWLockExclusive(&m_pluginRegLock);
        m_pluginCalls[idx].fn.store(nullptr, std::memory_order_release);
        m_pluginCalls[idx].user = user;
        m_pluginCalls[idx].fn.store(fn, std::memory_order_release);
        ReleaseSRWLockExclusive(&m_pluginRegLock);
        return true;
    }

    void EngineLink::Start()
    {
        StoreRelease(m_header->engineState, static_cast<uint32_t>(PeerState::Ready));
        m_ready.Set();
        m_requestsThread = std::thread([this] { RequestsLoop(); });
        m_watchThread    = std::thread([this] { WatchLoop(); });
    }

    SpinLevel EngineLink::CurrentSpin() const
    {
        const uint32_t forced = m_header->forcedSpin;
        if (forced) return static_cast<SpinLevel>(forced - 1);
        return static_cast<SpinLevel>(LoadRelaxed(m_header->spinLevel));
    }

    std::string EngineLink::RunIngest()
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-frame");
        SpinBudget budget;
        for (;;)
        {
            budget.SetLevel(CurrentSpin());
            const uint32_t n = m_in.Drain([this](const RecordView& record) {
                if (record.id == static_cast<uint16_t>(protocol::MessageId::FrameBegin))
                {
                    m_frames.fetch_add(1, std::memory_order_relaxed);
                    m_lastFrameQpc.store(Clock::Now(), std::memory_order_relaxed);
                }
                if (record.id >= protocol::plugins::kPluginSlotBase && record.id <= protocol::plugins::kPluginOpcodeMax)
                {
                    const auto& slot = m_pluginMessages[record.id - protocol::plugins::kPluginSlotBase];
                    if (const auto fn = slot.fn.load(std::memory_order_acquire))
                        fn(slot.user, record.id, record.payload, record.size);
                }
                else if (record.id < m_messages.size() && m_messages[record.id])
                {
                    m_messages[record.id](record);
                }
            });
            m_messageCount.fetch_add(n, std::memory_order_relaxed);
            if (m_stop.load(std::memory_order_acquire)) break;
            if (n) continue;
            const WaitOutcome outcome = m_in.Wait(budget, 250);
            if (outcome == WaitOutcome::PeerDied) RequestStop("terminal exited");
        }
        AcquireSRWLockShared(&m_reasonLock);
        std::string reason = m_stopReason;
        ReleaseSRWLockShared(&m_reasonLock);
        return reason;
    }

    void EngineLink::RequestsLoop()
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-requests");
        SpinBudget budget;
        while (!m_stop.load(std::memory_order_acquire))
        {
            // The request thread spins only while the client is in a frame (wxl_docs: host/architecture/adaptive-spin.md).
            const bool inFrame = LoadRelaxed(m_header->inFrame) != 0;
            budget.SetLevel(inFrame || m_header->forcedSpin ? CurrentSpin() : SpinLevel::None);
            const uint32_t n = m_slots.Drain([this](const SlotRequest& request) {
                if (request.kind >= protocol::plugins::kPluginSlotBase && request.kind <= protocol::plugins::kPluginOpcodeMax)
                {
                    const auto& slot = m_pluginCalls[request.kind - protocol::plugins::kPluginSlotBase];
                    if (const auto fn = slot.fn.load(std::memory_order_acquire)) fn(slot.user, request);
                    else m_slots.Complete(request, static_cast<uint32_t>(CallStatus::Unknown), nullptr, 0, Lease{});
                }
                else if (request.kind < m_calls.size() && m_calls[request.kind])
                {
                    m_calls[request.kind](request);
                }
                else
                {
                    m_slots.Complete(request, static_cast<uint32_t>(CallStatus::Unknown), nullptr, 0, Lease{});
                }
            });
            m_callCount.fetch_add(n, std::memory_order_relaxed);
            if (n) continue;
            if (m_slots.Wait(budget, 250) == WaitOutcome::PeerDied) RequestStop("terminal exited");
        }
    }

    void EngineLink::WatchLoop()
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-watch");
        const uint32_t timeoutTicks = m_header->heartbeatTimeoutMs / kWatchPeriodMs;
        uint32_t       lastBeat     = LoadRelaxed(m_header->terminalHeartbeat);
        uint32_t       stillTicks   = 0;
        uint32_t       tick         = 0;
        bool           paused       = false;
        runtime::Power power        = runtime::DetectPower();
        SpinLevel      level        = static_cast<SpinLevel>(LoadRelaxed(m_header->spinLevel));
        runtime::ThreadPlan plan;
        plan.spareCores = m_spareCores;
        while (!m_stop.load(std::memory_order_acquire))
        {
            FetchAdd(m_header->engineHeartbeat, 1);
            if (WaitForSingleObject(m_terminal, kWatchPeriodMs) == WAIT_OBJECT_0)
            {
                RequestStop("terminal exited");
                break;
            }
            ++tick;
            // A heartbeat that stands still for the timeout while the terminal's process lives is a pause, not a death: a
            // debugger holding the client, a dump being written, its threads suspended while a detour is written. The
            // process handle above tells the death at once. The pause is told and waited for; one that lasts
            // kPauseGiveUpFactor timeouts without a single beat is given up, since a client that never comes back
            // (its threads held for good) must not keep an engine, nor be kept from ending by it. Counted in our own
            // ticks: a machine that sleeps stops both sides (wxl_docs: host/architecture/adaptive-spin.md).
            const uint32_t beat  = LoadRelaxed(m_header->terminalHeartbeat);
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
            else if (paused && stillTicks >= timeoutTicks * kPauseGiveUpFactor)
            {
                RequestStop(std::format("terminal paused for {} ms without a heartbeat, its process alive: given up",
                                        stillTicks * kWatchPeriodMs)
                                .c_str());
                break;
            }
            if (tick % 10 == 0) power = runtime::DetectPower();
            const int64_t last   = m_lastFrameQpc.load(std::memory_order_relaxed);
            const bool    active = LoadRelaxed(m_header->activity) == static_cast<uint32_t>(Activity::Active) && last != 0 &&
                                Clock::Now() - last < Clock::FromMicros(kIdleFrameMs * 1000);
            const SpinLevel next = runtime::ChooseSpinLevel(plan, power, active);
            if (next != level)
            {
                const char* cause = power.saver ? "battery saver" : !active ? "client idle" : power.onBattery ? "battery" : "client active";
                if (m_onSpin) m_onSpin(level, next, cause);
                level = next;
                StoreRelease(m_header->spinLevel, static_cast<uint32_t>(level));
            }
        }
        m_in.Interrupt();
        m_slots.Interrupt();
    }

    void EngineLink::RequestStop(const char* reason)
    {
        AcquireSRWLockExclusive(&m_reasonLock);
        if (m_stopReason.empty()) m_stopReason = reason;
        ReleaseSRWLockExclusive(&m_reasonLock);
        m_stop.store(true, std::memory_order_release);
        if (m_in.Valid()) m_in.Interrupt();
        if (m_header) m_slots.Interrupt();
    }

    void EngineLink::Fatal(const char* reason)
    {
        foundation::Log::Info("host: FATAL {}", reason);
        if (m_header)
        {
            std::snprintf(m_header->engineFault, kFaultChars, "%s", reason);
            StoreRelease(m_header->engineState, static_cast<uint32_t>(PeerState::Failed));
        }
        foundation::Log::Close();
        ExitProcess(3);
    }

    bool EngineLink::AllocateLease(uint32_t bytes, Lease& lease, uint8_t*& data, uint32_t timeoutMs)
    {
        if (bytes > m_arena.MaxLeaseBytes()) return false;
        if (m_arena.TryAllocate(bytes, lease, data)) return true;
        const DWORD start = GetTickCount();
        for (uint32_t round = 1;; ++round)
        {
            if (round < 64) CpuRelax();
            else if (round < 256) SwitchToThread();
            else Sleep(1);
            if (m_arena.TryAllocate(bytes, lease, data)) return true;
            if ((round & 63) == 0 && (m_stop.load(std::memory_order_relaxed) || GetTickCount() - start >= timeoutMs)) return false;
        }
    }

    LinkStats EngineLink::Stats() const
    {
        LinkStats s;
        s.messages = m_messageCount.load(std::memory_order_relaxed);
        s.calls    = m_callCount.load(std::memory_order_relaxed);
        s.frames   = m_frames.load(std::memory_order_relaxed);
        s.frame    = m_header ? LoadRelaxed(m_header->terminalFrame) : 0;
        return s;
    }
}
