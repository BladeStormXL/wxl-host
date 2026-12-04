// wxl-host-engine64.dll: the x64 engine, run by its launcher wxl-host64.exe (Launcher.cpp).
// Only the terminal (the x86 extension) starts the launcher:
//   wxl-host64.exe --section <name> --terminal-pid <pid> --log <file> [--errors <dir>] [--workers <n>]
//     file service (0 or absent = automatic): [--io-latency <n>] [--io-bulk <n>] [--io-large-kib <n>]
//     [--open-data inline|lane|none] [--touch-kib <n>] [--small-reads always|if-touched|never] [--keep-handles 0|1]
//     [--defer-close 0|1] [--cold-reads] [--file-trace <path>|off] [--file-trace-mib <n>] [--inflate libdeflate|zlib]
//     renderer: [--render-probe on|off] [--render-adapter <index|vvvv:dddd>] [--render-exe <path>]
//     [--render-floor log|fatal] [--render-implicit-layers]
//     timers: [--timing-sample <n>] (one draw or busy chunk in n is timed, 1 = all; default 8)
//     switch: [--texel-staging device|system] (the texels' ring: the GPU's memory through the bus, or the
//     system's, copied by the GPU; default device)
//   wxl-host64.exe --warm <file or folder>...: the antivirus' first look at new DLLs
//   wxl-host64.exe --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]: the game's programs
//     translated into <game>\Cache\VulkanShaders (GameShaders.hpp)
// Without --section it says who it is and exits with code 2, so an install that starts it by mistake shows.
// Exit codes: 0 stopped normally, 2 not started by a terminal, 3 fatal error, 4 handshake refused.

#include "Bench.hpp"
#include "GameShaders.hpp"

