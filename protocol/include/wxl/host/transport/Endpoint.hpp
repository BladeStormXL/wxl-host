// The two ends of the transport, header-only so both architectures (and the in-process tests) share them:
//   Outbox:     a set of rings in one direction, one per producer thread (claimed at first post), plus a
//               shared ring under a lock for any further thread; rings the consumer's doorbell;
//   Inbox:      the consumer of one direction: waits on its doorbell, drains the rings whose bit is set;
//   SlotClient: the terminal's synchronous calls: one slot per calling thread for the call's duration;
//   SlotServer: the engine's side of the slots: takes the pending requests, writes the replies.
// Processes, threads and the handshake are not here: see engine/link (EngineLink) and terminal/link
// (TerminalLink). See wxl_docs: host/architecture/rings-and-wake.md, host/architecture/shared-section.md and
// host/architecture/sync-requests.md.

#pragma once

#include "wxl/host/transport/Arena.hpp"
#include "wxl/host/transport/Ring.hpp"
#include "wxl/host/transport/Section.hpp"
#include "wxl/host/transport/Wake.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace wxl::host::transport
{
    /// Producer side of one direction. Post may be called from any thread.
    class Outbox
    {
    public:
        static constexpr uint32_t kMaxLanes = 16;

        Outbox() = default;
        Outbox(const Outbox&)            = delete;
        Outbox& operator=(const Outbox&) = delete;

        /// rings [firstRing, firstRing + count) of the section; the last one is the shared ring.
        /// peer: the consumer's process (null in one process); a dead peer makes a blocked Post fail.
        void Init(void* base, SectionHeader& header, uint32_t firstRing, uint32_t count, Bell& bell, HANDLE event, HANDLE peer)
        {
            m_count = count < kMaxLanes ? count : kMaxLanes;
            for (uint32_t i = 0; i < m_count; ++i)
            {
                const RingEntry& r = header.rings[firstRing + i];
                m_lanes[i]         = RingWriter(RingAt(base, r), RingData(base, r), r.capacity);
                m_bits[i]          = 1u << (firstRing + i);
            }
            m_bell  = &bell;
            m_event = event;
            m_peer  = peer;
            m_id    = s_nextId.fetch_add(1, std::memory_order_relaxed) + 1;
            m_next.store(0, std::memory_order_relaxed);
        }

        bool Valid() const { return m_bell != nullptr; }

        /// Copies one message into the calling thread's ring and rings the consumer. Blocks while the ring is
        /// full (the consumer is behind), up to timeoutMs; false on timeout, on a dead peer, or when the
        /// payload is larger than the ring takes (MaxPayload).
        bool Post(uint16_t id, const void* payload, uint32_t size, uint32_t timeoutMs = 5000)
        {
            const uint32_t lane = Lane();
            Lock(lane);
            RingWriter& w  = m_lanes[lane];
            uint8_t*    at = Reserve(w, id, size, timeoutMs);
            if (at)
            {
                if (size) std::memcpy(at, payload, size);
                w.Commit();
            }
            Unlock(lane);
            if (at) BellRing(*m_bell, m_bits[lane], m_event);
            return at != nullptr;
        }

        template <class Message>
        bool Post(const Message& message, uint32_t timeoutMs = 5000)
        {
            return Post(static_cast<uint16_t>(Message::kId), &message, static_cast<uint32_t>(sizeof(Message)), timeoutMs);
        }

        /// Zero-copy post: fill(uint8_t* payload) writes the payload in the ring.
        template <class Fill>
        bool PostWith(uint16_t id, uint32_t size, Fill&& fill, uint32_t timeoutMs = 5000)
        {
            const uint32_t lane = Lane();
            Lock(lane);
            RingWriter& w  = m_lanes[lane];
            uint8_t*    at = Reserve(w, id, size, timeoutMs);
            if (at)
            {
                fill(at);
                w.Commit();
            }
            Unlock(lane);
            if (at) BellRing(*m_bell, m_bits[lane], m_event);
            return at != nullptr;
        }

        /// Largest payload of the calling thread's ring.
        uint32_t MaxPayload() { return m_lanes[Lane()].MaxPayload(); }

        /// Which ring the calling thread posts to (its index in this outbox); claims one on first use.
        uint32_t Lane()
        {
            for (auto& entry : t_lanes)
                if (entry.outbox == m_id) return entry.lane;
            uint32_t lane = m_next.fetch_add(1, std::memory_order_relaxed);
            if (lane >= m_count - 1) lane = m_count - 1;  // the shared ring
            for (auto& entry : t_lanes)
            {
                if (entry.outbox == 0)
                {
                    entry = { m_id, lane };
                    return lane;
                }
            }
            t_lanes[0] = { m_id, lane };  // more outboxes than cache entries on this thread: forget the oldest
            return lane;
        }

    private:
        struct LaneCache
        {
            uint32_t outbox;
            uint32_t lane;
        };

        bool Shared(uint32_t lane) const { return lane == m_count - 1; }
        void Lock(uint32_t lane)
        {
            if (Shared(lane)) AcquireSRWLockExclusive(&m_sharedLock);
        }
        void Unlock(uint32_t lane)
        {
            if (Shared(lane)) ReleaseSRWLockExclusive(&m_sharedLock);
        }

        uint8_t* Reserve(RingWriter& w, uint16_t id, uint32_t size, uint32_t timeoutMs)
        {
            if (size > w.MaxPayload()) return nullptr;
            if (uint8_t* at = w.Reserve(id, size)) return at;
            // Full: the consumer is behind. Back off (spin, then yield, then sleep) while the peer lives.
            w.CountFullWait();
            const DWORD start = GetTickCount();
            for (uint32_t round = 1;; ++round)
            {
                if (round < 64) CpuRelax();
                else if (round < 256) SwitchToThread();
                else Sleep(1);
                if (uint8_t* at = w.Reserve(id, size)) return at;
                if ((round & 63) == 0)
                {
                    if (m_peer && WaitForSingleObject(m_peer, 0) == WAIT_OBJECT_0) return nullptr;
                    if (timeoutMs != INFINITE && GetTickCount() - start >= timeoutMs) return nullptr;
                }
            }
        }

        inline static std::atomic<uint32_t> s_nextId{ 0 };
        inline static thread_local LaneCache t_lanes[4] = {};

        RingWriter            m_lanes[kMaxLanes];
        uint32_t              m_bits[kMaxLanes] = {};
        uint32_t              m_count           = 0;
        uint32_t              m_id              = 0;
        std::atomic<uint32_t> m_next{ 0 };
        SRWLOCK               m_sharedLock = SRWLOCK_INIT;
        Bell*                 m_bell       = nullptr;
        HANDLE                m_event      = nullptr;
        HANDLE                m_peer       = nullptr;
    };

    /// Consumer side of one direction. One thread only.
    class Inbox
    {
    public:
        void Init(void* base, SectionHeader& header, uint32_t firstRing, uint32_t count, Bell& bell, HANDLE event, HANDLE peer)
        {
            m_first = firstRing;
            m_count = count;
            for (uint32_t i = 0; i < count; ++i)
            {
                const RingEntry& r = header.rings[firstRing + i];
                m_readers[i]       = RingReader(RingAt(base, r), RingData(base, r), r.capacity);
            }
            m_bell  = &bell;
            m_event = event;
            m_peer  = peer;
        }

        bool Valid() const { return m_bell != nullptr; }

        /// Calls fn(const RecordView&) for every record of every ring whose bit was pending; returns the count.
        template <class Fn>
        uint32_t Drain(Fn&& fn)
        {
            uint32_t bits  = BellTake(*m_bell);
            uint32_t count = 0;
            while (bits)
            {
                unsigned long bit;
                _BitScanForward(&bit, bits);
                bits &= bits - 1;
                const uint32_t ring = bit - m_first;
                if (ring < m_count) count += m_readers[ring].Drain(fn);
            }
            return count;
        }

        /// Waits for a doorbell (spin with the budget, then the event). See BellWait.
        WaitOutcome Wait(SpinBudget& budget, uint32_t timeoutMs) { return BellWait(*m_bell, m_event, m_peer, budget, timeoutMs); }

        /// Wakes the consumer thread (to stop it): sets its event as a producer would.
        void Interrupt() { SetEvent(m_event); }

    private:
        RingReader m_readers[kMaxRings];
        uint32_t   m_first = 0;
        uint32_t   m_count = 0;
        Bell*      m_bell  = nullptr;
        HANDLE     m_event = nullptr;
        HANDLE     m_peer  = nullptr;
    };

    /// A reply as the calling terminal thread sees it, valid inside the Call callback only.
    struct CallReply
    {
        CallStatus     status;
        uint32_t       rawStatus;  ///< the engine's status word (request-specific codes >= FirstCustom)
        const uint8_t* inlineData;
        uint32_t       inlineSize;
        const uint8_t* data;       ///< arena bytes (nullptr when none); released after the callback
        uint32_t       dataBytes;
    };

    /// Terminal side of the synchronous slots. Call may be made from any thread, several at once.
    class SlotClient
    {
    public:
        /// slotEvents: kSyncSlots events, one per slot; requestsEvent: the engine requests thread's event.
        void Init(void* base, SectionHeader& header, HANDLE requestsEvent, const HANDLE* slotEvents, HANDLE peer)
        {
            m_base          = static_cast<uint8_t*>(base);
            m_header        = &header;
            m_requestsEvent = requestsEvent;
            for (uint32_t i = 0; i < kSyncSlots; ++i) m_slotEvents[i] = slotEvents[i];
            m_peer = peer;
        }

        bool Valid() const { return m_header != nullptr; }

        /// Sends a request and waits for its reply; onReply(const CallReply&) runs on the calling thread
        /// before the arena data is released. Returns the status.
        template <class OnReply>
        CallStatus Call(uint32_t kind, const void* request, uint32_t size, OnReply&& onReply, uint32_t timeoutMs = 10000)
        {
            if (!m_header) return CallStatus::NotStarted;
            if (size > kSlotPayload) return CallStatus::TooLarge;
            const uint32_t index = AcquireSlot();
            SyncSlot&      slot  = *SlotAt(m_base, *m_header, index);
            const uint32_t seq   = LoadRelaxed(slot.requestSeq) + 1;
            slot.kind            = kind;
            slot.requestSize     = size;
            if (size) std::memcpy(slot.request, request, size);
            slot.postedQpc       = Clock::Now();
            StoreRelease(slot.requestSeq, seq);
            BellRing(BellOf(*m_header, Consumer::EngineRequests), 1u << index, m_requestsEvent);

            t_budget.SetLevel(SpinLevelFromHeader());
            const WaitOutcome outcome =
                WaitForWord(slot.replySeq, seq, slot.waiting, m_slotEvents[index], m_peer, t_budget, timeoutMs);
            CallStatus status;
            if (outcome == WaitOutcome::PeerDied) status = CallStatus::PeerDied;
            else if (outcome == WaitOutcome::TimedOut) status = CallStatus::TimedOut;
            else
            {
                const uint32_t raw   = slot.status;
                status               = raw < static_cast<uint32_t>(CallStatus::FirstCustom) ? static_cast<CallStatus>(raw) : CallStatus::Ok;
                const Lease    lease = slot.data;
                CallReply      reply{ status, raw, slot.reply, slot.replySize < kSlotPayload ? slot.replySize : kSlotPayload,
                                      lease.tag ? m_base + lease.offset : nullptr, lease.tag ? lease.bytes : 0 };
                onReply(static_cast<const CallReply&>(reply));
                if (lease.tag) ReleaseLease(ReleaseTable(m_base, *m_header), m_header->arenaOffset, lease);
            }
            // A timed-out slot stays owned: the engine may still answer into it. It is lost, not reused.
            if (outcome != WaitOutcome::TimedOut) ReleaseSlot(index);
            return status;
        }

        /// Call that copies the inline reply into `reply` and the arena data into `data` (truncated to the
        /// capacities). *dataBytes receives the full size of the data.
        CallStatus CallCopy(uint32_t kind, const void* request, uint32_t size, void* reply, uint32_t replyCap,
                            uint32_t* replySize, void* data, uint32_t dataCap, uint32_t* dataBytes, uint32_t timeoutMs = 10000)
        {
            return Call(
                kind, request, size,
                [&](const CallReply& r) {
                    const uint32_t n = r.inlineSize < replyCap ? r.inlineSize : replyCap;
                    if (n) std::memcpy(reply, r.inlineData, n);
                    if (replySize) *replySize = r.inlineSize;
                    const uint32_t d = r.dataBytes < dataCap ? r.dataBytes : dataCap;
                    if (d) std::memcpy(data, r.data, d);
                    if (dataBytes) *dataBytes = r.dataBytes;
                },
                timeoutMs);
        }

    private:
        SpinLevel SpinLevelFromHeader() const
        {
            const uint32_t forced = m_header->forcedSpin;
            if (forced) return static_cast<SpinLevel>(forced - 1);
            return static_cast<SpinLevel>(LoadRelaxed(m_header->spinLevel));
        }

        uint32_t AcquireSlot()
        {
            const uint32_t self = GetCurrentThreadId();
            for (uint32_t round = 0;; ++round)
            {
                // Start from this thread's last slot: no sharing of lines between two callers.
                for (uint32_t k = 0; k < kSyncSlots; ++k)
                {
                    const uint32_t i    = (t_hint + k) % kSyncSlots;
                    SyncSlot&      slot = *SlotAt(m_base, *m_header, i);
                    if (LoadRelaxed(slot.owner) == 0 && CompareExchange(slot.owner, 0, self))
                    {
                        t_hint = i;
                        return i;
                    }
                }
                // More callers than slots at this instant: wait for one.
                if (round < 16) SwitchToThread();
                else Sleep(0);
            }
        }

        void ReleaseSlot(uint32_t index) { StoreRelease(SlotAt(m_base, *m_header, index)->owner, 0); }

        inline static thread_local uint32_t   t_hint = 0;
        inline static thread_local SpinBudget t_budget{};

        uint8_t*       m_base          = nullptr;
        SectionHeader* m_header        = nullptr;
        HANDLE         m_requestsEvent = nullptr;
        HANDLE         m_slotEvents[kSyncSlots] = {};
        HANDLE         m_peer = nullptr;
    };

    /// A pending request as the engine sees it. Complete it once, from any thread.
    struct SlotRequest
    {
        uint32_t       slot;
        uint32_t       seq;
        uint32_t       kind;
        uint32_t       size;
        const uint8_t* payload;  ///< valid until the request is completed
        uint32_t       caller = 0;     ///< the terminal thread that posted it (slot owner)
        int64_t        posted = 0;     ///< QPC when the terminal posted it (0: unknown)
        int64_t        drained = 0;    ///< QPC when the requests thread took it
    };

    /// Engine side of the synchronous slots.
    class SlotServer
    {
    public:
        void Init(void* base, SectionHeader& header, HANDLE requestsEvent, const HANDLE* slotEvents, HANDLE peer)
        {
            m_base   = static_cast<uint8_t*>(base);
            m_header = &header;
            m_event  = requestsEvent;
            for (uint32_t i = 0; i < kSyncSlots; ++i) m_slotEvents[i] = slotEvents[i];
            m_peer = peer;
            for (uint32_t i = 0; i < kSyncSlots; ++i) m_served[i] = LoadRelaxed(SlotAt(m_base, header, i)->replySeq);
        }

        /// Calls fn(const SlotRequest&) for every new request. The requests thread only.
        template <class Fn>
        uint32_t Drain(Fn&& fn)
        {
            uint32_t bits  = BellTake(BellOf(*m_header, Consumer::EngineRequests));
            uint32_t count = 0;
            while (bits)
            {
                unsigned long bit;
                _BitScanForward(&bit, bits);
                bits &= bits - 1;
                SyncSlot&      slot = *SlotAt(m_base, *m_header, bit);
                const uint32_t seq  = LoadAcquire(slot.requestSeq);
                if (seq == m_served[bit]) continue;
                m_served[bit] = seq;
                const uint32_t size = slot.requestSize < kSlotPayload ? slot.requestSize : kSlotPayload;
                fn(SlotRequest{ bit, seq, slot.kind, size, slot.request, LoadRelaxed(slot.owner), slot.postedQpc, Clock::Now() });
                ++count;
            }
            return count;
        }

        WaitOutcome Wait(SpinBudget& budget, uint32_t timeoutMs)
        {
            return BellWait(BellOf(*m_header, Consumer::EngineRequests), m_event, m_peer, budget, timeoutMs);
        }

        void Interrupt() { SetEvent(m_event); }

        /// Writes the reply of `request` and wakes its caller. inlineReply: up to kSlotPayload bytes;
        /// data: an arena lease (tag 0 = none). Any thread, once per request.
        void Complete(const SlotRequest& request, uint32_t status, const void* inlineReply, uint32_t inlineSize, const Lease& data)
        {
            SyncSlot& slot = *SlotAt(m_base, *m_header, request.slot);
            if (inlineSize > kSlotPayload) inlineSize = kSlotPayload;
            if (inlineSize) std::memcpy(slot.reply, inlineReply, inlineSize);
            slot.status    = status;
            slot.replySize = inlineSize;
            slot.data      = data;
            PublishWord(slot.replySeq, request.seq, slot.waiting, m_slotEvents[request.slot]);
        }

        /// Where to write a reply in place (up to kSlotPayload bytes), before CompleteInPlace.
        uint8_t* ReplyBuffer(const SlotRequest& request) { return SlotAt(m_base, *m_header, request.slot)->reply; }

        void CompleteInPlace(const SlotRequest& request, uint32_t status, uint32_t inlineSize, const Lease& data)
        {
            SyncSlot& slot = *SlotAt(m_base, *m_header, request.slot);
            slot.status    = status;
            slot.replySize = inlineSize > kSlotPayload ? kSlotPayload : inlineSize;
            slot.data      = data;
            PublishWord(slot.replySeq, request.seq, slot.waiting, m_slotEvents[request.slot]);
        }

    private:
        uint8_t*       m_base   = nullptr;
        SectionHeader* m_header = nullptr;
        HANDLE         m_event  = nullptr;
        HANDLE         m_slotEvents[kSyncSlots] = {};
        HANDLE         m_peer = nullptr;
        uint32_t       m_served[kSyncSlots] = {};
    };
}
