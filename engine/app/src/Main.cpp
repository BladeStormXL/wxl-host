// wxl-host-engine64.dll: the x64 engine, run by its launcher wxl-host64.exe (Launcher.cpp).
// Only the terminal (the x86 extension) starts the launcher:
//   wxl-host64.exe --section <name> --terminal-pid <pid> --log <file> [--errors <dir>] [--workers <n>]
//     file service (0 or absent = automatic): [--io-latency <n>] [--io-bulk <n>] [--io-large-kib <n>]
//     [--open-data inline|lane|none] [--touch-kib <n>] [--small-reads always|if-touched|never] [--keep-handles 0|1]
//     [--defer-close 0|1] [--cold-reads] [--file-trace <path>|off] [--file-trace-mib <n>] [--inflate libdeflate|zlib]
//     renderer, only when the build has Vulkan (RenderHost.hpp): [--render-vulkan] [--render-probe on]
//     [--render-adapter <index|vvvv:dddd>] [--render-exe <path>] [--render-floor log|fatal] [--render-implicit-layers]
//     timers: [--timing-sample <n>] (one draw or busy chunk in n is timed, 1 = all; default 8)
//     switch (with --render-vulkan): [--texel-staging device|system] (the texels' ring: the GPU's memory through the
//     bus, or the system's, copied by the GPU; default device)
//   wxl-host64.exe --warm <file or folder>...: the antivirus' first look at new DLLs
//   wxl-host64.exe --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]: the game's programs
//     translated into <game>\Cache\VulkanShaders (GameShaders.hpp); a build without Vulkan says so and exits with 1
// Without --section it says who it is and exits with code 2, so an install that starts it by mistake shows.
// Exit codes: 0 stopped normally, 2 not started by a terminal, 3 fatal error, 4 handshake refused.

#include "Bench.hpp"
#include "CommandLine.hpp"
#include "RenderHost.hpp"

#include "wxl/host/foundation/BuildInfo.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/gateway/FilesGateway.hpp"
#include "wxl/host/gateway/PluginHost.hpp"
#include "wxl/host/kernels/Kernels.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/TimingSample.hpp"
#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/runtime/Scheduler.hpp"
#include "wxl/host/runtime/Storage.hpp"
#include "wxl/host/runtime/Topology.hpp"

#include <windows.h>

