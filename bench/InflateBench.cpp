// InflateBench: the zlib sectors of the game's archives inflated by StormLib's zlib 1.2.5 and by
// libdeflate (wxl/host/assets/Inflate.hpp), on the game folder in read only, outside the game.
//
//   wxl-host-inflate-bench --data <Data folder> [--locale frFR] [--check-threads <n>] [--every <n>] [--passes <n>]
//                    [--sample-mib <n>]
//
// 1. Check: every file of the archives (one in --every, default 1) read whole through both inflaters on
//    --check-threads threads (default: half the hardware threads); the bytes must be equal, file by file.
// 2. Time: one file in 13 of those, up to --sample-mib MiB (default 1024), read once to warm the system cache, then
//    --passes times (default 3) through each inflater in turn on one thread, then on --check-threads threads. Each
//    pass says its read time and the time inside the inflater (two reads of the clock per sector, both inflaters).
// Loose files (patch folders) are left out: they are not compressed.

#include "wxl/host/assets/FileSystem.hpp"
#include "wxl/host/assets/Inflate.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace wxl::host::assets;

namespace
{
    const wchar_t* Arg(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (wcscmp(argv[i], name) == 0) return argv[i + 1];
        return nullptr;
    }

    uint32_t Number(int argc, wchar_t** argv, const wchar_t* name, uint32_t otherwise)
    {
        const wchar_t* text = Arg(argc, argv, name);
        return text ? static_cast<uint32_t>(std::wcstoul(text, nullptr, 10)) : otherwise;
    }

    struct Pass
    {
        double   seconds = 0;
        uint64_t bytes   = 0;
        uint64_t files   = 0;
        uint64_t failed  = 0;
        InflateCounters inflate;
    };

    /// Reads @p paths whole through @p inflater on @p threads threads.
    Pass ReadAll(const FileSystem& files, const std::vector<std::string>& paths, Inflater inflater, uint32_t threads)
    {
        std::atomic<size_t>   next{ 0 };
        std::atomic<uint64_t> bytes{ 0 }, failed{ 0 };
        CountInflates(true);
        (void)TakeInflateCounters();
        const auto started = std::chrono::steady_clock::now();
        const auto work    = [&] {
            const ScopedInflater scope(inflater);
            for (size_t i = next.fetch_add(1); i < paths.size(); i = next.fetch_add(1))
            {
                auto read = files.Read(paths[i]);
                if (read) bytes.fetch_add(read.value().size(), std::memory_order_relaxed);
                else failed.fetch_add(1, std::memory_order_relaxed);
            }
        };
        {
            std::vector<std::jthread> helpers;
            for (uint32_t t = 1; t < threads; ++t) helpers.emplace_back(work);
            work();
        }
        Pass pass;
        pass.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        pass.inflate = TakeInflateCounters();
        CountInflates(false);
        pass.bytes  = bytes;
        pass.files  = paths.size();
        pass.failed = failed;
        return pass;
    }

    void Print(const char* name, uint32_t threads, const Pass& p)
    {
        const double mib     = static_cast<double>(p.bytes) / (1024.0 * 1024.0);
        const double inflate = static_cast<double>(p.inflate.nanos) / 1e9;
        std::printf("  %-22s %2u thread(s): read %8.1f MiB in %7.3f s = %7.1f MiB/s; inflate %7.1f MiB out of %7.1f MiB in, "
                    "%9llu sectors, %7.3f s of thread time = %7.1f MiB/s per thread, %6.0f ns per sector; refused %llu, failed %llu\n",
                    name, threads, mib, p.seconds, mib / p.seconds, static_cast<double>(p.inflate.outBytes) / (1024.0 * 1024.0),
                    static_cast<double>(p.inflate.inBytes) / (1024.0 * 1024.0), static_cast<unsigned long long>(p.inflate.sectors), inflate,
                    inflate > 0 ? static_cast<double>(p.inflate.outBytes) / (1024.0 * 1024.0) / inflate : 0.0,
                    p.inflate.sectors ? static_cast<double>(p.inflate.nanos) / static_cast<double>(p.inflate.sectors) : 0.0,
                    static_cast<unsigned long long>(p.inflate.refused), static_cast<unsigned long long>(p.failed));
    }
}

