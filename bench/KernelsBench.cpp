// wxl-host-kernels-bench: each kernel's variants timed on this machine with nanobench (median of 11 epochs).
//   hash: XXH3-64 per level, CRC-32C per level, against what the code hashes with today: FNV-1a byte by byte
//         (Pipelines.cpp's key) and XXH64 (Hash64.hpp, the shader cache's key);
//   copy: CopyStream per level against memcpy, into plain memory (wb), write-combined memory (wc: VirtualAlloc
//         PAGE_WRITECOMBINE) and, in the x64 tree, the GPU memory the replay's staging ring maps (gpu: a buffer made
//         like core::Frames' "frame staging"), from a cold source (a 512 MiB area walked through) or a hot one.
// Never run while the game runs (the bench loads the processor and the memory): it refuses to start then.
//   wxl-host-kernels-bench-x64 [--quick] [--only hash|copy]

#define ANKERL_NANOBENCH_IMPLEMENT
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <nanobench.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "wxl/host/cpu/Features.hpp"
#include "wxl/host/kernels/Kernels.hpp"

#include <windows.h>
#include <tlhelp32.h>

#if WXL_HOST_KERNELS_BENCH_GPU
#include "wxl/host/render/Probe.hpp"
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <vk_mem_alloc.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace wxl::host;
using kernels::Level;

namespace
{
    bool GameRuns()
    {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return false;
        PROCESSENTRY32W entry{ sizeof entry };
        bool            found = false;
        for (BOOL ok = Process32FirstW(snapshot, &entry); ok && !found; ok = Process32NextW(snapshot, &entry))
            found = _wcsicmp(entry.szExeFile, L"Wow.exe") == 0 || _wcsicmp(entry.szExeFile, L"WowError.exe") == 0;
        CloseHandle(snapshot);
        return found;
    }

    uint64_t Fnv1a(const void* data, size_t size, uint64_t seed)
    {
        const auto* bytes = static_cast<const uint8_t*>(data);
        uint64_t    hash  = seed ? seed : 14695981039346656037ull;
        for (size_t i = 0; i < size; i++) hash = (hash ^ bytes[i]) * 1099511628211ull;
        return hash;
    }

    std::string Size(size_t bytes)
    {
        char text[32];
        if (bytes >= (1u << 20)) std::snprintf(text, sizeof text, "%zu MiB", bytes >> 20);
        else if (bytes >= 1024) std::snprintf(text, sizeof text, "%zu KiB", bytes >> 10);
        else std::snprintf(text, sizeof text, "%zu B", bytes);
        return text;
    }

    /// Median seconds per call of @p run.
    template <class F>
    double Time(bool quick, F&& run)
    {
        ankerl::nanobench::Bench bench;
        bench.output(nullptr).epochs(quick ? 5 : 11).minEpochTime(std::chrono::milliseconds(quick ? 2 : 10)).warmup(3);
        bench.run("k", run);
        return bench.results().back().median(ankerl::nanobench::Result::Measure::elapsed);
    }

    struct Destination
    {
        const char* name;
        uint8_t*    bytes;
        size_t      size;
    };

    void BenchHash(bool quick, Level top)
    {
        const size_t sizes[] = { 16, 64, 128, 256, 1024, 4096, 65536, 1u << 20 };
        std::vector<uint8_t> data((1u << 20) + 64);
        for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 131 + 7);

