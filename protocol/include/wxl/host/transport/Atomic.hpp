// Atomic access to plain 32-bit fields of the shared section, and the CPU relax hint.
//
// Shared fields are plain, aligned uint32_t (fixed layout on both architectures) accessed through
// std::atomic_ref, which C++20 offers on both sides. An aligned 32-bit access is atomic on x86 (Intel SDM
// vol. 3A, "Guaranteed Atomic Operations"); counters are 32-bit and wrap, so the x86 side never needs a
// 64-bit atomic. Every ordering is explicit: nothing relies on x86's strong ordering (wxl_docs: host/architecture/windows-on-arm.md).

#pragma once

#include <atomic>
#include <cstdint>

#if defined(_M_IX86) || defined(_M_X64)
#include <immintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif

namespace wxl::host::transport
{
    inline uint32_t LoadRelaxed(const uint32_t& field)
    {
        return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(field)).load(std::memory_order_relaxed);
    }

    inline uint32_t LoadAcquire(const uint32_t& field)
    {
        return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(field)).load(std::memory_order_acquire);
    }

    inline void StoreRelaxed(uint32_t& field, uint32_t value)
    {
        std::atomic_ref<uint32_t>(field).store(value, std::memory_order_relaxed);
    }

    inline void StoreRelease(uint32_t& field, uint32_t value)
    {
        std::atomic_ref<uint32_t>(field).store(value, std::memory_order_release);
    }

    inline void StoreSeqCst(uint32_t& field, uint32_t value)
    {
        std::atomic_ref<uint32_t>(field).store(value, std::memory_order_seq_cst);
    }

    /// Sequentially consistent read-modify-writes: the doorbell (Wake.hpp) and the slot owners (Slots.hpp).
    inline uint32_t FetchOr(uint32_t& field, uint32_t value)
    {
        return std::atomic_ref<uint32_t>(field).fetch_or(value, std::memory_order_seq_cst);
    }

    inline uint32_t Exchange(uint32_t& field, uint32_t value)
    {
        return std::atomic_ref<uint32_t>(field).exchange(value, std::memory_order_seq_cst);
    }

    inline bool CompareExchange(uint32_t& field, uint32_t expected, uint32_t desired)
    {
        return std::atomic_ref<uint32_t>(field).compare_exchange_strong(expected, desired, std::memory_order_seq_cst);
    }

    inline uint32_t FetchAdd(uint32_t& field, uint32_t value)
    {
        return std::atomic_ref<uint32_t>(field).fetch_add(value, std::memory_order_acq_rel);
    }

    /// Full barrier: orders a store before a later load (the "sleeping" handshake of Wake.hpp).
    inline void FenceSeqCst() { std::atomic_thread_fence(std::memory_order_seq_cst); }

    /// The spin-wait hint: PAUSE on x86, YIELD on ARM64.
    inline void CpuRelax()
    {
#if defined(_M_IX86) || defined(_M_X64)
        _mm_pause();
#elif defined(_M_ARM64)
        __yield();
#endif
    }

    static_assert(std::atomic_ref<uint32_t>::is_always_lock_free, "shared-memory atomics must be lock-free (address-free)");
}
