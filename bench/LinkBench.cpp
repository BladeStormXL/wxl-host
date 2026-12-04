// LinkBench: the real terminal link against the real engine (wxl-host64.exe), outside the game.
//   wxl-host-link-bench-<arch> --engine <wxl-host64.exe> [--quick]
// Prints Markdown tables: call and message round trips (p50, p99, p99.9, max, share of a 60 Hz frame) per
// spin level, small-message throughput, small inline reads (DBC fields), and the large-payload paths
// (arena, ring, WriteProcessMemory, arena written in place). Built in x86 (the real pairing) and x64.

#include "wxl/host/terminal/TerminalLink.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace wxl::host;
using namespace wxl::host::transport;

namespace
{
    constexpr double kFrameMicros = 1e6 / 60.0;

    struct Percentiles
    {
        double p50, p99, p999, max;
    };

    Percentiles Summarize(std::vector<double>& samples)
    {
        std::sort(samples.begin(), samples.end());
        const auto at = [&](double q) { return samples[std::min(samples.size() - 1, static_cast<size_t>(q * samples.size()))]; };
        return { at(0.50), at(0.99), at(0.999), samples.back() };
    }

    const char* SpinName(uint32_t forced)
    {
        return forced == 1 ? "full (50 us)" : forced == 2 ? "short (5 us)" : "none (event)";
    }

    terminal::TerminalLink g_link;
    std::atomic<uint32_t>  g_echoSeq{ 0xFFFFFFFFu };
    std::atomic<int64_t>   g_echoQpc{ 0 };
    std::atomic<uint32_t>  g_blobBytes{ 0 };
    uint8_t*               g_blobDst = nullptr;
    std::atomic<bool>      g_report{ false };
    protocol::BenchDataReport g_reportData{};

    void SpinUntil(const std::atomic<uint32_t>& value, uint32_t expected)
    {
        while (value.load(std::memory_order_acquire) != expected) CpuRelax();
    }
}

