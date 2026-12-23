// The shared section between the terminal (x86) and the engine (x64): its fixed layout and object names.
//
// The terminal creates the section (pagefile-backed, SEC_RESERVE) and every event; the engine opens them.
// Offsets only, never pointers. Each field has one writer, named in its comment. wxl_docs: host/architecture/shared-section.md#one-writer-per-field.
//
// Layout version 2:
//   header (8 KiB): identity, ring table, doorbells, live states, fault texts
//   rings: per producer thread and per direction (kRingPlan), a 4 KiB control page then the data
//   synchronous slots (kSyncSlots x 4 KiB)
//   arena release table (one word per arena page)
//   data arena (64 KiB aligned): large payloads, Arena.hpp

#pragma once

#include "wxl/host/protocol/Protocol.gen.hpp"
#include "wxl/host/transport/Arena.hpp"
#include "wxl/host/transport/Ring.hpp"
#include "wxl/host/transport/Wake.hpp"

#include <cstddef>
#include <cstdint>
#include <cwchar>

namespace wxl::host::transport
{
    inline constexpr uint32_t kMagic         = 0x4C48534Du;  ///< "MSHL"
    inline constexpr uint32_t kLayoutVersion = 2;
    inline constexpr uint32_t kSectionBytes  = 64u << 20;     ///< reserved; wxl_docs: host/architecture/design-decisions.md#decisions
    inline constexpr uint32_t kHeaderBytes   = 8192;
    inline constexpr uint32_t kMaxRings      = 32;            ///< one doorbell bit each
    inline constexpr uint32_t kSyncSlots     = 32;            ///< one doorbell bit each; estimated count
    inline constexpr uint32_t kFaultChars    = 1024;
    /// A peer silent for this many heartbeat timeouts in a row, its process alive, is given up: 60 s with the 5 s timeout.
    inline constexpr uint32_t kPauseGiveUpFactor = 12;
    inline constexpr uint32_t kArenaBytes    = 32u << 20;     ///< Estimated: half the section; largest single lease

    enum class PeerState : uint32_t
    {
        None     = 0,
        Starting = 1,
        Ready    = 2,  ///< handshake accepted
        Refused  = 3,  ///< handshake refused: see refuse
        Stopping = 4,
        Stopped  = 5,
        Failed   = 6,  ///< fatal error: see the fault text
    };

    enum class Refuse : uint32_t
    {
        None          = 0,
        BadMagic      = 1,
        LayoutVersion = 2,
        Protocol      = 3,  ///< major, minor or schema fingerprint differ
        Section       = 4,  ///< the section is malformed (offsets, sizes)
    };

    /// What the terminal is doing; the engine reads it to choose its spin level.
    enum class Activity : uint32_t
    {
        Active     = 0,  ///< in the world or the glue screens, drawing frames
        Background = 1,  ///< window inactive or minimized
        Loading    = 2,  ///< a loading screen
    };

    /// Consumers: each has a doorbell in the header and an event named "<section>-c<index>".
    enum class Consumer : uint32_t
    {
        EngineIngest     = 0,  ///< the engine thread that reads the terminal's rings
        EngineRequests   = 1,  ///< the engine thread that serves the synchronous slots (bit = slot)
        TerminalReceiver = 2,  ///< the terminal thread that reads the engine's rings
    };
    inline constexpr uint32_t kConsumerCount = 3;

    struct RingEntry
    {
        uint32_t offset;    ///< of its RingControl; the data follows at offset + kRingControlPage
        uint32_t capacity;  ///< data bytes, a power of two
        uint32_t producer;  ///< protocol::Sender
        uint32_t consumer;  ///< Consumer
    };
    static_assert(sizeof(RingEntry) == 16);
    inline constexpr uint32_t kRingControlPage = 4096;

    // The live blocks sit on their own cache lines on purpose: the padding warning says just that.
#pragma warning(push)
#pragma warning(disable : 4324)
    /// Fixed-size header at offset 0.
    struct SectionHeader
    {
        // Written by the terminal before it starts the engine, then read-only.
        uint32_t  magic;
        uint32_t  layoutVersion;
        uint32_t  protocolMajor;
        uint32_t  protocolMinor;
        uint64_t  schemaHash;
        uint32_t  sectionBytes;
        uint32_t  committedBytes;
        uint32_t  terminalPid;
        uint32_t  ringCount;
        uint32_t  syncOffset;
        uint32_t  syncSlotCount;
        uint32_t  arenaOffset;
        uint32_t  arenaBytes;
        uint32_t  releaseOffset;       ///< arena release table, one uint32_t per arena page
        uint32_t  forcedSpin;          ///< 0 = automatic, else SpinLevel + 1 (bench, setting); the terminal may change it live
        uint32_t  heartbeatTimeoutMs;  ///< a peer silent this long, its process alive, is said paused, and given up kPauseGiveUpFactor times later; 0 = never
        uint32_t  terminalPad0;
        RingEntry rings[kMaxRings];

