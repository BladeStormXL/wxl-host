// Waking a consumer across processes: a doorbell word per consumer, a short spin, then a named Event.
//
// The doorbell (Bell::pending) has one bit per ring (or per synchronous slot) the consumer serves. A
// producer publishes (release store of its ring's tail), then calls BellRing: full barrier, sets its bit
// if it is not set yet, and sets the consumer's Event only if the consumer said it sleeps. The consumer
// takes the bits with one exchange (BellTake) and drains those rings only: it never walks every ring.
//
// BellWait: spin on `pending` while the budget lasts; then store sleeping = 1, full barrier, check
// `pending` again, and only then wait on the Event (and on the peer process, so a dead peer never leaves a
// thread asleep). The producer does the mirror image (bit, full barrier, read `sleeping`): either the
// consumer sees the bit on its second check, or the producer sees the flag. No lost wake-up. WaitOnAddress
// cannot be used: it only wakes threads of the same process (Microsoft documentation of WaitOnAddress).
//
// The spin budget is a time, not a number of PAUSE instructions: PAUSE lasts about 10 cycles on older Intel
// cores and up to 140 on Skylake and later (Intel optimization reference manual, "Pause latency in Skylake
// microarchitecture"), so a count would mean different waits on different machines. wxl_docs: host/architecture/adaptive-spin.md.

#pragma once

#include "wxl/host/transport/Atomic.hpp"

#include <windows.h>

#include <cstdint>

namespace wxl::host::transport
{
    /// How long a consumer may spin before it sleeps; chosen by the engine (power, spare cores, activity)
    /// and published in the section header so the terminal follows the same level.
    enum class SpinLevel : uint32_t
    {
        Full  = 0,  ///< mains power, spare cores, the client in a frame
        Short = 1,  ///< few spare cores, or on battery
        None  = 2,  ///< battery saver, no spare core, the client idle
    };

    /// Spin budgets per level, in microseconds. Estimated; LinkBench measures what a wake costs after a sleep
    /// (the price the budget avoids) so they can be tuned.
    inline constexpr uint32_t kSpinFullMicros  = 50;
    inline constexpr uint32_t kSpinShortMicros = 5;

    constexpr uint32_t SpinCapMicros(SpinLevel level)
    {
        return level == SpinLevel::Full ? kSpinFullMicros : level == SpinLevel::Short ? kSpinShortMicros : 0;
    }

    inline const char* SpinLevelName(SpinLevel level)
    {
        return level == SpinLevel::Full ? "full" : level == SpinLevel::Short ? "short" : "none";
    }

    /// The performance counter.
    struct Clock
    {
        static int64_t Now()
        {
            LARGE_INTEGER value;
            QueryPerformanceCounter(&value);
            return value.QuadPart;
        }

        static int64_t Frequency()
        {
            static const int64_t frequency = [] {
                LARGE_INTEGER value;
                QueryPerformanceFrequency(&value);
                return value.QuadPart;
            }();
            return frequency;
        }

        static int64_t FromMicros(uint32_t micros) { return Frequency() * micros / 1000000; }
        static double ToMicros(int64_t ticks) { return static_cast<double>(ticks) * 1e6 / static_cast<double>(Frequency()); }
    };

    /// A consumer's adaptive spin budget: halves when spinning rarely pays, doubles back when it does,
    /// never above its level's cap. Estimated thresholds (1 in 4, 7 in 8 over 32 waits), the idea of adaptive
    /// mutexes, which tune their spin on the previous ones.
    class SpinBudget
    {
    public:
        void SetLevel(SpinLevel level)
        {
            const uint32_t cap = SpinCapMicros(level);
            if (cap == m_cap) return;
            m_cap     = cap;
            m_current = cap;
            m_tries = m_hits = 0;
        }

        uint32_t Micros() const { return m_current; }