#include <corecrt_startup.h>
#include <dbghelp.h>
#include <winternl.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <format>
#include <memory>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using namespace wxl::host;
    using namespace wxl::host::app::cmdline;

    link::EngineLink* g_link = nullptr;
    std::wstring      g_errorsDir;

    /// Unhandled exception: a minidump in the client's Errors folder, the reason in the section, exit 3.
    LONG WINAPI OnCrash(EXCEPTION_POINTERS* info)
    {
        char reason[256];
        std::snprintf(reason, sizeof reason, "engine crashed: exception 0x%08lX at %p", info->ExceptionRecord->ExceptionCode,
                      info->ExceptionRecord->ExceptionAddress);
        if (!g_errorsDir.empty())
        {
            SYSTEMTIME now;
            GetLocalTime(&now);
            wchar_t path[MAX_PATH];
            std::swprintf(path, MAX_PATH, L"%s\\wxl-host64-%04u%02u%02u-%02u%02u%02u.dmp", g_errorsDir.c_str(), now.wYear,
                          now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
            HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE)
            {
                MINIDUMP_EXCEPTION_INFORMATION exception{ GetCurrentThreadId(), info, FALSE };
                MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &exception, nullptr, nullptr);
                CloseHandle(file);
            }
        }
        if (g_link) g_link->Fatal(reason);
        foundation::Log::Info("host: FATAL {}", reason);
        ExitProcess(3);
    }

    /// The file service's options from the command line (FilesGateway.hpp; the replay bench passes them).
    gateway::FilesOptions FileOptions(int argc, wchar_t** argv, const wchar_t* logPath)
    {
        gateway::FilesOptions options;
        if (const wchar_t* mode = Arg(argc, argv, L"--open-data"))
            options.openData = std::wcscmp(mode, L"inline") == 0 ? gateway::FilesOptions::OpenData::Inline
                             : std::wcscmp(mode, L"lane") == 0   ? gateway::FilesOptions::OpenData::Lane
                                                                 : gateway::FilesOptions::OpenData::None;
        options.touchBytes = Number(argc, argv, L"--touch-kib", options.touchBytes >> 10) << 10;
        if (const wchar_t* mode = Arg(argc, argv, L"--small-reads"))
            options.smallReads = std::wcscmp(mode, L"always") == 0  ? gateway::FilesOptions::SmallReads::Always
                               : std::wcscmp(mode, L"never") == 0   ? gateway::FilesOptions::SmallReads::Never
                                                                    : gateway::FilesOptions::SmallReads::IfTouched;
        options.keepHandles = Number(argc, argv, L"--keep-handles", 1) != 0;
        options.deferClose  = Number(argc, argv, L"--defer-close", 1) != 0;
        options.coldReads   = Flag(argc, argv, L"--cold-reads");
        // The zlib sectors' inflater (Files.Inflate of the terminal).
        if (const wchar_t* inflate = Arg(argc, argv, L"--inflate"); inflate && std::wcscmp(inflate, L"zlib") == 0)
            options.inflater = assets::Inflater::Zlib;
        // The trace sits next to the log (Logs\wxl-host.files.trace) unless told otherwise.
        const wchar_t* trace = Arg(argc, argv, L"--file-trace");
        if (trace && std::wcscmp(trace, L"off") != 0) options.tracePath = trace;
        else if (!trace && logPath)
        {
            std::filesystem::path path(logPath);
            path.replace_extension(L".files.trace");
            options.tracePath = path;
        }
        options.traceCapBytes = static_cast<uint64_t>(Number(argc, argv, L"--file-trace-mib", 64)) << 20;
        // The names the client did not find, next to the log (Logs\wxl-host.missing.tsv).
        if (logPath)
        {
            std::filesystem::path path(logPath);
            path.replace_extension(L".missing.tsv");
            options.missingPath = path;
        }
        options.terminalPid = Number(argc, argv, L"--terminal-pid", 0);
        return options;
    }

    uint64_t Ticks(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

    uint64_t NowTicks()
    {
        FILETIME now;
        GetSystemTimePreciseAsFileTime(&now);
        return Ticks(now);
    }

    uint64_t ProcessCreationTicks()
    {
        FILETIME created, exited, kernel, user;
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
        return Ticks(created);
    }

    double MillisSinceProcessStart() { return static_cast<double>(NowTicks() - ProcessCreationTicks()) / 10000.0; }

    uint64_t g_attachTicks = 0;  ///< DllMain's DLL_PROCESS_ATTACH: the engine DLL mapped, its imports and C runtime ready

    /// Where the start of this process went, in ms from its creation; -1 when unknown.
    struct StartTimes
    {
        double launcher = -1;  ///< the loader's entry for the launcher exe (process initialisation)
        double mapped   = -1;  ///< the loader's entry for this DLL: made once the launcher's LoadLibraryExW has mapped it
        double attached = -1;  ///< DllMain: the DLL mapped and initialised
    };

    /// The loader's own records: LDR_DATA_TABLE_ENTRY::LoadTime, the system time at which the loader made a module's
    /// entry (offset 0x100 in x64 Windows 8 to 11; not in winternl.h, so every value is checked to lie between the
    /// process' creation and now before it is used). Measured: a new engine DLL behind a known launcher
    /// gives "launcher at 4.4, engine DLL mapped at 654.6, attached at 658.6", so the entry is made after the
    /// mapping, and the antivirus' look at the DLL falls between "launcher" and "mapped".
    StartTimes ReadStartTimes()
    {
        StartTimes     t;
        const uint64_t created = ProcessCreationTicks(), now = NowTicks();
        const auto     ms      = [&](uint64_t at) { return at >= created && at <= now ? static_cast<double>(at - created) / 10000.0 : -1.0; };
        if (g_attachTicks) t.attached = ms(g_attachTicks);
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ReadStartTimes), &self);
        const PEB*        peb  = NtCurrentTeb()->ProcessEnvironmentBlock;
        const LIST_ENTRY* head = &peb->Ldr->InMemoryOrderModuleList;
        bool              first = true;
        for (const LIST_ENTRY* link = head->Flink; link && link != head; link = link->Flink)
        {
            const auto* entry = reinterpret_cast<const uint8_t*>(link) - 0x10;  // InMemoryOrderLinks
            void*       base  = *reinterpret_cast<void* const*>(entry + 0x30);   // DllBase
            uint64_t    at    = 0;
            std::memcpy(&at, entry + 0x100, sizeof at);                          // LoadTime
            if (first) t.launcher = ms(at);
            if (base == self) t.mapped = ms(at);
            first = false;
        }
        return t;
    }
}

