// The engine's end of the link with the terminal (wxl_docs: host/architecture/lifecycle.md): opens the section the terminal made,
// answers the handshake, then runs three threads:
//   ingest:   the caller of RunIngest (the frame thread): drains the terminal's rings, calls OnMessage handlers;
//   requests: serves the synchronous slots, calls OnCall handlers;
//   watch:    heartbeat, the terminal's life (its process), its pauses (its heartbeat), power and the spin level.
// The engine stops when the terminal sends Shutdown or its process ends; it never outlives it. A terminal whose
// heartbeat stands still while its process lives is paused: the engine waits for it, and gives it up after
// kPauseGiveUpFactor heartbeat timeouts without a beat.
//
// API used by the subsystems (file reads):
//   OnMessage(id, fn(const RecordView&))   fire-and-forget messages from the terminal, on the ingest thread;
//   OnCall(kind, fn(const SlotRequest&))   synchronous calls; the handler must Complete* the request once,
//                                          from any thread (it may hand it to an I/O thread: Scheduler::SubmitIo);
//   AllocateLease(bytes, ...)              a run of arena pages to write large data into, sent with CompleteData;
//   Out()                                  messages to the terminal (Outbox), from any thread.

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
#include <string>
#include <thread>
#include <vector>

namespace wxl::host::link
{
    using MessageHandler  = std::function<void(const transport::RecordView&)>;
    using CallHandler     = std::function<void(const transport::SlotRequest&)>;
    using PluginMessageFn = void(__cdecl*)(void* user, uint16_t id, const void* payload, uint32_t bytes);
    using PluginCallFn    = void(__cdecl*)(void* user, const transport::SlotRequest& request);

    struct LinkStats
    {
        uint64_t messages = 0;  ///< records drained by the ingest thread
        uint64_t calls    = 0;  ///< requests served
        uint32_t frame    = 0;  ///< last FrameBegin
        uint32_t frames   = 0;  ///< FrameBegin received
    };

    class EngineLink
    {
    public:
        EngineLink() = default;
        EngineLink(const EngineLink&)            = delete;
        EngineLink& operator=(const EngineLink&) = delete;
        ~EngineLink();

        /// Opens the section and the events, checks the header. On a refusal the terminal is told
        /// (engineState Refused, refuse code, ready event) and false is returned with the reason.
        bool Open(const wchar_t* sectionName, uint32_t terminalPid, std::string& error);

        void OnMessage(protocol::MessageId id, MessageHandler handler);
        void OnCall(protocol::MessageId kind, CallHandler handler);

        /// Registers a wait-free plugin message handler for opcodes in [kPluginSlotBase..kPluginOpcodeMax].
        bool OnPluginMessage(uint16_t id, PluginMessageFn fn, void* user);
        /// Registers a wait-free plugin synchronous call handler for opcodes in [kPluginSlotBase..kPluginOpcodeMax].
        bool OnPluginCall(uint16_t kind, PluginCallFn fn, void* user);

        /// Called on the watch thread every second with (power changed, spin level); for the log.
        void OnSpinChange(std::function<void(transport::SpinLevel, transport::SpinLevel, const char*)> fn)
        {
            m_onSpin = std::move(fn);
        }

        /// Called on the watch thread when the terminal's heartbeat has stood still for the timeout while its process
        /// lives (paused, with how long in ms), and when it beats again (not paused, with how long the pause was); for
        /// the log. Set before Start.
        void OnTerminalPause(std::function<void(bool paused, uint32_t stillMs)> fn) { m_onPause = std::move(fn); }

        /// The thread plan decides the spin level (wxl_docs: host/architecture/adaptive-spin.md).
        void SetSpinInputs(int32_t spareCores) { m_spareCores = spareCores; }

        /// Says Ready, sets the ready event, starts the requests and watch threads.
        void Start();

        /// The ingest loop, on the calling thread, until Shutdown or the terminal's end. Returns the reason.
        std::string RunIngest();

        /// Asks every loop to end (any thread).
        void RequestStop(const char* reason);

        /// Writes the reason in the section (the terminal reports it), logs it, exits the process (code 3).
        [[noreturn]] void Fatal(const char* reason);