        std::printf("\nhash, ns per call (GB/s), hot data:\n| size | fnv1a (today's key) | xxh64 (Hash64.hpp) |");
        for (int l = 0; l <= static_cast<int>(top); ++l)
            if (l != static_cast<int>(Level::Sse42)) std::printf(" xxh3 %s |", kernels::LevelName(static_cast<Level>(l)));
        std::printf(" crc32c sse2 |%s\n", top >= Level::Sse42 ? " crc32c sse4.2 |" : "");
        for (const size_t size : sizes)
        {
            std::printf("| %s |", Size(size).c_str());
            const auto cell = [&](double seconds) { std::printf(" %.1f (%.1f) |", seconds * 1e9, size / seconds / 1e9); };
            uint64_t   sink = 0;
            cell(Time(quick, [&] { sink += Fnv1a(data.data() + (sink & 7), size, 0); ankerl::nanobench::doNotOptimizeAway(sink); }));
            cell(Time(quick, [&] { sink += XXH64(data.data() + (sink & 7), size, 0); ankerl::nanobench::doNotOptimizeAway(sink); }));
            for (int l = 0; l <= static_cast<int>(top); ++l)
            {
                if (l == static_cast<int>(Level::Sse42)) continue;
                const auto hash = kernels::TableFor(static_cast<Level>(l)).hash64;
                cell(Time(quick, [&] { sink += hash(data.data() + (sink & 7), size, 0); ankerl::nanobench::doNotOptimizeAway(sink); }));
            }
            const auto crcBase = kernels::TableFor(Level::Sse2).crc32c;
            cell(Time(quick, [&] { sink += crcBase(data.data() + (sink & 7), size, 0); ankerl::nanobench::doNotOptimizeAway(sink); }));
            if (top >= Level::Sse42)
            {
                const auto crc = kernels::TableFor(Level::Sse42).crc32c;
                cell(Time(quick, [&] { sink += crc(data.data() + (sink & 7), size, 0); ankerl::nanobench::doNotOptimizeAway(sink); }));
            }
            std::printf("\n");
        }
    }

    void BenchCopy(bool quick, Level top, const std::vector<Destination>& destinations)
    {
        const size_t sizes[] = { 4096, 16384, 65536, 224 * 1024, 1u << 20, 4u << 20, 16u << 20 };
        const size_t coldArea = (quick ? 256u : 512u) << 20;
        auto*        cold     = static_cast<uint8_t*>(VirtualAlloc(nullptr, coldArea, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!cold)
        {
            std::printf("copy: no %zu MiB for the cold source\n", coldArea >> 20);
            return;
        }
        for (size_t i = 0; i < coldArea; i += 4096) std::memset(cold + i, static_cast<int>(i >> 12), 4096);

        struct Variant
        {
            const char*     name;
            kernels::CopyFn copy;
        };
        std::vector<Variant> variants = { { "memcpy", [](void* d, const void* s, size_t n) { std::memcpy(d, s, n); } } };
        for (int l = 0; l <= static_cast<int>(top); ++l)
            if (l != static_cast<int>(Level::Sse42))
                variants.push_back({ kernels::LevelName(static_cast<Level>(l)), kernels::TableFor(static_cast<Level>(l)).copyStream });

        for (const Destination& to : destinations)
            for (const bool hot : { false, true })
            {
                if (hot && std::strcmp(to.name, "wb") == 0) continue;  // a hot copy in cache measures the cache, not the case
                std::printf("\ncopy into %s memory, %s source, GB/s (median):\n| size |", to.name, hot ? "hot" : "cold");
                for (const Variant& v : variants) std::printf(" %s |", v.name);
                std::printf("\n");
                for (const size_t size : sizes)
                {
                    if (size > to.size) continue;
                    std::printf("| %s |", Size(size).c_str());
                    for (const Variant& v : variants)
                    {
                        size_t from = 0, at = 0;
                        const double seconds = Time(quick, [&] {
                            v.copy(to.bytes + at, cold + from, size);
                            if (!hot) from = (from + size + 4096) % (coldArea - size);
                            at = (at + size + 4096) % (to.size - size + 1) & ~size_t{ 63 };
                        });
                        std::printf(" %.2f |", size / seconds / 1e9);
                    }
                    std::printf("\n");
                }
            }
        VirtualFree(cold, 0, MEM_RELEASE);
    }
}