/// --warm <file or folder>...: maps every DLL named (folders: their *.dll, recursively) as an image, without its
/// imports and without running it (DONT_RESOLVE_DLL_REFERENCES), then unmaps it. Measured: the
/// antivirus holds the first load of a new DLL (0.4 to 16 s), and this mapping takes that hold for every later
/// load, by any process: x64 DLL 8 320 ms here then 2 ms in a new process; an x86 DLL cannot be mapped by this x64
/// process, but the attempt alone does it (3 of 3: 2 to 3 ms afterwards in an x86 process, against 455 to 16 460 ms
/// for an untouched copy). Reading the file, or mapping it as data or as a resource, does not (5 of 5 measured).
/// Run by the install after it copies new DLLs, so that the game's next start does not pay for them.
static int Warm(int argc, wchar_t** argv)
{
    std::vector<std::filesystem::path> files;
    bool                               named = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::wcscmp(argv[i], L"--warm") == 0)
        {
            named = true;
            continue;
        }
        if (!named || argv[i][0] == L'-') continue;
        std::error_code             error;
        const std::filesystem::path path(argv[i]);
        if (std::filesystem::is_directory(path, error))
        {
            for (auto it = std::filesystem::recursive_directory_iterator(path, error); !error && it != std::filesystem::recursive_directory_iterator();
                 it.increment(error))
            {
                std::wstring extension = it->path().extension().wstring();
                for (auto& c : extension) c = static_cast<wchar_t>(towlower(c));
                if (extension == L".dll" && it->is_regular_file(error)) files.push_back(it->path());
            }
        }
        else
            files.push_back(path);
    }
    const auto all = std::chrono::steady_clock::now();
    uint32_t   held = 0;
    for (const auto& file : files)
    {
        const auto    t0     = std::chrono::steady_clock::now();
        const HMODULE module = LoadLibraryExW(file.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
        const DWORD   code   = module ? 0 : GetLastError();
        const double  ms     = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (module) FreeLibrary(module);
        if (ms >= 100.0) ++held;
        std::printf("warm: %7.1f ms  %s  %ls\n", ms,
                    module                         ? "mapped"
                    : code == ERROR_BAD_EXE_FORMAT ? "other architecture (the attempt is enough)"
                                                   : "not mapped",
                    file.c_str());
    }
    std::printf("warm: %zu file(s) in %.1f ms, %u held 100 ms or more by the antivirus\n", files.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - all).count(), held);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) g_attachTicks = NowTicks();
    return TRUE;
}