        void Record(bool spinPaid)
        {
            if (m_cap == 0) return;
            m_hits += spinPaid ? 1u : 0u;
            if (++m_tries < 32) return;
            if (m_hits * 4 < m_tries) m_current = m_current > 1 ? m_current / 2 : 1;
            else if (m_hits * 8 >= m_tries * 7) m_current = m_current * 2 > m_cap ? m_cap : m_current * 2;
            m_tries = m_hits = 0;
        }

    private:
        uint32_t m_cap = 0xFFFFFFFFu, m_current = 0, m_tries = 0, m_hits = 0;
    };

    /// A named auto-reset Event, created (by the terminal) or opened (by the engine).
    class Event
    {
    public:
        Event() = default;
        explicit Event(HANDLE handle) : m_handle(handle) {}
        Event(const Event&)            = delete;
        Event& operator=(const Event&) = delete;
        Event(Event&& other) noexcept : m_handle(other.m_handle) { other.m_handle = nullptr; }
        Event& operator=(Event&& other) noexcept
        {
            if (this != &other)
            {
                Close();
                m_handle       = other.m_handle;
                other.m_handle = nullptr;
            }
            return *this;
        }
        ~Event() { Close(); }

        /// Fails (invalid) when the name exists already: never attach to an object someone else made.
        static Event Create(const wchar_t* name, SECURITY_ATTRIBUTES* security)
        {
            HANDLE handle = CreateEventW(security, FALSE, FALSE, name);
            if (handle && GetLastError() == ERROR_ALREADY_EXISTS)
            {
                CloseHandle(handle);
                handle = nullptr;
                SetLastError(ERROR_ALREADY_EXISTS);
            }
            return Event(handle);
        }

        static Event Open(const wchar_t* name) { return Event(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name)); }

        /// An unnamed event (tests in one process).
        static Event Local() { return Event(CreateEventW(nullptr, FALSE, FALSE, nullptr)); }

        bool   Valid() const { return m_handle != nullptr; }
        void   Set() const { SetEvent(m_handle); }
        HANDLE Handle() const { return m_handle; }

        void Close()
        {
            if (m_handle) CloseHandle(m_handle);
            m_handle = nullptr;
        }

