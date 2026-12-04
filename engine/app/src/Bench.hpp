// The engine's side of LinkBench (bench/LinkBench.cpp): echo, throughput and large-payload handlers.
// Registered in every build: the bench drives the real engine, through the real link.

#pragma once

#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

namespace wxl::host::app
{
    void RegisterBench(link::EngineLink& link, runtime::Scheduler& scheduler);

    /// The bench's data pattern: word i of a blob is i * 0x9E3779B1 (both sides check it).
    constexpr uint32_t BenchWord(uint32_t index) { return index * 0x9E3779B1u; }
}