/// main() of the engine; EngineMain below hands it the command line.
static int Run(int argc, wchar_t** argv)
{
    const double     tMain  = MillisSinceProcessStart();
    const StartTimes starts = ReadStartTimes();
    const auto& build = foundation::Build();
    if (Flag(argc, argv, L"--warm")) return Warm(argc, argv);
    if (Flag(argc, argv, L"--build-shaders")) return app::BuildShaders(argc, argv);
    const wchar_t* section = Arg(argc, argv, L"--section");
    if (!section || Flag(argc, argv, L"--version"))
    {
        std::printf("%.*s %.*s: protocol %u.%u, schema 0x%016llX; started by the terminal only\n", static_cast<int>(build.name.size()),
                    build.name.data(), static_cast<int>(build.version.size()), build.version.data(), build.protocolMajor,
                    build.protocolMinor, static_cast<unsigned long long>(build.schemaHash));
        // The install runs this once: the antivirus' first look at the new engine DLL is paid here.
        std::printf("start (ms from the process creation): launcher at %.1f, engine DLL mapped at %.1f, attached at %.1f, main at %.1f\n",
                    starts.launcher, starts.mapped, starts.attached, tMain);
        return section ? 0 : 2;
    }
    const wchar_t* pidText = Arg(argc, argv, L"--terminal-pid");
    const uint32_t terminalPid = pidText ? static_cast<uint32_t>(std::wcstoul(pidText, nullptr, 10)) : 0;
    if (const wchar_t* errors = Arg(argc, argv, L"--errors")) g_errorsDir = errors;
    SetUnhandledExceptionFilter(OnCrash);
    if (const wchar_t* logPath = Arg(argc, argv, L"--log")) foundation::Log::Open(logPath);

    foundation::Log::Info("{} {} starting (build {} {}), protocol {}.{} schema 0x{:016X}, pid {}, terminal {}", build.name,
                          build.version, __DATE__, __TIME__, build.protocolMajor, build.protocolMinor, build.schemaHash,
                          GetCurrentProcessId(), terminalPid);

    // The machine (wxl_docs: host/architecture/threading.md#what-is-detected-at-startup, host/architecture/instruction-sets.md).
    const runtime::Topology topology = runtime::DetectTopology();
    const runtime::Power    power    = runtime::DetectPower();
    runtime::PlanOverrides  overrides;
    if (const wchar_t* w = Arg(argc, argv, L"--workers")) overrides.workers = static_cast<uint32_t>(std::wcstoul(w, nullptr, 10));
    const runtime::ThreadPlan plan = runtime::PlanThreads(topology, power, overrides);
    // The drive under the engine (installed in the game folder's Extensions).
    const runtime::Storage storage = runtime::DetectStorage(ExeFolder());
    runtime::IoOverrides   ioOverrides{ Number(argc, argv, L"--io-latency"), Number(argc, argv, L"--io-bulk"),
                                        Number(argc, argv, L"--io-large-kib") << 10 };
    const runtime::IoPlan  io = runtime::PlanIo(topology, power, storage, ioOverrides);
    foundation::Log::Info("host: cpu {}, base SSE4.2 {}, popcnt {}, cmpxchg16b {}, avx2 {}, avx512 {}", topology.cpu.brand,
                          topology.cpu.sse42 ? "ok" : "MISSING", topology.cpu.popcnt ? "ok" : "MISSING", topology.cpu.cx16 ? "ok" : "MISSING",
                          topology.cpu.avx2 ? "yes" : "no", topology.cpu.avx512f ? "yes" : "no");
    // The kernels' variants: the level from the terminal's Kernels setting and what the machine allows.
    {
        kernels::Request request;
        const wchar_t*   asked = Arg(argc, argv, L"--kernels");
        std::string      text;
        for (const wchar_t* c = asked; c && *c; ++c) text += static_cast<char>(*c < 128 ? *c : '?');
        const bool understood = kernels::ParseRequest(text, request);
        foundation::Log::Info("host: {}{}{}", kernels::Select(request, topology.cpu).line, understood ? "" : "; --kernels not understood: ",
                              understood ? "" : text);
    }
    foundation::Log::Info("host: topology P {} x{}, E {}, L3 {}, groups {}, logical {} -> reserve {}, workers {}{}, background {}, io {}+{}, "
                          "request thread {}; power {}{}",
                          topology.pCores, topology.pThreads, topology.eCores, topology.l3Domains, topology.groups, topology.logical,
                          plan.reserve, plan.workers, overrides.workers ? " (forced)" : "", plan.background, io.latency, io.bulk,
                          plan.requests ? "spin" : "event", power.onBattery ? "battery" : "mains", power.saver ? ", saver" : "");
    foundation::Log::Info("host: storage {} {} (bus {}, seek penalty {}, {}{}; {}) -> io threads latency {} + bulk {}, reads of {} KiB "
                          "and more on the bulk lane ({}); formerly 2 threads and one queue",
                          storage.volume, runtime::StorageKindName(storage.kind), storage.bus.empty() ? "?" : storage.bus,
                          storage.seekPenalty < 0 ? "?" : storage.seekPenalty ? "yes" : "no",
                          storage.product.empty() ? "product ?" : storage.product,
                          storage.maxTransfer ? std::format(", transfers up to {} KiB", storage.maxTransfer >> 10) : std::string(),
                          storage.how, io.latency, io.bulk, io.largeBytes >> 10, io.reason);

    // The per-draw and per-chunk timers read the clock on one call in N (Gx.TimingSample, from the terminal).
    protocol::SetTimingSample(Number(argc, argv, L"--timing-sample", protocol::kDefaultTimingSample));
    foundation::Log::Info("host: timers: draws and the busiest chunks timed one call in {} and scaled (--timing-sample, the terminal's "
                          "Gx.TimingSample; 1 times every call), the other chunks and the waits on every call; a clock read costs 15 to 17 ns",
                          protocol::TimingSample());

    link::EngineLink link;
    g_link = &link;
    std::string error;
    if (!link.Open(section, terminalPid, error))
    {
        foundation::Log::Info("host: {}", error);
        foundation::Log::Close();
        return 4;
    }
    if (!cpu::MeetsEngineFloor(topology.cpu))
        link.Fatal("processor too old: SSE4.2, POPCNT and CMPXCHG16B are required (wxl_docs: host/architecture/instruction-sets.md)");

    const double       tOpen = MillisSinceProcessStart();
    runtime::Scheduler scheduler;
    // External threads: the request thread, the plugins' (dedicated threads and the threads that submit task sets), and the
    // switch's when Vulkan is selected (none of it runs otherwise).
    scheduler.Start(plan, io, 1 + gateway::PluginHost::kTaskThreads + app::RenderHost::ExternalThreads(argc, argv));
    const double tScheduler = MillisSinceProcessStart();
    link.SetSpinInputs(plan.spareCores);
    link.OnSpinChange([](transport::SpinLevel from, transport::SpinLevel to, const char* cause) {
        foundation::Log::Info("host: spin {} -> {} ({})", transport::SpinLevelName(from), transport::SpinLevelName(to), cause);
    });

    // The link's own messages.
    link.OnMessage(protocol::MessageId::Hello, [&link](const transport::RecordView& record) {
        if (const auto* hello = record.As<protocol::Hello>())
        {
            protocol::HelloReply reply{ protocol::kVersionMajor, protocol::kVersionMinor, protocol::kSchemaHash,
                                        static_cast<uint32_t>(GetCurrentProcessId()), 0 };
            link.Out().Post(reply);
            foundation::Log::Info("host: hello from terminal {} (protocol {}.{})", hello->terminalPid, hello->protocolMajor,
                                  hello->protocolMinor);
        }
    });
    link.OnMessage(protocol::MessageId::Shutdown, [&link](const transport::RecordView&) { link.RequestStop("shutdown by the terminal"); });
    link.OnMessage(protocol::MessageId::FrameEnd, [&link](const transport::RecordView& record) {
        if (const auto* end = record.As<protocol::FrameEnd>()) link.Out().Post(protocol::FrameDone{ end->frame, 0 });
    });
    app::RegisterBench(link, scheduler);

    // The Vulkan side (RenderHost.hpp): the translated shader library, the native programs, the probe and the switch.
    // Nothing of it starts unless the terminal selected Vulkan.
    app::RenderHost render(link, scheduler, argc, argv, terminalPid);

    // The plugins' host comes before the files gateway: the chain's readiness reaches the plugins through it.
    auto nativeChain = std::make_shared<std::atomic<assets::ClientFiles*>>(nullptr);
    gateway::PluginHostOptions pluginOptions;
    {
        const wchar_t* nativeFolder  = Arg(argc, argv, L"--native-extensions");
        pluginOptions.extensionsDir  = nativeFolder ? std::filesystem::path(nativeFolder)
                                                    : std::filesystem::path(ExeFolder()).parent_path().parent_path();
        if (const wchar_t* lp = Arg(argc, argv, L"--log"))
        {
            pluginOptions.logPath = lp;
            if (_wcsicmp(pluginOptions.logPath.parent_path().filename().c_str(), L"Logs") == 0)
                pluginOptions.gameDir = pluginOptions.logPath.parent_path().parent_path();
        }
        pluginOptions.terminalPid   = terminalPid;
        pluginOptions.taskScheduler = &scheduler.Tasks();
        pluginOptions.clientFiles   = nativeChain;
    }
    gateway::PluginHost pluginHost(link, std::move(pluginOptions));
    pluginHost.Register();

    // The client's files: Wow.exe asks, the engine opens the archives and reads. Once the archives are all open, the
    // chain is published for the native programs and the plugins, and the render side may build in the background.
    gateway::FilesGateway files(link, scheduler, FileOptions(argc, argv, Arg(argc, argv, L"--log")));
    files.OnChainReady([&render, &pluginHost, nativeChain](assets::ClientFiles& chain) {
        nativeChain->store(&chain, std::memory_order_release);
        render.OnChainReady(chain);
        pluginHost.NotifyChainReady();
    });
    files.Register();
    render.Register(nativeChain);

    for (int i = 1; i + 1 < argc; ++i)
    {
        if (std::wcscmp(argv[i], L"--plugin") == 0)
        {
            std::string loadError;
            const std::filesystem::path p(argv[i + 1]);
            const std::u8string         u8 = p.u8string();
            const std::string           pathUtf8(reinterpret_cast<const char*>(u8.data()), u8.size());
            if (!pluginHost.LoadPlugin(pathUtf8.c_str(), loadError))
                foundation::Log::Info("host: --plugin '{}' failed: {}", pathUtf8, loadError);
        }
    }
    pluginHost.StartAll();

    link.OnMessage(protocol::MessageId::FrameEnd, [&link, &pluginHost](const transport::RecordView& record) {
        if (const auto* end = record.As<protocol::FrameEnd>())
        {
            pluginHost.OnFrameEnd(end->frame);
            link.Out().Post(protocol::FrameDone{ end->frame, 0 });
        }
    });

    link.Start();
    foundation::Log::Info("host: handshake protocol {}.{} schema 0x{:016X} in {:.1f} ms (process start to ready: launcher at {:.1f}, "
                          "engine DLL mapped at {:.1f}, attached at {:.1f}, main at {:.1f}, section open at {:.1f}, scheduler at {:.1f}), "
                          "arena {} MiB, {} slots",
                          protocol::kVersionMajor, protocol::kVersionMinor, protocol::kSchemaHash, MillisSinceProcessStart(), starts.launcher,
                          starts.mapped, starts.attached, tMain, tOpen, tScheduler, link.Header().arenaBytes >> 20, link.Header().syncSlotCount);

    // The renderer's probe, on a thread of its own after the handshake (only when Vulkan is selected).
    render.StartProbe();

    // Periodic line, in the style of the WarcraftXL profiler lines (wxl_docs: host/architecture/lifecycle.md#log).
    std::jthread periodic([&link, &files, &render, &pluginHost](std::stop_token stop) {
        SetThreadDescription(GetCurrentThread(), L"wxl-host-periodic");
        link::LinkStats last{};
        while (!stop.stop_requested())
        {
            for (int i = 0; i < 100 && !stop.stop_requested(); ++i) Sleep(100);
            if (stop.stop_requested()) break;
            const link::LinkStats s     = link.Stats();
            auto&                 h     = link.Header();
            const auto            arena = link.Arena().GetStats();
            foundation::Log::Info("frame profile host (periodic, 10 s): frames {}, messages {}, calls {}, sleeps ingest {} requests {} "
                                  "receiver {}, wakes set {}/{}/{}, arena peak {} of {} pages, full tries {}",
                                  s.frames - last.frames, s.messages - last.messages, s.calls - last.calls,
                                  h.bells[0].sleeps, h.bells[1].sleeps, h.bells[2].sleeps, h.bells[0].wakes, h.bells[1].wakes,
                                  h.bells[2].wakes, arena.peakPages, link.Arena().PageCount(), arena.fullTries);
            last = s;
            files.LogPeriodic();
            render.LogPeriodic();
            pluginHost.LogPeriodic();
        }
    });

    const std::string reason = link.RunIngest();
    periodic.request_stop();
    periodic.join();
    render.JoinProbe();
    pluginHost.StopAll();
    // The switch and the background build read through the file service: they stop before the service goes.
    render.Stop();
    scheduler.Stop();
    files.Flush();
    foundation::Log::Info("host: stopped ({})", reason);
    foundation::Log::Close();
    g_link = nullptr;
    return 0;
}

/// The engine's entry, called by the launcher (Launcher.cpp, wxl-host64.exe) once it has loaded this DLL.
extern "C" __declspec(dllexport) int __cdecl EngineMain()
{
    _configure_wide_argv(_crt_argv_unexpanded_arguments);
    return Run(__argc, __wargv);
}