        // Doorbells, one line each; written by producers (pending) and the consumer (the rest).
        Bell bells[kConsumerCount];

        // Terminal, live.
        alignas(64) uint32_t terminalState;  ///< PeerState
        uint32_t  terminalHeartbeat;          ///< +1 every 100 ms from the terminal's watch thread
        uint32_t  activity;                   ///< Activity
        uint32_t  terminalFrame;              ///< last frame number begun
        uint32_t  inFrame;                    ///< 1 between FrameBegin and FrameEnd
        uint32_t  terminalPad1[11];

        // Engine, live.
        alignas(64) uint32_t engineState;    ///< PeerState
        uint32_t  engineHeartbeat;            ///< +1 every 100 ms from the engine's watch thread
        uint32_t  enginePid;
        uint32_t  refuse;                     ///< Refuse
        uint32_t  engineProtocolMajor;
        uint32_t  engineProtocolMinor;
        uint64_t  engineSchemaHash;
        uint32_t  spinLevel;                  ///< SpinLevel, chosen by the engine, followed by the terminal
        uint32_t  enginePad1[7];

        // Fault texts, UTF-8, each written once by its side before it dies.
        alignas(64) char terminalFault[kFaultChars];
        char      engineFault[kFaultChars];
    };
#pragma warning(pop)
    static_assert(sizeof(SectionHeader) <= kHeaderBytes);
    static_assert(offsetof(SectionHeader, schemaHash) == 16);
    static_assert(offsetof(SectionHeader, rings) == 72);
    static_assert(offsetof(SectionHeader, bells) == 640);
    static_assert(offsetof(SectionHeader, terminalState) == 832);
    static_assert(offsetof(SectionHeader, engineState) == 896);
    static_assert(offsetof(SectionHeader, engineSchemaHash) == 920);
    static_assert(offsetof(SectionHeader, terminalFault) == 960);
    static_assert(offsetof(SectionHeader, engineFault) == 960 + kFaultChars);

    /// One synchronous request slot (wxl_docs: host/architecture/sync-requests.md). A terminal thread owns it for one call.
    struct alignas(64) SyncSlot
    {
        // Terminal line.
        uint32_t requestSeq;   ///< bumped when a request is ready
        uint32_t kind;         ///< protocol::MessageId of the request
        uint32_t requestSize;
        uint32_t waiting;      ///< 1 while the terminal thread sleeps on its slot's event
        uint32_t owner;        ///< terminal thread id holding the slot, 0 = free (CAS)
        uint32_t terminalPad0;
        int64_t  postedQpc;    ///< QueryPerformanceCounter when the request was posted (0: not set), for
                               ///< the engine's wait measures; QPC is one clock for every process
        uint32_t terminalPad[8];
        // Engine line.
        uint32_t replySeq;     ///< set to requestSeq once the reply is written
        uint32_t status;       ///< CallStatus or a request-specific code
        uint32_t replySize;    ///< inline reply bytes
        uint32_t enginePad0;
        Lease    data;         ///< data in the arena (tag 0 = none)
        uint32_t enginePad[8];
        uint8_t  request[1984];
        uint8_t  reply[1984];
    };
    /// 4 KiB per slot: a request holds a 512-byte path, flags and tokens with room to spare; a small file
    /// (a DBC field read, a few bytes to a few hundred) comes back inline, without an arena lease.
    static_assert(sizeof(SyncSlot) == 4096);
    static_assert(offsetof(SyncSlot, postedQpc) == 24);
    static_assert(offsetof(SyncSlot, replySeq) == 64);
    static_assert(offsetof(SyncSlot, data) == 80);
    static_assert(offsetof(SyncSlot, request) == 128);
    static_assert(offsetof(SyncSlot, reply) == 2112);
    inline constexpr uint32_t kSlotPayload = 1984;

    /// Status of a call, as the terminal sees it. Request-specific codes start at 16.
    enum class CallStatus : uint32_t
    {
        Ok          = 0,
        Unknown     = 1,  ///< no handler for this kind on the engine
        BadRequest  = 2,  ///< the handler refused the request (size, fields)
        ArenaFull   = 3,  ///< the data did not fit in the arena in time
        PeerDied    = 4,  ///< the engine died during the call (terminal side only)
        TimedOut    = 5,  ///< no reply in time (terminal side only)
        TooLarge    = 6,  ///< request larger than kSlotPayload (terminal side only)
        NotStarted  = 7,  ///< the link is not up (terminal side only)
        Failed      = 8,  ///< the handler failed (I/O error...); details in the log
        FirstCustom = 16,
    };

