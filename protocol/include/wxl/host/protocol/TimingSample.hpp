// How many calls apart the per-call timers read the clock, one value for each module that includes this header
// (header-only: a DLL has its own copy).
//
// A clock read costs 15 to 17 ns on a 16-core desktop (QueryPerformanceCounter 15.5, std::chrono::steady_clock 16.5,
// rdtsc 7). The switch's per-draw and per-chunk figures read it 15 and 6 times a draw
// and a chunk: about 0.25 us of the 1.2 us the engine spends on a draw. A timer that runs on one call in N and scales
// its sum by calls / timed calls gives the same figure within the sample's noise, at 1/N of the cost.
//
// The terminal reads Gx.TimingSample and passes it to the Vulkan plugin as a setting (VulkanOpcodes.hpp); the benches
// take --timing-sample.
// 1 times every call. Every log line that shows a sampled figure says its base.

#pragma once

#include <atomic>
#include <cstdint>

namespace wxl::host::protocol {

    inline constexpr uint32_t kDefaultTimingSample = 8;  ///< Estimated: 119 draws timed of 1 900 a frame, the sum's noise a few percent

    namespace detail {
        inline std::atomic<uint32_t> g_timingSample{ kDefaultTimingSample };
    }

    inline uint32_t TimingSample() { return detail::g_timingSample.load(std::memory_order_relaxed); }

    /// Clamped to 1..64.
    inline void SetTimingSample(uint32_t every) {
        detail::g_timingSample.store(every < 1 ? 1u : every > 64 ? 64u : every, std::memory_order_relaxed);
    }

}  // namespace wxl::host::protocol
