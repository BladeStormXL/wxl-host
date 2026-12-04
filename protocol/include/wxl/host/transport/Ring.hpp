// Lock-free single-producer single-consumer byte ring, over memory it does not own: a block of the shared
// section between the terminal and the engine, or plain process memory (tests, the engine's log).
//
// Layout: a 256-byte control block (RingControl) then the data, a power-of-two number of bytes. The
// consumer owns `head`, the producer owns `tail`; they sit 128 bytes apart (two cache lines,
// wxl_docs: host/architecture/rings-and-wake.md#rings; the second line is a guess against adjacent-line
// prefetch). head and tail are free-running 32-bit byte counters: used = tail - head, modulo 2^32. Each side keeps a cached copy of the
// other's counter and reloads it only when the ring looks full (or empty), which keeps the shared lines
// quiet: the classic design.
//
// A record is an 8-byte RecordHeader then its payload, padded to 8 bytes. A record never wraps: when it
// does not fit before the end, a padding record (id 0) fills the end and the record starts at offset 0.
// Waking the consumer is not the ring's job: see Wake.hpp (doorbell) and Endpoint.hpp (Outbox, Inbox).

#pragma once

#include "wxl/host/transport/Atomic.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace wxl::host::transport
{
    /// Shared control block of one ring. Both sides compile this layout; offsets are asserted below.
    struct alignas(64) RingControl
    {
        // Consumer line.
        uint32_t head;  ///< bytes consumed (free-running)
        uint32_t consumerPad[31];
        // Producer line, 128 bytes after the consumer's.
        uint32_t tail;  ///< bytes published (free-running)
        uint32_t fullWaits;  ///< times the producer found the ring full (statistics, producer only)
        uint32_t producerPad[30];
    };
    static_assert(sizeof(RingControl) == 256);
    static_assert(alignof(RingControl) == 64);
    static_assert(offsetof(RingControl, head) == 0);
    static_assert(offsetof(RingControl, tail) == 128);
    static_assert(offsetof(RingControl, fullWaits) == 132);

    /// Header of every record. id 0 is padding up to the end of the ring.
    struct RecordHeader
    {
        uint16_t id;     ///< protocol::MessageId, or 0 for padding
        uint16_t seq;    ///< per-ring sequence number, low 16 bits (padding included), for diagnostics
        uint32_t bytes;  ///< record size in bytes, header included, a multiple of 8
    };
    static_assert(sizeof(RecordHeader) == 8);
    static_assert(offsetof(RecordHeader, id) == 0 && offsetof(RecordHeader, seq) == 2 && offsetof(RecordHeader, bytes) == 4);

    inline constexpr uint32_t kRecordAlign     = 8;
    /// Largest payload of one record: 64 KiB lets a bulk message (a file list, a batch of transforms) go in
    /// one record, and file data goes through the arena anyway (Arena.hpp). Estimated. A ring also refuses a record larger than half its capacity.
    inline constexpr uint32_t kMaxPayload      = 64u << 10;
    inline constexpr uint32_t kMinRingCapacity = 4096;

    constexpr uint32_t RecordBytes(uint32_t payload)
    {
        return (static_cast<uint32_t>(sizeof(RecordHeader)) + payload + (kRecordAlign - 1)) & ~(kRecordAlign - 1);
    }

    constexpr bool IsValidCapacity(uint32_t capacity)
    {
        return capacity >= kMinRingCapacity && (capacity & (capacity - 1)) == 0;
    }

    /// Largest payload a ring of `capacity` bytes takes in one record.
    constexpr uint32_t MaxPayloadFor(uint32_t capacity)
    {
        const uint32_t half = capacity / 2 - static_cast<uint32_t>(sizeof(RecordHeader));
        return half < kMaxPayload ? half : kMaxPayload;
    }

    /// The producer's end. One thread at a time.
    class RingWriter
    {
    public:
        RingWriter() = default;
        RingWriter(RingControl* control, uint8_t* data, uint32_t capacity)
            : m_control(control), m_data(data), m_mask(capacity - 1), m_capacity(capacity),
              m_maxPayload(MaxPayloadFor(capacity))
        {
            m_tail       = LoadRelaxed(control->tail);
            m_cachedHead = LoadAcquire(control->head);
        }

        bool Valid() const { return m_control != nullptr; }

        /// Reserves one record of `size` payload bytes and returns where its payload goes, or nullptr when
        /// the ring has no room (the consumer is behind) or the payload is too large. Commit publishes it;
        /// nothing else may be reserved in between.
        uint8_t* Reserve(uint16_t id, uint32_t size)
        {
            if (size > m_maxPayload || id == 0) return nullptr;
            const uint32_t bytes  = RecordBytes(size);
            const uint32_t offset = m_tail & m_mask;
            const uint32_t toEnd  = m_capacity - offset;
            const uint32_t need   = bytes <= toEnd ? bytes : bytes + toEnd;
            if (!HasRoom(need)) return nullptr;

            if (bytes > toEnd)
            {
                // Pad to the end; the record starts at offset 0. Unseen by the consumer until Commit.
                auto* pad  = reinterpret_cast<RecordHeader*>(m_data + offset);
                pad->id    = 0;
                pad->seq   = static_cast<uint16_t>(m_seq++);
                pad->bytes = toEnd;
                m_tail += toEnd;
            }
            auto* header  = reinterpret_cast<RecordHeader*>(m_data + (m_tail & m_mask));
            header->id    = id;
            header->seq   = static_cast<uint16_t>(m_seq++);
            header->bytes = bytes;
            m_reserved    = bytes;
            return reinterpret_cast<uint8_t*>(header + 1);
        }

        /// Publishes the reserved record (release store of the tail: its bytes are visible before it).
        void Commit()
        {
            m_tail += m_reserved;
            m_reserved = 0;
            StoreRelease(m_control->tail, m_tail);
        }

        /// Reserve, copy, Commit.
        bool TryWrite(uint16_t id, const void* payload, uint32_t size)
        {
            uint8_t* at = Reserve(id, size);
            if (!at) return false;
            if (size) std::memcpy(at, payload, size);
            Commit();
            return true;
        }

        template <class Message>
        bool TryWrite(const Message& message)
        {
            return TryWrite(static_cast<uint16_t>(Message::kId), &message, static_cast<uint32_t>(sizeof(Message)));
        }

        void CountFullWait() { StoreRelaxed(m_control->fullWaits, LoadRelaxed(m_control->fullWaits) + 1); }

        uint32_t Capacity() const { return m_capacity; }
        uint32_t MaxPayload() const { return m_maxPayload; }

    private:
        bool HasRoom(uint32_t need)
        {
            if (m_capacity - (m_tail - m_cachedHead) >= need) return true;
            m_cachedHead = LoadAcquire(m_control->head);
            return m_capacity - (m_tail - m_cachedHead) >= need;
        }

        RingControl* m_control    = nullptr;
        uint8_t*     m_data       = nullptr;
        uint32_t     m_mask       = 0;
        uint32_t     m_capacity   = 0;
        uint32_t     m_maxPayload = 0;
        uint32_t     m_tail       = 0;
        uint32_t     m_cachedHead = 0;
        uint32_t     m_reserved   = 0;
        uint32_t     m_seq        = 0;
    };

    /// One record as the consumer sees it.
    struct RecordView
    {
        uint16_t       id;
        uint16_t       seq;
        uint32_t       size;  ///< payload bytes, padded to 8
        const uint8_t* payload;

        template <class Message>
        const Message* As() const
        {
            return size >= sizeof(Message) ? reinterpret_cast<const Message*>(payload) : nullptr;
        }
    };

    /// The consumer's end. One thread only.
    class RingReader
    {
    public:
        RingReader() = default;
        RingReader(RingControl* control, uint8_t* data, uint32_t capacity)
            : m_control(control), m_data(data), m_mask(capacity - 1), m_capacity(capacity)
        {
            m_head       = LoadRelaxed(control->head);
            m_cachedTail = LoadAcquire(control->tail);
        }

        bool Valid() const { return m_control != nullptr; }

        /// Whether a record is published. Reads the producer's line only when the cached tail says empty.
        bool HasData()
        {
            if (m_cachedTail != m_head) return true;
            m_cachedTail = LoadAcquire(m_control->tail);
            return m_cachedTail != m_head;
        }

        /// The next record, padding skipped, or false when the ring is empty. Valid until Pop.
        bool Peek(RecordView& out)
        {
            while (HasData())
            {
                const auto* header = reinterpret_cast<const RecordHeader*>(m_data + (m_head & m_mask));
                const uint32_t bytes = header->bytes;
                if (header->id == 0)
                {
                    m_head += bytes;
                    continue;
                }
                out.id      = header->id;
                out.seq     = header->seq;
                out.size    = bytes - static_cast<uint32_t>(sizeof(RecordHeader));
                out.payload = reinterpret_cast<const uint8_t*>(header + 1);
                m_pending   = bytes;
                return true;
            }
            return false;
        }

        /// Releases the record Peek returned; the producer may overwrite it from now on.
        void Pop()
        {
            m_head += m_pending;
            m_pending = 0;
            StoreRelease(m_control->head, m_head);
        }

        /// Calls fn(const RecordView&) for every published record, releasing each after the call.
        /// Returns the number of records.
        template <class Fn>
        uint32_t Drain(Fn&& fn)
        {
            uint32_t   count = 0;
            RecordView view;
            while (Peek(view))
            {
                fn(view);
                Pop();
                ++count;
            }
            return count;
        }

        uint32_t FullWaits() const { return LoadRelaxed(m_control->fullWaits); }

    private:
        RingControl* m_control    = nullptr;
        uint8_t*     m_data       = nullptr;
        uint32_t     m_mask       = 0;
        uint32_t     m_capacity   = 0;
        uint32_t     m_head       = 0;
        uint32_t     m_cachedTail = 0;
        uint32_t     m_pending    = 0;
    };

    /// Puts a ring in a fresh state (both counters at 0). Only before either side uses it.
    inline void ResetRing(RingControl* control)
    {
        std::memset(control, 0, sizeof(RingControl));
    }
}