int main(int argc, char** argv)
{
    bool        quick = false;
    std::string only;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--quick") == 0) quick = true;
        else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) only = argv[++i];
    }
    if (GameRuns())
    {
        std::printf("the game runs (Wow.exe or WowError.exe): no bench now\n");
        return 3;
    }
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    const cpu::Features    features = cpu::Detect();
    const Level            top      = kernels::Supported(features);
    const kernels::Choice& choice   = kernels::Select(kernels::Request{}, features);
    std::printf("%s\n%s build, %u logical processors\n", choice.line, sizeof(void*) == 8 ? "x64" : "x86", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));

    if (only.empty() || only == "hash") BenchHash(quick, top);
    if (!only.empty() && only != "copy") return 0;

    const size_t         destinationSize = 64u << 20;
    std::vector<uint8_t> plain(destinationSize + 64);
    auto* wc = static_cast<uint8_t*>(VirtualAlloc(nullptr, destinationSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE | PAGE_WRITECOMBINE));
    std::vector<Destination> destinations = { { "wb", plain.data() + (64 - (reinterpret_cast<uintptr_t>(plain.data()) & 63)) % 64, destinationSize } };
    if (wc) destinations.push_back({ "wc", wc, destinationSize });

#if WXL_HOST_KERNELS_BENCH_GPU
    render::ProbeOptions options;
    wchar_t exe[MAX_PATH];
    const DWORD exeChars = GetEnvironmentVariableW(L"WXL_HOST_TEST_WOW_EXE", exe, MAX_PATH);
    if (exeChars && exeChars < MAX_PATH) options.exePath.assign(exe, exeChars); // the GPU Windows prefers for it, else none
    const render::Logger quiet;
    auto                 context = render::Context::Create(options, quiet);
    render::rhi::Buffer  staging;
    VkBuffer             sysBuffer     = VK_NULL_HANDLE;
    VmaAllocation        sysAllocation = nullptr;
    if (context)
    {
        render::rhi::BufferDesc desc;
        desc.size  = destinationSize;
        desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        desc.use   = render::rhi::MemoryUse::CpuToGpu;
        desc.name  = "kernels bench staging";
        auto made  = context.Value()->Allocator().CreateBuffer(desc);
        if (made)
        {
            staging = made.Value();
            VkMemoryPropertyFlags flags = 0;
            vmaGetAllocationMemoryProperties(context.Value()->Allocator().Handle(), staging.allocation, &flags);
            std::printf("gpu: %s, the staging buffer's memory: %s%s%s%s\n", context.Value()->Device().Adapter().name.c_str(),
                        flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "", flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "host-visible " : "",
                        flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? "host-coherent " : "", flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "host-cached" : "uncached (write-combined)");
            destinations.push_back({ "gpu", static_cast<uint8_t*>(staging.mapped), destinationSize });
        }
        // The same buffer in the GPU's system-memory heap (host-visible, not device-local), for comparison.
        VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        info.size  = destinationSize;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo where = {};
        where.usage          = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        where.flags          = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        where.requiredFlags  = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        where.preferredFlags = 0;
        VmaAllocationInfo got = {};
        if (vmaCreateBuffer(context.Value()->Allocator().Handle(), &info, &where, &sysBuffer, &sysAllocation, &got) == VK_SUCCESS)
        {
            VkMemoryPropertyFlags flags = 0;
            vmaGetAllocationMemoryProperties(context.Value()->Allocator().Handle(), sysAllocation, &flags);
            std::printf("gpu-sys: the second buffer's memory: %s%s\n", flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "system ",
                        flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "host-cached" : "uncached (write-combined)");
            destinations.push_back({ "gpu-sys", static_cast<uint8_t*>(got.pMappedData), destinationSize });
        }
        else
        {
            std::printf("gpu: no staging buffer: %s\n", made.Failure().what.c_str());
        }
    }
    else
    {
        std::printf("gpu: no Vulkan context: %s\n", context.Failure().what.c_str());
    }
#endif

    BenchCopy(quick, top, destinations);

#if WXL_HOST_KERNELS_BENCH_GPU
    if (context && staging.handle) context.Value()->Allocator().Destroy(staging);
    if (context && sysBuffer) vmaDestroyBuffer(context.Value()->Allocator().Handle(), sysBuffer, sysAllocation);
#endif
    if (wc) VirtualFree(wc, 0, MEM_RELEASE);
    return 0;
}
