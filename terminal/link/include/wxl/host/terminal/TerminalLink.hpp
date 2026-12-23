// The terminal's end of the link (wxl_docs: host/architecture/lifecycle.md): creates the section and the events, starts the engine
// suspended in a kill-on-close job object (the engine dies with the client: no orphan), waits for the
// handshake, then runs two threads:
//   receiver: drains the engine's rings and calls OnMessage handlers;
//   watch:    heartbeat, the engine's life (its process), its pauses (its heartbeat).
// An engine whose heartbeat stands still while its process lives is paused: waited for, and given up after
// kPauseGiveUpFactor heartbeat timeouts without a beat. Any end of the engine that the terminal did not ask for
// goes to the fatal handler, once: there is no fallback path. The extension's handler stops the game through the client's error path; tests record it.
//
// No WarcraftXL SDK here: the same library serves the extension (x86), the integration tests and LinkBench
// (x86 and x64).
//
// API used by the bridges (file reads):
//   Call(kind, request, size, onReply)   synchronous call from any thread (a slot per call, 32 slots);
//                                        onReply(const CallReply&) sees the inline reply and the arena data
//                                        in place, before the lease is released;
//   CallCopy(...)                        the same, copying the reply and the data into the caller's buffers;
//   Post(message)                        fire-and-forget message to the engine, from any thread;
//   OnMessage(id, fn)                    messages from the engine, on the receiver thread.
//
// Early launch: Launch() starts the engine without waiting for it (the CreateProcessW call itself runs
// on a launch thread, because a cold engine can spend seconds in it: the antivirus' check of the image), and the
// handshake is awaited at the first real need: WaitReady(), or any Call / CallCopy / Post / FrameBegin / FrameEnd,
// from whichever thread comes first. Start() = Launch() + WaitReady(). A failure at that point (no engine, refused,
// crashed at start, timeout) goes to the fatal handler, as any other end of the engine: no fallback.

#pragma once

