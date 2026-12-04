// The periodic lines of the file service (FilesGateway::LogPeriodic): calls, bytes and latencies of the last 10 s,
// from FilesGateway::Counters, then the counters start again.

#include "FilesMissingJournal.hpp"
#include "FilesTrace.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/gateway/FilesGateway.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <format>
#include <string>

namespace wxl::host::gateway
{
    void FilesGateway::LogPeriodic()
    {
        if (m_trace) m_trace->Flush();
        if (m_missing) m_missing->Flush(m_ready.load(std::memory_order_acquire), true);
        assets::ClientFiles* files = m_ready.load(std::memory_order_acquire);
        if (!files) return;
        const auto take = [](std::atomic<uint64_t>& a) { return a.exchange(0, std::memory_order_relaxed); };
        const uint64_t chain = take(m_counters.opensChain), archive = take(m_counters.opensArchive), disk = take(m_counters.opensDisk),
                       missing = take(m_counters.opensMissing), reads = take(m_counters.reads), bytes = take(m_counters.readBytes),
                       micros = take(m_counters.readMicros), exists = take(m_counters.exists);
        static constexpr const char* kNames[] = { "open", "open whole", "missing", "small read", "large read", "close", "exists" };
        std::string latency;
        for (int c = 0; c < static_cast<int>(Class::Count); ++c)
        {
            const foundation::Histogram::Snapshot wait    = m_counters.wait[c].Take();
            const foundation::Histogram::Snapshot service = m_counters.service[c].Take();
            if (service.total == 0) continue;
            latency += std::format("{}{} {} wait {}/{} service {}/{}", latency.empty() ? "" : "; ", kNames[c], service.total,
                                   wait.Percentile(0.5), wait.Percentile(0.99), service.Percentile(0.5), service.Percentile(0.99));
        }
        const foundation::Histogram::Snapshot touches = m_counters.touches.Take();
        const runtime::Scheduler::LaneDepth   lat     = m_scheduler.TakeDepth(runtime::IoLane::Latency);
        const runtime::Scheduler::LaneDepth   bulk    = m_scheduler.TakeDepth(runtime::IoLane::Bulk);
        if (chain + archive + disk + missing + reads + exists == 0 && touches.total == 0) return;
        foundation::Log::Info("files (periodic, 10 s): opens {} (chain {}, archive {}, disk {}, missing {}), exists {}, reads {} {:.1f} MiB "
                              "in {:.1f} ms, open files {}, archives {}",
                              chain + archive + disk + missing, chain, archive, disk, missing, exists, reads,
                              static_cast<double>(bytes) / (1024.0 * 1024.0), static_cast<double>(micros) / 1000.0, files->OpenFileCount(),
                              files->OpenArchiveCount());
        foundation::Log::Info("files latency (periodic, 10 s, us p50/p99; wait = from the terminal's post to the service's start): {}; "
                              "first touches on disk {} {}/{}; lanes queued now/peak latency {}/{} bulk {}/{}{}",
                              latency.empty() ? std::string("no call") : latency, touches.total, touches.Percentile(0.5),
                              touches.Percentile(0.99), lat.now, lat.peak, bulk.now, bulk.peak,
                              m_trace ? std::format(", trace {} records ({} dropped past the cap)", m_trace->Records(), m_trace->Dropped())
                                      : std::string());
    }
}
