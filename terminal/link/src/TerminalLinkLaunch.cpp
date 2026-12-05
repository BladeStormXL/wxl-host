// SPDX-License-Identifier: GPL-3.0-or-later
// The terminal's end of the link (TerminalLink.hpp), its start: the shared section, the events and the job object, the
// engine's process started on a thread of its own, and the wait for the engine's handshake.

#include "wxl/host/terminal/TerminalLink.hpp"
#include "TerminalLinkInternal.hpp"

#include <atomic>
#include <cwchar>

namespace wxl::host::terminal
{
    using namespace wxl::host::transport;
    using namespace detail;

    namespace
    {
        uint64_t FileTimeNow()
        {
            FILETIME now;
            GetSystemTimePreciseAsFileTime(&now);
            return (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        }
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
}