#include "wxl/host/protocol/PluginOpcodes.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/transport/Endpoint.hpp"
#include "wxl/host/transport/Security.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace wxl::host::terminal
{
    struct StartOptions
    {
        std::wstring enginePath;                 ///< wxl-host64.exe
        std::wstring logPath;                    ///< the engine's log file (empty: stderr)
        std::wstring errorsDir;                  ///< where the engine writes a minidump when it crashes
        std::wstring extraArguments;             ///< appended to the command line (tests: --workers 2)
        /// 30 s: an 8.4 s start was measured before main() on a freshly built engine (the loader and the
        /// antivirus scan; wxl_docs: host/architecture/lifecycle.md#cold-start).
        uint32_t     handshakeTimeoutMs = 30000;
        uint32_t     heartbeatTimeoutMs = 5000;  ///< a peer silent this long, alive, is paused; 12 times it, given up; 0 = never
        uint32_t     forcedSpin         = 0;     ///< 0 = the engine decides, else SpinLevel + 1
        uint32_t     arenaBytes         = transport::kArenaBytes;
        bool         startReceiver      = true;  ///< false: the caller drains ReceiverInbox itself (bench)
    };

    /// Where the engine's start spent its time; every figure in ms from the Launch() call.
    struct LaunchTimes
    {
        double createCallMs = 0;  ///< the CreateProcessW call (on the launch thread)
        double createdAtMs  = 0;  ///< the engine process' creation time (GetProcessTimes)
        double resumedAtMs  = 0;  ///< its first thread resumed (in the job)
        double readyAtMs    = 0;  ///< the engine set the ready event (handshake answered)
        double neededAtMs   = 0;  ///< the first real need (WaitReady or the first call)
        double waitedMs     = 0;  ///< how long that first need was blocked by the engine (0: the engine was there first)
    };

    using FatalHandler      = std::function<void(const char* reason)>;
    using MessageHandler    = std::function<void(const transport::RecordView&)>;
    using PluginMessageFn   = void(__cdecl*)(void* user, uint16_t id, const void* payload, uint32_t bytes);

    class TerminalLink
    {
    public:
        TerminalLink() = default;
        TerminalLink(const TerminalLink&)            = delete;
        TerminalLink& operator=(const TerminalLink&) = delete;
        ~TerminalLink();

        /// Called once, from the thread that sees the engine end (the watch thread, or a caller whose call
        /// found the engine dead). Set before Start.
        void OnFatal(FatalHandler handler) { m_fatal = std::move(handler); }
        /// Called on the watch thread when the engine's heartbeat has stood still for the timeout while its process
        /// lives (paused, with how long in ms), and when it beats again (not paused, with how long the pause was).
        /// Set before Start.
        void OnEnginePause(std::function<void(bool paused, uint32_t stillMs)> handler) { m_onPause = std::move(handler); }
        void OnMessage(protocol::MessageId id, MessageHandler handler);
        /// Registers a wait-free callback for x64-to-x86 messages in [kPluginSlotBase..kPluginOpcodeMax].
        bool OnPluginMessage(uint16_t id, PluginMessageFn fn, void* user);
        /// Synchronously requests the x64 host process to load a companion x64 plugin DLL. `settings` is the plugin's
        /// settings, UTF-8 "key=value" lines, at most protocol::plugins::kMaxPluginSettingsBytes (empty for none): a block
        /// that fits the call's payload travels in it, a larger one goes ahead in a ring message the load waits for.
        /// `expectedProtocol` is the protocol version the caller expects of the plugin; a plugin that declares another
        /// fails the load, with both versions in `error`.
        bool LoadPlugin(const char* dllPathUtf8, std::string_view settings, uint32_t expectedProtocol, std::string& error,
                        uint32_t timeoutMs = 10000);
        /// Replaces all the settings of a loaded plugin, named as it declares itself, by posting a message: the plugin's
        /// OnSettings runs on the x64 ingest thread. False with the reason when the name or the block is invalid or
        /// the message could not be posted.
        bool UpdatePluginSettings(std::string_view pluginName, std::string_view settings, std::string& error);
        /// Called once, by the thread whose WaitReady brought the link up, after the Hello. Set before Launch.
        void OnReady(std::function<void()> handler) { m_onReady = std::move(handler); }

        /// Starts the engine and waits for the handshake. False with the reason (no engine, refused, crashed
        /// at start, timeout); the caller stops the game with it.
        bool Start(const StartOptions& options, std::string& error) { return Launch(options, error) && WaitReady(error); }

        /// Creates the section, the events and the job, then starts the engine on a launch thread and returns
        /// at once. False only for what fails here (the section, an event, the job, the launch thread).
        bool Launch(const StartOptions& options, std::string& error);

        /// Waits for the launch thread and the handshake, then starts the link's threads and says Hello (which
        /// claims ring 0 for the calling thread). Called once; later calls return the first outcome. False with the
        /// reason; the job is ended.
        bool WaitReady(std::string& error);

        /// WaitReady for the calls: a failure goes to the fatal handler (once) and the call is not sent.
        bool EnsureReady()
        {
            return m_isReady.load(std::memory_order_acquire) || EnsureReadySlow();
        }
        bool Ready() const { return m_isReady.load(std::memory_order_acquire); }
        const LaunchTimes& Times() const { return m_times; }

        /// Normal stop: Shutdown to the engine, waits for it (2 s), then ends the job.
        void Stop();

        /// Messages to the engine, from any thread.
        bool Post(uint16_t id, const void* payload, uint32_t size) { return EnsureReady() && m_out.Post(id, payload, size); }
        template <class Message>
        bool Post(const Message& message)
        {
            return EnsureReady() && m_out.Post(message);
        }
        transport::Outbox& Out() { return m_out; }

        /// Synchronous call; see transport::SlotClient::Call. A dead engine goes to the fatal handler.
        template <class OnReply>
        transport::CallStatus Call(uint32_t kind, const void* request, uint32_t size, OnReply&& onReply, uint32_t timeoutMs = 10000)
        {
            if (!EnsureReady()) return transport::CallStatus::NotStarted;
            const transport::CallStatus status = m_slots.Call(kind, request, size, static_cast<OnReply&&>(onReply), timeoutMs);
            if (status == transport::CallStatus::PeerDied) EngineEnded("during a call");
            return status;
        }
        transport::CallStatus CallCopy(uint32_t kind, const void* request, uint32_t size, void* reply, uint32_t replyCap,
                                       uint32_t* replySize, void* data, uint32_t dataCap, uint32_t* dataBytes, uint32_t timeoutMs = 10000)
        {
            if (!EnsureReady()) return transport::CallStatus::NotStarted;
            const transport::CallStatus status =
                m_slots.CallCopy(kind, request, size, reply, replyCap, replySize, data, dataCap, dataBytes, timeoutMs);
            if (status == transport::CallStatus::PeerDied) EngineEnded("during a call");
            return status;
        }

        /// What the client is doing (the engine's spin level follows it).
        void SetActivity(transport::Activity activity);
        /// FrameBegin / FrameEnd: messages to the engine and the live frame fields of the header.
        void FrameBegin(uint32_t frame, uint32_t dtMicros);
        void FrameEnd(uint32_t frame);

        /// The bench changes the spin level live (0 = automatic).
        void ForceSpin(uint32_t forcedSpin) { transport::StoreRelease(m_header->forcedSpin, forcedSpin); }

        transport::Inbox&         ReceiverInbox() { return m_in; }
        transport::SectionHeader& Header() { return *m_header; }
        void*                     Base() { return m_section.Base(); }
        HANDLE                    EngineProcess() const { return m_process; }
        uint32_t                  EnginePid() const { return m_enginePid; }
        /// From Launch() to the engine's ready event (the engine's own start, whoever waited for it).
        double                    HandshakeMillis() const { return m_times.readyAtMs; }
        bool                      Running() const { return m_header != nullptr && !m_stopping.load(std::memory_order_acquire); }

        /// Reports the engine's end (reason, exit code, its fault text) to the fatal handler, once.
        void EngineEnded(const char* when);

    private:
        bool EnsureReadySlow();
        void LaunchThread(std::wstring command, std::wstring directory);
        void ReceiverLoop();
        void WatchLoop();
        void Fail(const std::string& reason);

        transport::UserOnlySecurity m_security;
        transport::MappedSection    m_section;
        transport::SectionHeader*   m_header = nullptr;
        transport::Event            m_consumerEvents[transport::kConsumerCount];
        transport::Event            m_slotEvents[transport::kSyncSlots];
        transport::Event            m_ready;
        transport::Outbox           m_out;
        transport::Inbox            m_in;
        transport::SlotClient       m_slots;
        HANDLE                      m_job       = nullptr;
        HANDLE                      m_process   = nullptr;
        uint32_t                    m_enginePid = 0;
        StartOptions                m_options;
        LaunchTimes                 m_times;
        int64_t                     m_launchQpc = 0;
        uint64_t                    m_launchFileTime = 0;
        std::thread                 m_launchThread;
        HANDLE                      m_cancelLaunch = nullptr;  ///< Stop() before anyone waited: ends the launch's wait
        DWORD                       m_launchWait   = WAIT_FAILED;  ///< the launch thread's handshake wait, read after the join
        std::string                 m_launchError;   ///< written by the launch thread, read after the join
        std::mutex                  m_readyLock;
        std::atomic<bool>           m_isReady{ false };
        bool                        m_readyDone = false;  ///< WaitReady ran (under m_readyLock)
        bool                        m_readyOk   = false;
        std::string                 m_readyError;

        std::vector<MessageHandler> m_handlers;
        struct PluginMsgSlot
        {
            std::atomic<PluginMessageFn> fn{ nullptr };
            void*                        user = nullptr;
        };
        std::array<PluginMsgSlot, protocol::plugins::kPluginSlotCount> m_pluginHandlers;
        SRWLOCK                                                        m_pluginRegLock = SRWLOCK_INIT;
        FatalHandler                m_fatal;
        std::function<void()>       m_onReady;
        std::function<void(bool, uint32_t)> m_onPause;
        std::atomic<bool>           m_fatalOnce{ false };
        std::atomic<bool>           m_stopping{ false };
        std::thread                 m_receiverThread;
        std::thread                 m_watchThread;
    };
}