    private:
        HANDLE m_handle = nullptr;
    };

    /// A consumer's doorbell, in the section header (one cache line per consumer).
    struct alignas(64) Bell
    {
        uint32_t pending;   ///< one bit per ring or slot with something new; producers set, the consumer takes
        uint32_t sleeping;  ///< 1 while the consumer waits on its Event (consumer only)
        uint32_t wakes;     ///< Events the producers had to set (statistics)
        uint32_t sleeps;    ///< times the consumer went to sleep (statistics, consumer only)
        uint32_t pad[12];
    };
    static_assert(sizeof(Bell) == 64);

    /// Producer, after publishing: flags `bits` and wakes the consumer if it sleeps.
    inline void BellRing(Bell& bell, uint32_t bits, HANDLE event)
    {
        FenceSeqCst();  // the tail store before the reads below
        if ((LoadRelaxed(bell.pending) & bits) != bits)
        {
            FetchOr(bell.pending, bits);
            FenceSeqCst();  // the bit before the read of `sleeping` (formal; the RMW is a full barrier on x86)
        }
        if (LoadRelaxed(bell.sleeping))
        {
            FetchAdd(bell.wakes, 1);
            SetEvent(event);
        }
    }

    /// Consumer: takes every pending bit (0 when nothing is new). Acquire: the rings' tails are read after.
    inline uint32_t BellTake(Bell& bell)
    {
        if (LoadRelaxed(bell.pending) == 0) return 0;
        return Exchange(bell.pending, 0);
    }

    enum class WaitOutcome : uint32_t
    {
        Spun,      ///< something came while spinning
        Woken,     ///< something came after sleeping
        TimedOut,  ///< nothing before the timeout
        PeerDied,  ///< the peer process ended
    };

    /// Consumer: waits until `pending` is not 0. `peer` (may be null) is the other process: its end ends the
    /// wait. `timeoutMs` bounds the sleep (INFINITE allowed).
    inline WaitOutcome BellWait(Bell& bell, HANDLE event, HANDLE peer, SpinBudget& budget, uint32_t timeoutMs)
    {
        if (LoadAcquire(bell.pending)) return WaitOutcome::Spun;
        if (const uint32_t micros = budget.Micros())
        {
            const int64_t deadline = Clock::Now() + Clock::FromMicros(micros);
            for (;;)
            {
                for (int i = 0; i < 16; ++i)
                {
                    CpuRelax();
                    if (LoadRelaxed(bell.pending))
                    {
                        budget.Record(true);
                        return WaitOutcome::Spun;
                    }
                }
                if (Clock::Now() >= deadline) break;
            }
            budget.Record(false);
        }

        StoreRelaxed(bell.sleeping, 1);
        FenceSeqCst();
        WaitOutcome outcome = WaitOutcome::Woken;
        if (!LoadRelaxed(bell.pending))
        {
            StoreRelaxed(bell.sleeps, LoadRelaxed(bell.sleeps) + 1);
            const HANDLE handles[2] = { event, peer };
            const DWORD  result     = WaitForMultipleObjects(peer ? 2 : 1, handles, FALSE, timeoutMs);
            if (result == WAIT_OBJECT_0 + 1) outcome = WaitOutcome::PeerDied;
            else if (result != WAIT_OBJECT_0 && !LoadAcquire(bell.pending)) outcome = WaitOutcome::TimedOut;
        }
        StoreRelaxed(bell.sleeping, 0);
        return outcome;
    }

    /// Waits until LoadAcquire(word) == expected, with the same spin-then-sleep handshake on `sleeping`
    /// (the synchronous slots: the terminal thread waits for its reply). The writer stores `word`, full
    /// barrier, reads `sleeping`, and sets `event` if it is set.
    inline WaitOutcome WaitForWord(uint32_t& word, uint32_t expected, uint32_t& sleeping, HANDLE event, HANDLE peer,
                                   SpinBudget& budget, uint32_t timeoutMs)
    {
        if (LoadAcquire(word) == expected) return WaitOutcome::Spun;
        if (const uint32_t micros = budget.Micros())
        {
            const int64_t deadline = Clock::Now() + Clock::FromMicros(micros);
            for (;;)
            {
                for (int i = 0; i < 16; ++i)
                {
                    CpuRelax();
                    if (LoadAcquire(word) == expected)
                    {
                        budget.Record(true);
                        return WaitOutcome::Spun;
                    }
                }
                if (Clock::Now() >= deadline) break;
            }
            budget.Record(false);
        }

        const HANDLE handles[2] = { event, peer };
        const DWORD  start      = GetTickCount();
        for (;;)
        {
            StoreRelaxed(sleeping, 1);
            FenceSeqCst();
            if (LoadAcquire(word) == expected) break;
            DWORD wait = INFINITE;
            if (timeoutMs != INFINITE)
            {
                const DWORD elapsed = GetTickCount() - start;
                if (elapsed >= timeoutMs)
                {
                    StoreRelaxed(sleeping, 0);
                    return LoadAcquire(word) == expected ? WaitOutcome::Woken : WaitOutcome::TimedOut;
                }
                wait = timeoutMs - elapsed;
            }
            const DWORD result = WaitForMultipleObjects(peer ? 2 : 1, handles, FALSE, wait);
            if (result == WAIT_OBJECT_0 + 1 && LoadAcquire(word) != expected)
            {
                StoreRelaxed(sleeping, 0);
                return WaitOutcome::PeerDied;
            }
        }
        StoreRelaxed(sleeping, 0);
        return WaitOutcome::Woken;
    }

    /// Writer side of WaitForWord: publish `value`, then wake the waiter if it sleeps.
    inline void PublishWord(uint32_t& word, uint32_t value, uint32_t& sleeping, HANDLE event)
    {
        StoreRelease(word, value);
        FenceSeqCst();
        if (LoadRelaxed(sleeping)) SetEvent(event);
    }
}
