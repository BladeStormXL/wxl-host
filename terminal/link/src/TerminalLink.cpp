// The terminal's end of the link (TerminalLink.hpp).

#include "wxl/host/terminal/TerminalLink.hpp"

#include "wxl/host/protocol/LogText.hpp"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace wxl::host::terminal
{
    using namespace wxl::host::transport;

    namespace
    {
        constexpr uint32_t kHandlerTable  = 1024;
        constexpr uint32_t kWatchPeriodMs = 100;   ///< heartbeat period (wxl_docs: host/architecture/lifecycle.md#heartbeat)
        constexpr uint32_t kStopWaitMs    = 2000;  ///< how long Stop waits for the engine to leave (an estimate)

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

        /// Names a settings block sent ahead of its load call: this process and a counter, so two loads never collide.
        uint64_t NextStageToken()
        {
            static std::atomic<uint32_t> counter{ 0 };
            return (static_cast<uint64_t>(GetCurrentProcessId()) << 32) | (counter.fetch_add(1, std::memory_order_relaxed) + 1u);
        }

        uint64_t FileTimeNow()
        {
            FILETIME now;
            GetSystemTimePreciseAsFileTime(&now);
            return (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        }
    }

    TerminalLink::~TerminalLink() { Stop(); }

    void TerminalLink::OnMessage(protocol::MessageId id, MessageHandler handler)
    {
        if (m_handlers.empty()) m_handlers.resize(kHandlerTable);
        const uint32_t i = static_cast<uint32_t>(id);
        if (i < m_handlers.size()) m_handlers[i] = std::move(handler);
    }

    bool TerminalLink::OnPluginMessage(uint16_t id, PluginMessageFn fn, void* user)
    {
        if (id < protocol::plugins::kPluginSlotBase || id > protocol::plugins::kPluginOpcodeMax) return false;
        const uint32_t idx = static_cast<uint32_t>(id - protocol::plugins::kPluginSlotBase);
        AcquireSRWLockExclusive(&m_pluginRegLock);
        m_pluginHandlers[idx].fn.store(nullptr, std::memory_order_release);
        m_pluginHandlers[idx].user = user;
        m_pluginHandlers[idx].fn.store(fn, std::memory_order_release);
        ReleaseSRWLockExclusive(&m_pluginRegLock);
        return true;
    }

    bool TerminalLink::LoadPlugin(const char* dllPathUtf8, std::string_view settings, uint32_t expectedProtocol, std::string& error,
                                  uint32_t timeoutMs)
    {
        if (!dllPathUtf8 || !dllPathUtf8[0])
        {
            error = "plugin path is empty";
            return false;
        }
        const size_t len = std::strlen(dllPathUtf8);
        if (len >= protocol::plugins::kMaxPluginPathBytes)
        {
            error = "plugin path exceeds maximum length";
            return false;
        }
        if (settings.size() > protocol::plugins::kMaxPluginSettingsBytes)
        {
            error = Format("plugin settings exceed %u bytes", protocol::plugins::kMaxPluginSettingsBytes);
            return false;
        }
        protocol::plugins::PluginLoadRequest req{};
        req.structSize      = sizeof(req);
        req.protocolVersion = expectedProtocol;
        req.settingsBytes   = static_cast<uint32_t>(settings.size());
        std::memcpy(req.pathUtf8, dllPathUtf8, len + 1);

        // A block that does not fit the slot goes ahead through the ring (the terminal cannot lease arena pages: the
        // engine allocates them); the call names it by its token.
        const bool staged = settings.size() > protocol::plugins::kMaxInlineSettingsBytes;
        if (staged)
        {
            req.flags |= protocol::plugins::kLoadSettingsStaged;
            req.stageToken = NextStageToken();
            const protocol::plugins::PluginSettingsStage head{ sizeof(protocol::plugins::PluginSettingsStage), req.settingsBytes,
                                                              req.stageToken };
            std::vector<uint8_t> message(sizeof(head) + settings.size());
            std::memcpy(message.data(), &head, sizeof(head));
            std::memcpy(message.data() + sizeof(head), settings.data(), settings.size());
            if (!Post(protocol::plugins::kMessagePluginSettingsStage, message.data(), static_cast<uint32_t>(message.size())))
            {
                error = "the plugin settings block could not be posted";
                return false;
            }
        }
        std::vector<uint8_t> request(sizeof(req) + (staged ? 0 : settings.size()));
        std::memcpy(request.data(), &req, sizeof(req));
        if (!staged && !settings.empty()) std::memcpy(request.data() + sizeof(req), settings.data(), settings.size());

        protocol::plugins::PluginLoadReply reply{};
        uint32_t                           replyBytes = 0;
        const CallStatus                   call       = CallCopy(protocol::plugins::kCallPluginLoad, request.data(),
                                                                 static_cast<uint32_t>(request.size()), &reply, sizeof(reply), &replyBytes,
                                                                 nullptr, 0, nullptr, timeoutMs);
        if (call != CallStatus::Ok)
        {
            error = Format("plugin load IPC failed (status %u)", static_cast<unsigned>(call));
            return false;
        }
        if (replyBytes < sizeof(reply) || reply.status != 0)
        {
            const std::string msg = Narrow(reply.message, sizeof(reply.message));
            error                 = msg.empty() ? Format("host refused plugin (status %u)", reply.status) : msg;
            return false;
        }
        error.clear();
        return true;
    }

    bool TerminalLink::UpdatePluginSettings(std::string_view pluginName, std::string_view settings, std::string& error)
    {
        if (pluginName.empty() || pluginName.size() > protocol::plugins::kMaxPluginNameBytes)
        {
            error = "plugin name is empty or too long";
            return false;
        }
        if (settings.size() > protocol::plugins::kMaxPluginSettingsBytes)
        {
            error = Format("plugin settings exceed %u bytes", protocol::plugins::kMaxPluginSettingsBytes);
            return false;
        }
        const protocol::plugins::PluginSettingsUpdate head{ sizeof(protocol::plugins::PluginSettingsUpdate),
                                                            static_cast<uint32_t>(pluginName.size()),
                                                            static_cast<uint32_t>(settings.size()), 0u };
        std::vector<uint8_t> message(sizeof(head) + pluginName.size() + settings.size());
        std::memcpy(message.data(), &head, sizeof(head));
        std::memcpy(message.data() + sizeof(head), pluginName.data(), pluginName.size());
        if (!settings.empty()) std::memcpy(message.data() + sizeof(head) + pluginName.size(), settings.data(), settings.size());
        if (!Post(protocol::plugins::kMessagePluginSettings, message.data(), static_cast<uint32_t>(message.size())))
        {
            error = "the plugin settings update could not be posted";
            return false;
        }
        error.clear();
        return true;
    }

    bool TerminalLink::Launch(const StartOptions& options, std::string& error)
    {
        if (m_handlers.empty()) m_handlers.resize(kHandlerTable);
        m_options        = options;
        m_launchQpc      = Clock::Now();
        m_launchFileTime = FileTimeNow();
        if (!m_security.Valid())
        {
            error = Format("cannot build the user-only security descriptor (error %lu)", GetLastError());
            return false;
        }

        wchar_t section[96];
        SectionName(section, GetCurrentProcessId());
        if (!m_section.Create(section, m_security.Attributes()))
        {
            error = Format("cannot create the shared section (error %lu%s)", GetLastError(),
                           GetLastError() == ERROR_ALREADY_EXISTS ? ", the name exists already" : "");
            return false;
        }
        uint32_t arenaBytes = options.arenaBytes - options.arenaBytes % kArenaPageBytes;
        if (arenaBytes < kArenaPageBytes || PlanLayout(arenaBytes).committedBytes > kSectionBytes) arenaBytes = kArenaBytes;
        const Layout layout = PlanLayout(arenaBytes);
        if (!m_section.Commit(layout.committedBytes))
        {
            error = Format("cannot commit %u bytes of the section (error %lu)", layout.committedBytes, GetLastError());
            return false;
        }
        m_header = &m_section.Header();
        InitHeader(*m_header, layout, GetCurrentProcessId(), options.heartbeatTimeoutMs, options.forcedSpin,
                   static_cast<uint8_t*>(m_section.Base()));

        wchar_t name[128];
        for (uint32_t c = 0; c < kConsumerCount; ++c)
        {
            ConsumerEventName(name, section, c);
            m_consumerEvents[c] = Event::Create(name, m_security.Attributes());
            if (!m_consumerEvents[c].Valid())
            {
                error = Format("cannot create consumer event %u (error %lu)", c, GetLastError());
                return false;
            }
        }
        for (uint32_t s = 0; s < kSyncSlots; ++s)
        {
            SlotEventName(name, section, s);
            m_slotEvents[s] = Event::Create(name, m_security.Attributes());
            if (!m_slotEvents[s].Valid())
            {
                error = Format("cannot create slot event %u (error %lu)", s, GetLastError());
                return false;
            }
        }
        ReadyEventName(name, section);
        m_ready = Event::Create(name, m_security.Attributes());
        if (!m_ready.Valid())
        {
            error = Format("cannot create the ready event (error %lu)", GetLastError());
            return false;
        }
        m_cancelLaunch = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!m_cancelLaunch)
        {
            error = Format("cannot create the launch's cancel event (error %lu)", GetLastError());
            return false;
        }

        // The engine dies with us: a job object that kills its processes when its last handle closes, which
        // the system does when this process ends, however it ends (wxl_docs: host/architecture/lifecycle.md#launch).
        m_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!m_job || !SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        {
            error = Format("cannot create the job object (error %lu)", GetLastError());
            return false;
        }

        std::wstring command = L"\"" + options.enginePath + L"\" --section " + section + L" --terminal-pid " +
                               std::to_wstring(GetCurrentProcessId());
        if (!options.logPath.empty()) command += L" --log \"" + options.logPath + L"\"";
        if (!options.errorsDir.empty()) command += L" --errors \"" + options.errorsDir + L"\"";
        if (!options.extraArguments.empty()) command += L" " + options.extraArguments;
        std::wstring directory = options.enginePath;
        const size_t slash     = directory.find_last_of(L"\\/");
        directory              = slash == std::wstring::npos ? std::wstring() : directory.substr(0, slash);

        // CreateProcessW runs on its own thread: on a cold engine that call is where the time goes (measured: the
        // antivirus checks the new image inside it), and the caller has other work until its first need of the
        // engine.
        try
        {
            m_launchThread = std::thread([this, command = std::move(command), directory = std::move(directory)]() mutable {
                LaunchThread(std::move(command), std::move(directory));
            });
        }
        catch (...)
        {
            error = "cannot start the launch thread";
            return false;
        }
        return true;
    }

    void TerminalLink::LaunchThread(std::wstring command, std::wstring directory)
    {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-terminal-launch");
        const auto sinceLaunch = [this] { return Clock::ToMicros(Clock::Now() - m_launchQpc) / 1000.0; };

        STARTUPINFOW        startup{ sizeof startup };
        PROCESS_INFORMATION info{};
        const BOOL created = CreateProcessW(m_options.enginePath.c_str(), command.data(), nullptr, nullptr, FALSE,
                                            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, directory.empty() ? nullptr : directory.c_str(),
                                            &startup, &info);
        m_times.createCallMs = sinceLaunch();
        if (!created)
        {
            m_launchError = Format("cannot start the engine %ls (error %lu)", m_options.enginePath.c_str(), GetLastError());
            return;
        }
        FILETIME creation, exited, kernel, user;
        if (GetProcessTimes(info.hProcess, &creation, &exited, &kernel, &user))
        {
            const uint64_t at = (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
            m_times.createdAtMs = (static_cast<double>(at) - static_cast<double>(m_launchFileTime)) / 10000.0;
        }
        m_process   = info.hProcess;
        m_enginePid = info.dwProcessId;
        if (!AssignProcessToJobObject(m_job, m_process))
        {
            const DWORD code = GetLastError();
            TerminateProcess(m_process, 1);
            CloseHandle(info.hThread);
            m_launchError = Format("cannot put the engine in the job object (error %lu)", code);
            return;
        }
        ResumeThread(info.hThread);
        CloseHandle(info.hThread);
        m_times.resumedAtMs = sinceLaunch();

        // The handshake: the engine sets the ready event once it has checked the section (accepted or not).
        const HANDLE waits[3] = { m_ready.Handle(), m_process, m_cancelLaunch };
        m_launchWait          = WaitForMultipleObjects(3, waits, FALSE, m_options.handshakeTimeoutMs);
        m_times.readyAtMs     = sinceLaunch();
    }

    bool TerminalLink::WaitReady(std::string& error)
    {
        std::lock_guard<std::mutex> lock(m_readyLock);
        if (m_readyDone)
        {
            error = m_readyError;
            return m_readyOk;
        }
        m_readyDone        = true;
        const int64_t need = Clock::Now();
        m_times.neededAtMs = Clock::ToMicros(need - m_launchQpc) / 1000.0;
        if (m_launchThread.joinable()) m_launchThread.join();
        m_times.waitedMs = Clock::ToMicros(Clock::Now() - need) / 1000.0;

        const auto fail = [&](std::string reason) {
            if (m_job) TerminateJobObject(m_job, 1);
            m_readyError = std::move(reason);
            error        = m_readyError;
            return false;
        };
        if (!m_header) return fail("the engine was not launched");
        if (!m_launchError.empty()) return fail(m_launchError);
        if (m_launchWait == WAIT_OBJECT_0 + 2) return fail("the engine's launch was cancelled (the link stops)");
        if (m_launchWait == WAIT_TIMEOUT) return fail(Format("the engine did not answer the handshake in %u ms", m_options.handshakeTimeoutMs));
        const uint32_t state = LoadAcquire(m_header->engineState);
        if (state == static_cast<uint32_t>(PeerState::Refused))
        {
            WaitForSingleObject(m_process, 1000);
            return fail(Format("the engine refused the handshake: %s (terminal protocol %u.%u schema 0x%016llX, engine %u.%u schema 0x%016llX)",
                               RefuseName(static_cast<Refuse>(m_header->refuse)), protocol::kVersionMajor, protocol::kVersionMinor,
                               static_cast<unsigned long long>(protocol::kSchemaHash), m_header->engineProtocolMajor,
                               m_header->engineProtocolMinor, static_cast<unsigned long long>(m_header->engineSchemaHash)));
        }
        if (m_launchWait == WAIT_OBJECT_0 + 1 || state != static_cast<uint32_t>(PeerState::Ready))
        {
            DWORD code = 0;
            GetExitCodeProcess(m_process, &code);
            const std::string fault = Narrow(m_header->engineFault, kFaultChars);
            return fail(Format("the engine ended at start (exit code %lu%s%s)", code, fault.empty() ? "" : ": ", fault.c_str()));
        }

        HANDLE slotHandles[kSyncSlots];
        for (uint32_t s = 0; s < kSyncSlots; ++s) slotHandles[s] = m_slotEvents[s].Handle();
        void* base = m_section.Base();
        m_out.Init(base, *m_header, kTerminalFirstRing, kTerminalRingCount, BellOf(*m_header, Consumer::EngineIngest),
                   m_consumerEvents[static_cast<uint32_t>(Consumer::EngineIngest)].Handle(), m_process);
        m_in.Init(base, *m_header, kEngineFirstRing, kEngineRingCount, BellOf(*m_header, Consumer::TerminalReceiver),
                  m_consumerEvents[static_cast<uint32_t>(Consumer::TerminalReceiver)].Handle(), m_process);
        m_slots.Init(base, *m_header, m_consumerEvents[static_cast<uint32_t>(Consumer::EngineRequests)].Handle(), slotHandles, m_process);
        StoreRelease(m_header->terminalState, static_cast<uint32_t>(PeerState::Ready));

        m_watchThread = std::thread([this] { WatchLoop(); });
        if (m_options.startReceiver) m_receiverThread = std::thread([this] { ReceiverLoop(); });

        // The first message claims ring 0 (the largest) for the calling thread: in the extension, the client's
        // main thread, whose first file call (LoadCDKey) is the first need.
        m_out.Post(protocol::Hello{ protocol::kVersionMajor, protocol::kVersionMinor, protocol::kSchemaHash,
                                    static_cast<uint32_t>(GetCurrentProcessId()), 0 });
        m_readyOk = true;
        m_isReady.store(true, std::memory_order_release);
        if (m_onReady) m_onReady();
        return true;
    }

    bool TerminalLink::EnsureReadySlow()
    {
        if (!m_header || m_stopping.load(std::memory_order_acquire)) return false;
        std::string error;
        if (WaitReady(error)) return true;
        Fail(error);
        return false;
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
        while (!m_stopping.load(std::memory_order_acquire))
        {
            FetchAdd(m_header->terminalHeartbeat, 1);
            if (WaitForSingleObject(m_process, kWatchPeriodMs) == WAIT_OBJECT_0)
            {
                EngineEnded("unexpectedly");
                return;
            }
            // Counted in our own ticks: when the machine sleeps, both sides stop and nothing looks frozen after.
            const uint32_t beat = LoadRelaxed(m_header->engineHeartbeat);
            stillTicks          = beat == lastBeat ? stillTicks + 1 : 0;
            lastBeat            = beat;
            if (timeoutTicks && stillTicks >= timeoutTicks && !m_stopping.load(std::memory_order_acquire))
            {
                Fail(Format("the engine's heartbeat stood still for %u ms (hung engine)", stillTicks * kWatchPeriodMs));
                return;
            }
        }
    }
}