int wmain(int argc, wchar_t** argv)
{
    const wchar_t* data = Arg(argc, argv, L"--data");
    if (!data)
    {
        std::fprintf(stderr, "usage: wxl-host-inflate-bench --data <Data folder> [--locale frFR] [--check-threads <n>] [--every <n>] "
                             "[--passes <n>] [--sample-mib <n>]\n");
        return 2;
    }
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    const unsigned hardware     = std::max(1u, std::thread::hardware_concurrency());
    const uint32_t checkThreads = std::max<uint32_t>(1, Number(argc, argv, L"--check-threads", std::max(1u, hardware / 2)));
    const uint32_t every        = std::max<uint32_t>(1, Number(argc, argv, L"--every", 1));
    const uint32_t passes       = std::max<uint32_t>(1, Number(argc, argv, L"--passes", 3));
    const uint64_t sampleBytes  = uint64_t(Number(argc, argv, L"--sample-mib", 1024)) << 20;

    MountOptions options;
    options.dataFolder = data;
    if (const wchar_t* locale = Arg(argc, argv, L"--locale"))
    {
        for (const wchar_t* c = locale; *c; ++c) options.locale.push_back(static_cast<char>(*c)); // "frFR": ASCII
    }
    auto mounted = FileSystem::Mount(options, 8, {});
    if (!mounted)
    {
        std::fprintf(stderr, "mount failed: %s\n", mounted.error().what.c_str());
        return 1;
    }
    const FileSystem& files = *mounted.value();

    std::vector<std::string> paths;
    std::vector<uint64_t>    sizes;
    files.Enumerate("*", [&](std::string_view path, const FileInfo& info) {
        if (info.sectorBytes != 1) paths.emplace_back(path); // 1: a loose file, never compressed
    });
    std::sort(paths.begin(), paths.end());
    std::vector<std::string> checked;
    for (size_t i = 0; i < paths.size(); i += every) checked.push_back(paths[i]);
    std::printf("inflate bench: %s, locale %s, %zu files in the archives, %zu checked; libdeflate %s, zlib %s\n",
                std::filesystem::path(data).string().c_str(), files.Locale().c_str(), paths.size(), checked.size(),
                InflaterName(Inflater::Libdeflate), InflaterName(Inflater::Zlib));

    // 1. Check, file by file.
    {
        std::atomic<size_t>   next{ 0 };
        std::atomic<uint64_t> bytes{ 0 }, different{ 0 }, failedBoth{ 0 }, refused{ 0 };
        std::atomic<int>      shown{ 0 };
        (void)TakeInflateCounters();
        const auto started = std::chrono::steady_clock::now();
        const auto work    = [&] {
            for (size_t i = next.fetch_add(1); i < checked.size(); i = next.fetch_add(1))
            {
                const std::string& path = checked[i];
                core::Result<FileData> zlib = [&] { const ScopedInflater s(Inflater::Zlib); return files.Read(path); }();
                core::Result<FileData> fast = [&] { const ScopedInflater s(Inflater::Libdeflate); return files.Read(path); }();
                const bool same = zlib.has_value() == fast.has_value() &&
                                  (!zlib || (zlib.value().size() == fast.value().size() &&
                                             std::memcmp(zlib.value().data(), fast.value().data(), zlib.value().size()) == 0));
                if (!zlib && !fast) failedBoth.fetch_add(1);
                if (zlib) bytes.fetch_add(zlib.value().size(), std::memory_order_relaxed);
                if (!same)
                {
                    different.fetch_add(1);
                    if (shown.fetch_add(1) < 20) std::printf("  DIFFERENT: %s\n", path.c_str());
                }
            }
        };
        {
            std::vector<std::jthread> helpers;
            for (uint32_t t = 1; t < checkThreads; ++t) helpers.emplace_back(work);
            work();
        }
        refused = TakeInflateCounters().refused;
        std::printf("check: %zu files, %.1f MiB read through both inflaters on %u threads in %.1f s: %llu different, %llu refused by "
                    "both, %llu streams libdeflate refused (decided by zlib)\n",
                    checked.size(), static_cast<double>(bytes) / (1024.0 * 1024.0), checkThreads,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                    static_cast<unsigned long long>(different.load()), static_cast<unsigned long long>(failedBoth.load()),
                    static_cast<unsigned long long>(refused.load()));
        if (different != 0) return 1;
    }

    // 2. Time.
    std::vector<std::string> sample;
    uint64_t                 sampled = 0;
    for (size_t i = 0; i < checked.size() && sampled < sampleBytes; i += 13)
    {
        auto info = files.Info(checked[i]);
        if (!info) continue;
        sample.push_back(checked[i]);
        sampled += info.value().size;
    }
    std::printf("time: %zu files, %.1f MiB (warm system cache), %u passes each\n", sample.size(), static_cast<double>(sampled) / (1024.0 * 1024.0),
                passes);
    (void)ReadAll(files, sample, Inflater::Zlib, checkThreads); // warms the system cache
    for (const uint32_t threads : { 1u, checkThreads })
    {
        Pass best[2];
        for (uint32_t p = 0; p < passes; ++p)
            for (int v = 0; v < 2; ++v)
            {
                const Inflater inflater = v == 0 ? Inflater::Zlib : Inflater::Libdeflate;
                const Pass     pass     = ReadAll(files, sample, inflater, threads);
                Print(InflaterName(inflater), threads, pass);
                if (best[v].seconds == 0 || pass.seconds < best[v].seconds) best[v] = pass;
            }
        const double inflateZlib = static_cast<double>(best[0].inflate.nanos), inflateFast = static_cast<double>(best[1].inflate.nanos);
        std::printf("best of %u on %u thread(s): read %.3f s -> %.3f s (x%.2f); inside the inflater %.3f s -> %.3f s (x%.2f); "
                    "the inflater was %.0f %% of zlib's read time\n",
                    passes, threads, best[0].seconds, best[1].seconds, best[0].seconds / best[1].seconds, inflateZlib / 1e9,
                    inflateFast / 1e9, inflateFast > 0 ? inflateZlib / inflateFast : 0.0,
                    100.0 * inflateZlib / 1e9 / (best[0].seconds * threads));
    }
    return 0;
}