int main(int argc, char** argv)
{
    std::wstring engine;
    bool         quick = false;
    int          startOnly = -1;  ///< --start <ms>: launch, <ms> of other work, wait, print the times, stop
    std::wstring engineLog;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--engine") == 0 && i + 1 < argc)
        {
            const std::string e = argv[++i];
            engine.assign(e.begin(), e.end());
        }
        if (std::strcmp(argv[i], "--quick") == 0) quick = true;
        if (std::strcmp(argv[i], "--start") == 0 && i + 1 < argc) startOnly = std::atoi(argv[++i]);
        if (std::strcmp(argv[i], "--log") == 0 && i + 1 < argc)
        {
            const std::string l = argv[++i];
            engineLog.assign(l.begin(), l.end());
        }
    }
    if (engine.empty())
    {
        std::printf("usage: wxl-host-link-bench --engine <wxl-host64.exe> [--quick] [--start <ms of other work>] [--log <engine log>]\n");
        return 2;
    }
    const uint32_t samples = quick ? 2000 : 20000;

    g_link.OnFatal([](const char* reason) {
        std::printf("FATAL: %s\n", reason);
        ExitProcess(3);
    });
    g_link.OnMessage(protocol::MessageId::BenchEchoReply, [](const RecordView& r) {
        const auto* e = r.As<protocol::BenchEchoReply>();
        g_echoQpc.store(Clock::Now() - static_cast<int64_t>(e->sentQpc), std::memory_order_relaxed);
        g_echoSeq.store(e->seq, std::memory_order_release);
    });
    g_link.OnMessage(protocol::MessageId::BenchBlobChunk, [](const RecordView& r) {
        const auto* c = r.As<protocol::BenchBlobChunk>();
        std::memcpy(g_blobDst + c->offset, r.payload + sizeof(protocol::BenchBlobChunk), c->size);
        g_blobBytes.fetch_add(c->size, std::memory_order_release);
    });
    g_link.OnMessage(protocol::MessageId::BenchDataReport, [](const RecordView& r) {
        g_reportData = *r.As<protocol::BenchDataReport>();
        g_report.store(true, std::memory_order_release);
    });

    terminal::StartOptions options;
    options.enginePath = engine;
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.logPath = engineLog.empty() ? std::wstring(temp) + L"wxl-host-link-bench-engine.log" : engineLog;
    std::string error;
    if (startOnly >= 0)
    {
        // The extension's order: launch, the client's own work until its first file call, then the wait.
        const int64_t t0 = Clock::Now();
        if (!g_link.Launch(options, error))
        {
            std::printf("launch failed: %s\n", error.c_str());
            return 1;
        }
        const double launchMs = Clock::ToMicros(Clock::Now() - t0) / 1000.0;
        if (startOnly > 0) Sleep(static_cast<DWORD>(startOnly));
        if (!g_link.WaitReady(error))
        {
            std::printf("start failed: %s\n", error.c_str());
            return 1;
        }
        const auto& t = g_link.Times();
        std::printf("launch call %.1f ms | CreateProcessW %.1f, created at %.1f, resumed at %.1f, ready at %.1f, needed at %.1f, waited %.1f\n",
                    launchMs, t.createCallMs, t.createdAtMs, t.resumedAtMs, t.readyAtMs, t.neededAtMs, t.waitedMs);
        g_link.Stop();
        return 0;
    }
    if (!g_link.Start(options, error))
    {
        std::printf("start failed: %s\n", error.c_str());
        return 1;
    }
    g_link.SetActivity(Activity::Active);

    SYSTEM_INFO system;
    GetSystemInfo(&system);
    std::printf("# LinkBench, %d-bit terminal, engine pid %u, handshake %.1f ms, %lu logical processors, %u samples per row\n\n",
                static_cast<int>(sizeof(void*) * 8), g_link.EnginePid(), g_link.HandshakeMillis(), system.dwNumberOfProcessors, samples);

    // 1. Round trips: a synchronous call (slot) and a message pair (rings), per spin level.
    std::printf("## Round trips (us; QPC resolution %.0f ns)\n\n| Path | Spin | mean in a row | p50 | p99 | p99.9 | max | p99 / 60 Hz frame |\n"
                "|---|---|---|---|---|---|---|---|\n",
                1e9 / static_cast<double>(Clock::Frequency()));
    for (uint32_t forced : { 1u, 2u, 3u })
    {
        g_link.ForceSpin(forced);
        Sleep(50);
        std::vector<double> call, message;
        call.reserve(samples);
        message.reserve(samples);
        for (uint32_t i = 0; i < samples + 500; ++i)
        {
            protocol::BenchEcho echo{ i, 0, 0 };
            protocol::BenchEchoReply reply{};
            const int64_t t0 = Clock::Now();
            g_link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, nullptr,
                            nullptr, 0, nullptr);
            const int64_t t1 = Clock::Now();
            if (i >= 500) call.push_back(Clock::ToMicros(t1 - t0));
        }
        for (uint32_t i = 0; i < samples + 500; ++i)
        {
            g_link.Post(protocol::BenchEcho{ i, 0, static_cast<uint64_t>(Clock::Now()) });
            SpinUntil(g_echoSeq, i);
            if (i >= 500) message.push_back(Clock::ToMicros(g_echoQpc.load(std::memory_order_relaxed)));
        }
        // The performance counter ticks every 100 ns here: the mean of consecutive round trips says what is below.
        const uint32_t batch = forced == 3 ? samples / 4 : samples;
        int64_t        t0    = Clock::Now();
        for (uint32_t i = 0; i < batch; ++i)
        {
            protocol::BenchEcho echo{ i, 0, 0 };
            protocol::BenchEchoReply reply{};
            g_link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, nullptr,
                            nullptr, 0, nullptr);
        }
        const double callMean = Clock::ToMicros(Clock::Now() - t0) * 1000.0 / batch;
        t0                    = Clock::Now();
        for (uint32_t i = 0; i < batch; ++i)
        {
            const uint32_t seq = 0x40000000u + i;
            g_link.Post(protocol::BenchEcho{ seq, 0, 0 });
            SpinUntil(g_echoSeq, seq);
        }
        const double messageMean = Clock::ToMicros(Clock::Now() - t0) * 1000.0 / batch;
        for (auto* set : { &call, &message })
        {
            const Percentiles p = Summarize(*set);
            std::printf("| %s | %s | %.0f ns | %.2f | %.2f | %.2f | %.1f | %.3f %% |\n", set == &call ? "call (slot)" : "message pair (rings)",
                        SpinName(forced), set == &call ? callMean : messageMean, p.p50, p.p99, p.p999, p.max, 100.0 * p.p99 / kFrameMicros);
        }
    }
    std::printf("\n");

    // 2. Small messages, one way, terminal -> engine (64-byte BenchData), spin full.
    g_link.ForceSpin(1);
    {
        const uint32_t count = quick ? 500'000 : 4'000'000;
        protocol::BenchData data{};
        const int64_t t0 = Clock::Now();
        for (uint32_t i = 0; i < count; ++i)
        {
            data.seq = i;
            g_link.Post(data);
        }
        g_link.Post(protocol::BenchDataEnd{ count, 0 });
        while (!g_report.load(std::memory_order_acquire)) CpuRelax();
        const double us = Clock::ToMicros(Clock::Now() - t0);
        std::printf("## Small messages, terminal -> engine\n\n| Messages | Payload | Received | Out of order | Rate | Bytes/s | Per message |\n"
                    "|---|---|---|---|---|---|---|\n| %u | 64 B | %u | %u | %.1f M/s | %.0f MB/s | %.0f ns |\n\n",
                    count, g_reportData.received, g_reportData.outOfOrder, count / us, count * 72.0 / us, us * 1000.0 / count);
    }

    // 3. Small reads answered inline in the slot (DBC fields, small files), spin full.
    std::printf("## Small reads, inline reply (us, spin full)\n\n| Bytes | p50 | p99 | p99.9 | max | 1000 reads, p50 |\n|---|---|---|---|---|---|\n");
    std::vector<uint8_t> small(4096);
    for (uint32_t bytes : { 4u, 64u, 512u, 1900u })
    {
        std::vector<double> t;
        for (uint32_t i = 0; i < samples + 200; ++i)
        {
            protocol::BenchBlob blob{ bytes, 4, 0, 0, 0 };
            uint32_t replySize = 0;
            const int64_t t0 = Clock::Now();
            g_link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchBlob), &blob, sizeof blob, small.data(),
                            static_cast<uint32_t>(small.size()), &replySize, nullptr, 0, nullptr);
            if (i >= 200) t.push_back(Clock::ToMicros(Clock::Now() - t0));
        }
        const Percentiles p = Summarize(t);
        std::printf("| %u | %.2f | %.2f | %.2f | %.1f | %.2f ms |\n", bytes, p.p50, p.p99, p.p999, p.max, p.p50);
    }
    std::printf("\n");

    // 4. Large payloads: engine memory -> this process's buffer, by path.
    std::vector<uint8_t> dst(16u << 20);
    g_blobDst = dst.data();
    std::printf("## Large payloads, engine -> terminal buffer (spin full)\n\n| Path | Size | p50 (us) | p99 (us) | Throughput (p50) | Copies |\n"
                "|---|---|---|---|---|---|\n");
    // Baseline: one memcpy of the same size in this process.
    for (uint32_t size : { 4096u, 65536u, 1u << 20, 16u << 20 })
    {
        std::vector<uint8_t> src(size, 1);
        std::vector<double>  t;
        const uint32_t       reps = size >= (1u << 20) ? (quick ? 20 : 100) : (quick ? 500 : 3000);
        const uint32_t       inner = size <= 65536 ? 64 : 1;  // below the counter's resolution otherwise
        for (uint32_t i = 0; i < reps; ++i)
        {
            const int64_t t0 = Clock::Now();
            for (uint32_t k = 0; k < inner; ++k) std::memcpy(dst.data() + (k & 1), src.data(), size - 1);
            t.push_back(Clock::ToMicros(Clock::Now() - t0) / inner);
        }
        const Percentiles p = Summarize(t);
        std::printf("| memcpy in this process (reference) | %u KiB | %.2f | %.2f | %.2f GB/s | 1 |\n", size >> 10, p.p50, p.p99,
                    size / p.p50 / 1000.0);
    }
    const char* names[] = { "arena lease, engine copies in", "ring chunks (32 KiB) to the receiver", "WriteProcessMemory",
                            "arena lease, written in place" };
    const char* copies[] = { "2 (engine in, terminal out)", "2 + receiver hop", "1 (kernel)", "1 (terminal out)" };
    for (uint32_t mode : { 0u, 3u, 1u, 2u })
    {
        for (uint32_t size : { 4096u, 65536u, 1u << 20, 16u << 20 })
        {
            const uint32_t      reps = size >= (1u << 20) ? (quick ? 20 : 100) : (quick ? 500 : 3000);
            std::vector<double> t;
            bool                ok = true;
            for (uint32_t i = 0; i < reps + 5; ++i)
            {
                protocol::BenchBlob blob{ size, mode, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dst.data())), 32u << 10, 0 };
                g_blobBytes.store(0, std::memory_order_relaxed);
                const int64_t t0 = Clock::Now();
                const CallStatus status = g_link.Call(static_cast<uint32_t>(protocol::MessageId::BenchBlob), &blob, sizeof blob,
                                                      [&](const CallReply& r) {
                                                          if (r.data) std::memcpy(dst.data(), r.data, r.dataBytes);
                                                      });
                if (mode == 1) SpinUntil(g_blobBytes, size);
                const int64_t t1 = Clock::Now();
                ok               = ok && status == CallStatus::Ok;
                if (i >= 5) t.push_back(Clock::ToMicros(t1 - t0));
            }
            if (mode != 3)
            {
                const auto* words = reinterpret_cast<const uint32_t*>(dst.data());
                for (uint32_t w = 0; ok && w < size / 4; w += 1021) ok = words[w] == w * 0x9E3779B1u;
            }
            const Percentiles p = Summarize(t);
            std::printf("| %s%s | %u KiB | %.2f | %.2f | %.2f GB/s | %s |\n", names[mode], ok ? "" : " (FAILED)", size >> 10, p.p50, p.p99,
                        size / p.p50 / 1000.0, copies[mode]);
        }
    }
    std::printf("\n");

    g_link.Stop();
    return 0;
}
