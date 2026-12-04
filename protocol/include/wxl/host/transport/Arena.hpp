// The data arena: where large payloads (file data) cross between the processes without going through a ring.
//
// A region of the shared section cut into pages (kArenaPageBytes). The engine is the only allocator: it
// takes a run of contiguous pages (a lease), writes the data there (a decompressor or ReadFile can write in
// place: no copy on the engine side), and sends a small message or slot reply that names the lease
// {offset, bytes, tag}. The terminal reads the bytes in place (or copies them once into the client's
// buffer), then releases the lease by writing its tag in the release table at the lease's first page:
// one 32-bit store, the terminal being that word's only writer while the lease lives. The engine reclaims
// lazily: before it allocates, it frees every outstanding lease whose release word holds its tag.
//
// Why not copy file data through the rings: a ring costs two copies (into the ring, out of it), cuts the
// data into records, and holds the producer while the consumer is slow. The arena costs at most one copy on
// each side, none on the engine's when the data is produced in place. Measured by LinkBench
// (wxl_docs: host/benchmark-results.md#large-payloads-engine-to-terminal-buffer-spin-full).
// Design: wxl_docs: host/architecture/data-arena.md#why-the-arena-rather-than-rings-or-writeprocessmemory.

#pragma once

#include "wxl/host/transport/Atomic.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace wxl::host::transport
{
    /// Estimated: 64 KiB, the allocation granularity of Windows; a 1 KiB file still takes a page, which is
    /// fine while leases live a few microseconds.
    inline constexpr uint32_t kArenaPageBytes = 64u << 10;

    /// A run of arena pages, as both sides name it. tag 0 = no lease.
    struct Lease
    {
        uint32_t offset;  ///< from the start of the section
        uint32_t bytes;   ///< bytes written by the engine (not rounded to pages)
        uint32_t tag;     ///< unique per allocation, never 0
        uint32_t pad;
    };
    static_assert(sizeof(Lease) == 16);

    /// The terminal side: release a lease once its bytes are no longer read.
    inline void ReleaseLease(uint32_t* releaseTable, uint32_t arenaOffset, const Lease& lease)
    {
        const uint32_t page = (lease.offset - arenaOffset) / kArenaPageBytes;
        StoreRelease(releaseTable[page], lease.tag);
    }

    /// The engine side: allocates leases. Thread-safe (a lock: an allocation is per file, not per byte).
    class ArenaAllocator
    {
    public:
        ArenaAllocator() = default;
        ArenaAllocator(const ArenaAllocator&)            = delete;
        ArenaAllocator& operator=(const ArenaAllocator&) = delete;

        /// base: the section view; arenaOffset/arenaBytes: the region; releaseTable: one word per page.
        void Init(uint8_t* base, uint32_t arenaOffset, uint32_t arenaBytes, uint32_t* releaseTable)
        {
            m_base         = base;
            m_arenaOffset  = arenaOffset;
            m_pageCount    = arenaBytes / kArenaPageBytes;
            m_releaseTable = releaseTable;
            m_used.assign((m_pageCount + 63) / 64, 0);
            m_outstanding.clear();
            m_cursor = 0;
            m_usedPages = m_peakPages = 0;
        }

        uint32_t PageCount() const { return m_pageCount; }
        uint32_t MaxLeaseBytes() const { return m_pageCount * kArenaPageBytes; }

        /// One try: reclaims what the terminal released, then looks for room. False when the arena is full.
        bool TryAllocate(uint32_t bytes, Lease& lease, uint8_t*& data)
        {
            const uint32_t pages = bytes == 0 ? 1 : (bytes + kArenaPageBytes - 1) / kArenaPageBytes;
            if (pages > m_pageCount) return false;
            AcquireSRWLockExclusive(&m_lock);
            ReclaimLocked();
            uint32_t first = FindRunLocked(pages);
            bool     ok    = first != kNone;
            if (ok)
            {
                SetRunLocked(first, pages, true);
                uint32_t tag = ++m_nextTag;
                if (tag == 0) tag = ++m_nextTag;
                m_outstanding.push_back({ first, pages, tag });
                m_usedPages += pages;
                if (m_usedPages > m_peakPages) m_peakPages = m_usedPages;
                m_cursor = first + pages == m_pageCount ? 0 : first + pages;
                lease    = { m_arenaOffset + first * kArenaPageBytes, bytes, tag, 0 };
                data     = m_base + lease.offset;
            }
            else
            {
                ++m_fullTries;
            }
            ReleaseSRWLockExclusive(&m_lock);
            return ok;
        }

        /// Frees a lease the engine never sent (an error after the allocation).
        void Cancel(const Lease& lease)
        {
            AcquireSRWLockExclusive(&m_lock);
            const uint32_t first = (lease.offset - m_arenaOffset) / kArenaPageBytes;
            for (size_t i = 0; i < m_outstanding.size(); ++i)
            {
                if (m_outstanding[i].first == first && m_outstanding[i].tag == lease.tag)
                {
                    FreeLocked(i);
                    break;
                }
            }
            ReleaseSRWLockExclusive(&m_lock);
        }

        struct Stats
        {
            uint32_t usedPages, peakPages, outstanding, fullTries;
        };
        Stats GetStats()
        {
            AcquireSRWLockShared(&m_lock);
            Stats s{ m_usedPages, m_peakPages, static_cast<uint32_t>(m_outstanding.size()), m_fullTries };
            ReleaseSRWLockShared(&m_lock);
            return s;
        }

    private:
        static constexpr uint32_t kNone = 0xFFFFFFFFu;

        struct Outstanding
        {
            uint32_t first, pages, tag;
        };

        bool PageUsed(uint32_t page) const { return (m_used[page >> 6] >> (page & 63)) & 1; }

        void SetRunLocked(uint32_t first, uint32_t pages, bool used)
        {
            for (uint32_t p = first; p < first + pages; ++p)
            {
                const uint64_t bit = 1ull << (p & 63);
                if (used) m_used[p >> 6] |= bit;
                else m_used[p >> 6] &= ~bit;
            }
        }

        /// Next fit from the cursor, then from 0: leases are short-lived and mostly freed in order.
        uint32_t FindRunLocked(uint32_t pages) const
        {
            for (int pass = 0; pass < 2; ++pass)
            {
                uint32_t       p   = pass == 0 ? m_cursor : 0;
                const uint32_t end = pass == 0 ? m_pageCount : m_cursor + pages - 1 < m_pageCount ? m_cursor + pages - 1 : m_pageCount;
                uint32_t       run = 0, start = p;
                for (; p < end; ++p)
                {
                    if (PageUsed(p))
                    {
                        run   = 0;
                        start = p + 1;
                        continue;
                    }
                    if (++run == pages) return start;
                }
            }
            return kNone;
        }

        void FreeLocked(size_t index)
        {
            const Outstanding o = m_outstanding[index];
            SetRunLocked(o.first, o.pages, false);
            m_usedPages -= o.pages;
            m_outstanding[index] = m_outstanding.back();
            m_outstanding.pop_back();
        }

        void ReclaimLocked()
        {
            for (size_t i = 0; i < m_outstanding.size();)
            {
                if (LoadAcquire(m_releaseTable[m_outstanding[i].first]) == m_outstanding[i].tag) FreeLocked(i);
                else ++i;
            }
        }

        SRWLOCK                  m_lock         = SRWLOCK_INIT;
        uint8_t*                 m_base         = nullptr;
        uint32_t*                m_releaseTable = nullptr;
        uint32_t                 m_arenaOffset  = 0;
        uint32_t                 m_pageCount    = 0;
        uint32_t                 m_cursor       = 0;
        uint32_t                 m_nextTag      = 0;
        uint32_t                 m_usedPages    = 0;
        uint32_t                 m_peakPages    = 0;
        uint32_t                 m_fullTries    = 0;
        std::vector<uint64_t>    m_used;
        std::vector<Outstanding> m_outstanding;
    };
}