#include "wxl/host/foundation/BuildInfo.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/gateway/FilesGateway.hpp"
#include "wxl/host/gateway/GxSwitchGateway.hpp"
#include "wxl/host/gateway/PluginHost.hpp"
#include "wxl/host/kernels/Kernels.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/TimingSample.hpp"
#include "wxl/host/render/Probe.hpp"
#include "wxl/host/render/legacy/Dx9ShaderLibrary.hpp"
#include "wxl/host/render/native/NativeShaders.hpp"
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
#include <future>
#include <optional>
#include <span>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using namespace wxl::host;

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

    const wchar_t* Arg(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (std::wcscmp(argv[i], name) == 0) return argv[i + 1];
        return nullptr;
    }

    bool Flag(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i < argc; ++i)
            if (std::wcscmp(argv[i], name) == 0) return true;
        return false;
    }

    uint32_t Number(int argc, wchar_t** argv, const wchar_t* name, uint32_t otherwise = 0)
    {
        const wchar_t* text = Arg(argc, argv, name);
        return text ? static_cast<uint32_t>(std::wcstoul(text, nullptr, 10)) : otherwise;
    }

    std::wstring ExeFolder()
    {
        wchar_t path[MAX_PATH];
        const DWORD n    = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring all(path, n);
        const size_t slash = all.find_last_of(L"\\/");
        return slash == std::wstring::npos ? all : all.substr(0, slash + 1);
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

    std::string Narrow(const wchar_t* text)
    {
        std::string out;
        for (; text && *text; ++text) out.push_back(*text < 0x80 ? static_cast<char>(*text) : '?');
        return out;
    }

    /// The renderer's start options. The exe whose Windows GPU preference is read is the terminal's process
    /// (Wow.exe) unless --render-exe names another (tests).
    render::ProbeOptions RenderOptions(int argc, wchar_t** argv, uint32_t terminalPid)
    {
        render::ProbeOptions options;
        if (const wchar_t* adapter = Arg(argc, argv, L"--render-adapter")) options.adapter = Narrow(adapter);
        options.implicitLayers = Flag(argc, argv, L"--render-implicit-layers");
        // The GPU trail's level 3 also asks NVIDIA's device diagnostics (what a fault's dump holds).
        if (const wchar_t* trail = Arg(argc, argv, L"--gpu-trail")) options.nvDiagnostics = _wtoi(trail) >= 3;
        if (const wchar_t* exe = Arg(argc, argv, L"--render-exe"))
            options.exePath = exe;
        else if (HANDLE process = terminalPid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, terminalPid) : nullptr)
        {
            wchar_t path[MAX_PATH * 2];
            DWORD   chars = static_cast<DWORD>(std::size(path));
            if (QueryFullProcessImageNameW(process, 0, path, &chars)) options.exePath.assign(path, chars);
            CloseHandle(process);
        }
        return options;
    }

    /// The renderer's lines, in the engine's log ("host: render: …").
    void RenderLine(void*, render::LogLevel level, std::string_view line)
    {
        foundation::Log::Info("host: {}{}", level == render::LogLevel::Error ? "error: " : level == render::LogLevel::Warning ? "warning: " : "", line);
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
    scheduler.Start(plan, io, 2 /* request thread + gx-switch thread */);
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

    // Every program the switch translated from the game's Direct3D 9 bytecode, kept in
    // <game>\Cache\VulkanShaders (its pack read now, on a thread of its own); once the client's archives are all open,
    // the game's .bls are translated in the background, below normal priority, so that no draw translates one.
    render::legacy::Dx9ShaderLibraryDesc shaderDesc;
    shaderDesc.folder = app::ShaderFolderOf(Arg(argc, argv, L"--log"));
    shaderDesc.log    = render::Logger(RenderLine, nullptr);
    const std::shared_ptr<render::legacy::Dx9ShaderLibrary> shaders = render::legacy::Dx9ShaderLibrary::Open(std::move(shaderDesc));

    // The client's files: Wow.exe asks, the engine opens the archives and reads.
    gateway::FilesGateway files(link, scheduler, FileOptions(argc, argv, Arg(argc, argv, L"--log")));
    // The native programs the switch's native passes run (wxl/host/render/native/NativeShaders.hpp), files read
    // from the client's data chain (Shaders\Native\<extension>\<name>.spv, a loose file of a patch folder read again
    // when it changes), then from <game>\Extensions\<extension>\shaders; the free files watched for changes.
    auto nativeChain = std::make_shared<std::atomic<assets::ClientFiles*>>(nullptr);
    files.OnChainReady([shaders, nativeChain](assets::ClientFiles& chain) {
        nativeChain->store(&chain, std::memory_order_release);
        shaders->BuildBase(app::BlsSourceOf(chain));
    });
    files.Register();
    std::shared_ptr<render::native::Registry> nativePrograms;
    {
        render::native::RegistryDesc nativeDesc;
        // ...\Extensions\<this>\ -> ...\Extensions; --native-extensions <folder> for the tests (a build's Extensions).
        const wchar_t* nativeFolder = Arg(argc, argv, L"--native-extensions");
        nativeDesc.extensions = nativeFolder ? std::filesystem::path(nativeFolder) : std::filesystem::path(ExeFolder()).parent_path().parent_path();
        nativeDesc.chain.read = [nativeChain](const std::string& path, std::vector<uint8_t>& bytes) {
            assets::ClientFiles* chain = nativeChain->load(std::memory_order_acquire);
            if (!chain) return false;  // the client's archives are not all open yet
            constexpr uint64_t kMaxBytes = 64ull << 20;
            const std::filesystem::path loose = chain->LoosePath(path);
            if (!loose.empty())
            {
                // A loose file: read from the disk as it is now (a patch folder's sizes are those of its scan).
                std::error_code ec;
                const uint64_t size = std::filesystem::file_size(loose, ec);
                if (ec || size > kMaxBytes) return false;
                FILE* file = nullptr;
                if (_wfopen_s(&file, loose.c_str(), L"rb") != 0 || !file) return false;
                bytes.resize(static_cast<size_t>(size));
                const size_t read = size ? std::fread(bytes.data(), 1, bytes.size(), file) : 0;
                std::fclose(file);
                return read == bytes.size();
            }
            auto layout = chain->Layout(path);
            if (!layout || layout.value().size > kMaxBytes) return false;
            bytes.resize(static_cast<size_t>(layout.value().size));
            const assets::FileRange range{ 0, std::as_writable_bytes(std::span(bytes)) };
            auto read = chain->ReadRanges(path, std::span(&range, 1));
            return read && read.value() == bytes.size();
        };
        nativeDesc.chain.stamp = [nativeChain](const std::string& path) -> std::optional<uint64_t> {
            assets::ClientFiles* chain = nativeChain->load(std::memory_order_acquire);
            if (!chain) return std::nullopt;
            const std::filesystem::path loose = chain->LoosePath(path);
            if (loose.empty()) return std::nullopt;  // inside an archive (or absent): never reloaded
            std::error_code ec;
            const uint64_t size = std::filesystem::file_size(loose, ec);
            const auto     time = std::filesystem::last_write_time(loose, ec);
            if (ec) return std::nullopt;
            return size * 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(time.time_since_epoch().count());
        };
        nativeDesc.log   = render::Logger(RenderLine, nullptr);
        nativeDesc.watch = true;
        nativePrograms   = render::native::Registry::Create(std::move(nativeDesc));
    }

    // The probe's result, for the switch: Vulkan starts only when the terminal asks, after the start's probe (which lets
    // the loader go).
    std::promise<void>        probeDone;
    std::shared_future<void>  probeFuture = probeDone.get_future().share();
    render::ProbeResult       probeResult;

    gateway::GxSwitchOptions switchOptions;
    switchOptions.probe       = RenderOptions(argc, argv, terminalPid);
    switchOptions.probeDone   = std::move(probeFuture);
    switchOptions.probeResult = &probeResult;
    switchOptions.shaders        = shaders;
    switchOptions.nativePrograms = nativePrograms;
    switchOptions.taskScheduler  = &scheduler.Tasks();
    {
        // Where the switch writes the texels on their way to an image (the terminal's Render.SwitchTexelStaging).
        const wchar_t* staging          = Arg(argc, argv, L"--texel-staging");
        switchOptions.systemTexelStaging = staging && _wcsicmp(staging, L"system") == 0;
        foundation::Log::Info("host: gx switch: texels on their way to an image written into {} (--texel-staging {}, the terminal's "
                              "Render.SwitchTexelStaging)",
                              switchOptions.systemTexelStaging ? "a ring in the system's memory, copied from by the GPU across the bus"
                                                               : "the GPU's own memory seen through the bus (ReBAR), at the PCIe link's rate",
                              switchOptions.systemTexelStaging ? "system" : "device");
    }
    {
        // How far the GPU got in each frame, read back only when the device is lost (the terminal's
        // Render.SwitchGpuTrail; without the argument, level 1).
        const wchar_t* trail   = Arg(argc, argv, L"--gpu-trail");
        switchOptions.gpuTrail = trail ? static_cast<uint32_t>(std::clamp(_wtoi(trail), 0, 3)) : 1u;
        static const char* kTrail[] = { "off: a lost device says only VK_EXT_device_fault's report",
                                        "frames, render passes, copies and native passes marked on the GPU",
                                        "frames, render passes, copies, native passes and every draw (with its register files' addresses) "
                                        "marked on the GPU",
                                        "as 2, and NVIDIA's device diagnostics asked (resource tracking, automatic checkpoints)" };
        foundation::Log::Info("host: gx switch: GPU trail level {} ({}; read only when the device is lost; --gpu-trail, the terminal's "
                              "Render.SwitchGpuTrail)",
                              switchOptions.gpuTrail, kTrail[switchOptions.gpuTrail]);
    }
    // The switch's pipelines kept for the next start, beside the game's own cache: <game>\Cache\wxl-host
    // (the log is <game>\Logs\wxl-host.log).
    const wchar_t* switchLog = Arg(argc, argv, L"--log");
    if (switchLog && _wcsicmp(std::filesystem::path(switchLog).parent_path().filename().c_str(), L"Logs") == 0)
    {
        const wchar_t*              logPath = switchLog;
        std::error_code             ec;
        const std::filesystem::path folder = std::filesystem::path(logPath).parent_path().parent_path() / L"Cache" / L"wxl-host";
        std::filesystem::create_directories(folder, ec);
        const std::u8string file = (folder / L"switch-pipelines.bin").u8string();
        switchOptions.pipelineCacheFile.assign(reinterpret_cast<const char*>(file.data()), file.size());
    }
    gateway::GxSwitchGateway gxSwitch(link, std::move(switchOptions));
    gxSwitch.Register();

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
        for (int i = 1; i + 1 < argc; ++i)
        {
            if (argv[i][0] == L'-' && argv[i][1] == L'-' && argv[i + 1][0] != L'-')
                pluginOptions.commandArgs[Narrow(argv[i])] = Narrow(argv[i + 1]);
        }
    }
    gateway::PluginHost pluginHost(link, std::move(pluginOptions));
    pluginHost.Register();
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

    // The renderer's start (wxl_docs: host/vulkan-design/hardware.md): the Vulkan 1.3 floor checked on every
    // GPU and the GPU chosen like Wow.exe's, on a thread of its own after the handshake, below normal priority:
    // the client waits for none of it (its cost is in the line). Nothing asks the host to render yet, so Vulkan is
    // let go after.
    // Below the floor there is no fallback once the game renders through the host; until then
    // (--render-floor log, the default) the line says so and the game goes on as before. The default is an assumption.
    std::jthread renderProbe;
    {
        const wchar_t* probeMode = Arg(argc, argv, L"--render-probe");
        const wchar_t* floorMode = Arg(argc, argv, L"--render-floor");
        const bool     fatal     = floorMode && std::wcscmp(floorMode, L"fatal") == 0;
        if (probeMode && std::wcscmp(probeMode, L"off") == 0)
        {
            foundation::Log::Info("host: render probe off (--render-probe off): Vulkan not started");
            probeResult.fatalReason = "--render-probe off";
            probeDone.set_value();
        }
        else
            renderProbe = std::jthread([options = RenderOptions(argc, argv, terminalPid), fatal, &link, &probeDone, &probeResult] {
                SetThreadDescription(GetCurrentThread(), L"wxl-host-render-probe");
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                probeResult = render::Probe(options, render::Logger(RenderLine, nullptr));
                probeDone.set_value();
                foundation::Log::Info("host: {}", probeResult.line);
                if (probeResult.floorMet) return;
                if (fatal) link.Fatal(probeResult.fatalReason.c_str());
                foundation::Log::Info("host: render: below the floor the game stops with this reason once it renders through the host"
                                      "; in the D3D9 mode (Render.VulkanBackend off) the game goes on "
                                      "(--render-floor log)");
            });
    }

    // Periodic line, in the style of the WarcraftXL profiler lines (wxl_docs: host/architecture/lifecycle.md#log).
    std::jthread periodic([&link, &files, &gxSwitch, &pluginHost](std::stop_token stop) {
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
            gxSwitch.LogPeriodic();
            pluginHost.LogPeriodic();
        }
    });

    const std::string reason = link.RunIngest();
    periodic.request_stop();
    periodic.join();
    if (renderProbe.joinable()) renderProbe.join();
    pluginHost.StopAll();
    gxSwitch.Stop();
    // The background build reads through the file service: it stops before the service goes.
    shaders->Stop();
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