    /// The ring plan of layout version 2: who writes and who reads each ring. Estimated sizes. Dedicated rings
    /// are claimed by the first threads that post (Endpoint.hpp, Outbox); the last ring of each direction is
    /// shared under a lock by any further thread.
    struct RingSpec
    {
        protocol::Sender producer;
        Consumer         consumer;
        uint32_t         capacity;
    };
    inline constexpr RingSpec kRingPlan[] = {
        { protocol::Sender::Terminal, Consumer::EngineIngest, 1u << 20 },      // 0: first thread (the client's main thread)
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },    // 1-6: other x86 threads
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },
        { protocol::Sender::Terminal, Consumer::EngineIngest, 256u << 10 },    // 7: shared, locked
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 1u << 20 },    // 8: first thread (the frame thread)
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 1u << 20 },    // 9-14: other engine threads
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 1u << 20 },
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 256u << 10 },
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 256u << 10 },
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 256u << 10 },
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 256u << 10 },
        { protocol::Sender::Engine, Consumer::TerminalReceiver, 256u << 10 },  // 15: shared, locked
    };
    inline constexpr uint32_t kRingPlanCount     = sizeof(kRingPlan) / sizeof(kRingPlan[0]);
    inline constexpr uint32_t kTerminalFirstRing = 0;
    inline constexpr uint32_t kTerminalRingCount = 8;
    inline constexpr uint32_t kEngineFirstRing   = 8;
    inline constexpr uint32_t kEngineRingCount   = 8;
    static_assert(kRingPlanCount <= kMaxRings);
    static_assert(kTerminalFirstRing + kTerminalRingCount == kEngineFirstRing);
    static_assert(kEngineFirstRing + kEngineRingCount == kRingPlanCount);

    /// Where layout version 2 puts everything; what the terminal commits.
    struct Layout
    {
        RingEntry rings[kRingPlanCount];
        uint32_t  syncOffset;
        uint32_t  releaseOffset;
        uint32_t  arenaOffset;
        uint32_t  arenaBytes;
        uint32_t  committedBytes;
    };

    constexpr Layout PlanLayout(uint32_t arenaBytes = kArenaBytes)
    {
        Layout   layout{};
        uint32_t offset = kHeaderBytes;
        for (uint32_t i = 0; i < kRingPlanCount; ++i)
        {
            const RingSpec& spec = kRingPlan[i];
            layout.rings[i] = { offset, spec.capacity, static_cast<uint32_t>(spec.producer), static_cast<uint32_t>(spec.consumer) };
            offset += kRingControlPage + spec.capacity;
        }
        layout.syncOffset = offset;
        offset += kSyncSlots * static_cast<uint32_t>(sizeof(SyncSlot));
        layout.releaseOffset = offset;
        offset += ((arenaBytes / kArenaPageBytes) * 4 + 4095) & ~4095u;
        offset = (offset + kArenaPageBytes - 1) & ~(kArenaPageBytes - 1);
        layout.arenaOffset    = offset;
        layout.arenaBytes     = arenaBytes;
        layout.committedBytes = offset + arenaBytes;
        return layout;
    }
    static_assert(PlanLayout().committedBytes <= kSectionBytes);

    /// Name of the section: "Local\wxl-host-<pid of the terminal>".
    inline void SectionName(wchar_t (&out)[96], uint32_t terminalPid)
    {
        std::swprintf(out, 96, L"Local\\wxl-host-%u", terminalPid);
    }

    /// Name of a consumer's event: "<section>-c<index>".
    inline void ConsumerEventName(wchar_t (&out)[128], const wchar_t* section, uint32_t consumer)
    {
        std::swprintf(out, 128, L"%s-c%u", section, consumer);
    }

    /// Name of a slot's event (the terminal thread waiting for its reply): "<section>-s<index>".
    inline void SlotEventName(wchar_t (&out)[128], const wchar_t* section, uint32_t slot)
    {
        std::swprintf(out, 128, L"%s-s%u", section, slot);
    }

    /// Name of the event the engine sets once it has answered the handshake: "<section>-ready".
    inline void ReadyEventName(wchar_t (&out)[128], const wchar_t* section)
    {
        std::swprintf(out, 128, L"%s-ready", section);
    }

    /// Writes the terminal part of a fresh header and resets every ring (the view is zeroed, committed).
    inline void InitHeader(SectionHeader& h, const Layout& layout, uint32_t terminalPid, uint32_t heartbeatTimeoutMs,
                           uint32_t forcedSpin, uint8_t* base)
    {
        h.magic              = kMagic;
        h.layoutVersion      = kLayoutVersion;
        h.protocolMajor      = protocol::kVersionMajor;
        h.protocolMinor      = protocol::kVersionMinor;
        h.schemaHash         = protocol::kSchemaHash;
        h.sectionBytes       = kSectionBytes;
        h.committedBytes     = layout.committedBytes;
        h.terminalPid        = terminalPid;
        h.ringCount          = kRingPlanCount;
        h.syncOffset         = layout.syncOffset;
        h.syncSlotCount      = kSyncSlots;
        h.arenaOffset        = layout.arenaOffset;
        h.arenaBytes         = layout.arenaBytes;
        h.releaseOffset      = layout.releaseOffset;
        h.forcedSpin         = forcedSpin;
        h.heartbeatTimeoutMs = heartbeatTimeoutMs;
        for (uint32_t i = 0; i < kRingPlanCount; ++i)
        {
            h.rings[i] = layout.rings[i];
            ResetRing(reinterpret_cast<RingControl*>(base + layout.rings[i].offset));
        }
        h.terminalState = static_cast<uint32_t>(PeerState::Starting);
    }

    /// Checks the terminal-written part of a header the engine has just mapped.
    inline Refuse Validate(const SectionHeader& h, uint32_t mappedBytes)
    {
        if (h.magic != kMagic) return Refuse::BadMagic;
        if (h.layoutVersion != kLayoutVersion) return Refuse::LayoutVersion;
        if (h.protocolMajor != protocol::kVersionMajor || h.protocolMinor != protocol::kVersionMinor ||
            h.schemaHash != protocol::kSchemaHash)
            return Refuse::Protocol;
        if (h.ringCount != kRingPlanCount || h.committedBytes > mappedBytes || h.syncSlotCount != kSyncSlots) return Refuse::Section;
        for (uint32_t i = 0; i < h.ringCount; ++i)
        {
            const RingEntry& r = h.rings[i];
            if (!IsValidCapacity(r.capacity) || r.offset < kHeaderBytes || (r.offset & 4095) != 0 ||
                static_cast<uint64_t>(r.offset) + kRingControlPage + r.capacity > h.committedBytes)
                return Refuse::Section;
        }
        if (h.syncOffset < kHeaderBytes || (h.syncOffset & 63) != 0 ||
            static_cast<uint64_t>(h.syncOffset) + h.syncSlotCount * sizeof(SyncSlot) > h.committedBytes)
            return Refuse::Section;
        if (h.arenaBytes < kArenaPageBytes || h.arenaBytes % kArenaPageBytes != 0 || h.arenaOffset % kArenaPageBytes != 0 ||
            static_cast<uint64_t>(h.arenaOffset) + h.arenaBytes > h.committedBytes ||
            static_cast<uint64_t>(h.releaseOffset) + (h.arenaBytes / kArenaPageBytes) * 4ull > h.arenaOffset)
            return Refuse::Section;
        return Refuse::None;
    }

    inline const char* RefuseName(Refuse refuse)
    {
        switch (refuse)
        {
        case Refuse::None: return "none";
        case Refuse::BadMagic: return "not a host section (magic)";
        case Refuse::LayoutVersion: return "section layout version differs";
        case Refuse::Protocol: return "protocol version or schema fingerprint differs";
        case Refuse::Section: return "malformed section (offsets or sizes)";
        }
        return "unknown";
    }

    inline uint8_t*     At(void* base, uint32_t offset) { return static_cast<uint8_t*>(base) + offset; }
    inline RingControl* RingAt(void* base, const RingEntry& r) { return reinterpret_cast<RingControl*>(At(base, r.offset)); }
    inline uint8_t*     RingData(void* base, const RingEntry& r) { return At(base, r.offset + kRingControlPage); }
    inline SyncSlot*    SlotAt(void* base, const SectionHeader& h, uint32_t i) { return reinterpret_cast<SyncSlot*>(At(base, h.syncOffset)) + i; }
    inline uint32_t*    ReleaseTable(void* base, const SectionHeader& h) { return reinterpret_cast<uint32_t*>(At(base, h.releaseOffset)); }
    inline Bell&        BellOf(SectionHeader& h, Consumer c) { return h.bells[static_cast<uint32_t>(c)]; }
}