        // Replies to calls (any thread, once per request).
        void Complete(const transport::SlotRequest& request, uint32_t status, const void* reply = nullptr, uint32_t size = 0)
        {
            m_slots.Complete(request, status, reply, size, transport::Lease{});
        }
        template <class Reply>
        void CompleteWith(const transport::SlotRequest& request, const Reply& reply, uint32_t status = 0)
        {
            m_slots.Complete(request, status, &reply, static_cast<uint32_t>(sizeof(Reply)), transport::Lease{});
        }
        void CompleteData(const transport::SlotRequest& request, uint32_t status, const void* reply, uint32_t size,
                          const transport::Lease& data)
        {
            m_slots.Complete(request, status, reply, size, data);
        }
        /// The slot's inline reply buffer (kSlotPayload bytes): write the reply there, then CompleteInPlace.
        uint8_t* ReplyBuffer(const transport::SlotRequest& request) { return m_slots.ReplyBuffer(request); }
        void     CompleteInPlace(const transport::SlotRequest& request, uint32_t status, uint32_t size,
                                 const transport::Lease& data = {})
        {
            m_slots.CompleteInPlace(request, status, size, data);
        }

        /// A run of arena pages for `bytes` of data; waits (backing off) while the terminal releases older
        /// leases, up to timeoutMs. False when the arena stays full (CallStatus::ArenaFull) or the size exceeds
        /// MaxLeaseBytes (split the read).
        bool AllocateLease(uint32_t bytes, transport::Lease& lease, uint8_t*& data, uint32_t timeoutMs = 2000);
        uint32_t MaxLeaseBytes() const { return m_arena.MaxLeaseBytes(); }
        transport::ArenaAllocator& Arena() { return m_arena; }

        transport::Outbox&        Out() { return m_out; }
        transport::SectionHeader& Header() { return *m_header; }
        HANDLE                    TerminalProcess() const { return m_terminal; }
        LinkStats                 Stats() const;
        bool                      Stopping() const { return m_stop.load(std::memory_order_acquire); }

    private:
        void RequestsLoop();
        void WatchLoop();
        transport::SpinLevel CurrentSpin() const;

        transport::MappedSection  m_section;
        transport::SectionHeader* m_header   = nullptr;
        HANDLE                    m_terminal = nullptr;
        transport::Event          m_consumerEvents[transport::kConsumerCount];
        transport::Event          m_slotEvents[transport::kSyncSlots];
        transport::Event          m_ready;
        transport::Inbox          m_in;
        transport::Outbox         m_out;
        transport::SlotServer     m_slots;
        transport::ArenaAllocator m_arena;

        std::vector<MessageHandler> m_messages;  ///< by MessageId
        std::vector<CallHandler>    m_calls;     ///< by MessageId

        struct PluginMsgSlot
        {
            std::atomic<PluginMessageFn> fn{ nullptr };
            void*                        user = nullptr;
        };
        struct PluginCallSlot
        {
            std::atomic<PluginCallFn> fn{ nullptr };
            void*                     user = nullptr;
        };
        std::array<PluginMsgSlot, protocol::plugins::kPluginSlotCount>  m_pluginMessages;
        std::array<PluginCallSlot, protocol::plugins::kPluginSlotCount> m_pluginCalls;
        SRWLOCK                                                         m_pluginRegLock = SRWLOCK_INIT;

        std::function<void(transport::SpinLevel, transport::SpinLevel, const char*)> m_onSpin;
        std::function<void(bool, uint32_t)> m_onPause;
        int32_t m_spareCores = 0;

        std::thread           m_requestsThread;
        std::thread           m_watchThread;
        std::atomic<bool>     m_stop{ false };
        std::atomic<uint64_t> m_messageCount{ 0 };
        std::atomic<uint64_t> m_callCount{ 0 };
        std::atomic<uint32_t> m_frames{ 0 };
        std::atomic<int64_t>  m_lastFrameQpc{ 0 };
        std::string           m_stopReason;
        SRWLOCK               m_reasonLock = SRWLOCK_INIT;
    };
}
