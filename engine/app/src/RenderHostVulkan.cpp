// The engine's Vulkan side in a build with Vulkan (RenderHost.hpp).

#include "RenderHost.hpp"

#include "CommandLine.hpp"
#include "GameShaders.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/gateway/GxSwitchGateway.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/render/Probe.hpp"
#include "wxl/host/render/legacy/Dx9ShaderLibrary.hpp"
#include "wxl/host/render/native/NativeShaders.hpp"
#include "wxl/host/runtime/Scheduler.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <future>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace wxl::host::app
{
    using namespace cmdline;

    namespace
    {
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

        /// The renderer's lines, in the engine's log ("host: render: ...").
        void RenderLine(void*, render::LogLevel level, std::string_view line)
        {
            foundation::Log::Info("host: {}{}", level == render::LogLevel::Error ? "error: " : level == render::LogLevel::Warning ? "warning: " : "", line);
        }

        /// The native programs' files: read from the client's data chain (Shaders\Native\<extension>\<name>.spv, a loose
        /// file of a patch folder read again when it changes), then from <game>\Extensions\<extension>\shaders.
        void ChainAccess(render::native::RegistryDesc& desc, std::shared_ptr<std::atomic<assets::ClientFiles*>> chain)
        {
            desc.chain.read = [chain](const std::string& path, std::vector<uint8_t>& bytes) {
                assets::ClientFiles* files = chain->load(std::memory_order_acquire);
                if (!files) return false;  // the client's archives are not all open yet
                constexpr uint64_t kMaxBytes = 64ull << 20;
                const std::filesystem::path loose = files->LoosePath(path);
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
                auto layout = files->Layout(path);
                if (!layout || layout.value().size > kMaxBytes) return false;
                bytes.resize(static_cast<size_t>(layout.value().size));
                const assets::FileRange range{ 0, std::as_writable_bytes(std::span(bytes)) };
                auto read = files->ReadRanges(path, std::span(&range, 1));
                return read && read.value() == bytes.size();
            };
            desc.chain.stamp = [chain](const std::string& path) -> std::optional<uint64_t> {
                assets::ClientFiles* files = chain->load(std::memory_order_acquire);
                if (!files) return std::nullopt;
                const std::filesystem::path loose = files->LoosePath(path);
                if (loose.empty()) return std::nullopt;  // inside an archive (or absent): never reloaded
                std::error_code ec;
                const uint64_t size = std::filesystem::file_size(loose, ec);
                const auto     time = std::filesystem::last_write_time(loose, ec);
                if (ec) return std::nullopt;
                return size * 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(time.time_since_epoch().count());
            };
        }
    }

    struct RenderHost::State
    {
        link::EngineLink&   engine;
        runtime::Scheduler& scheduler;
        int                 argc;
        wchar_t**           argv;
        uint32_t            terminalPid;
        bool                selected = false;

        /// Every program the switch translated from the game's Direct3D 9 bytecode, kept in <game>\Cache\VulkanShaders.
        std::shared_ptr<render::legacy::Dx9ShaderLibrary> shaders;
        std::shared_ptr<render::native::Registry>         nativePrograms;

        /// The probe's result, for the switch: Vulkan starts only when the terminal asks, after the start's probe (which
        /// lets the loader go).
        std::promise<void>                        probeDone;
        render::ProbeResult                       probeResult;
        std::unique_ptr<gateway::GxSwitchGateway> gxSwitch;
        std::jthread                              probe;

        State(link::EngineLink& e, runtime::Scheduler& s, int c, wchar_t** v, uint32_t pid)
            : engine(e), scheduler(s), argc(c), argv(v), terminalPid(pid)
        {
        }
    };

    bool RenderHost::Selected(int argc, wchar_t** argv) { return Flag(argc, argv, L"--render-vulkan"); }

    uint32_t RenderHost::ExternalThreads(int argc, wchar_t** argv) { return Selected(argc, argv) ? 1u : 0u; }

    RenderHost::RenderHost(link::EngineLink& link, runtime::Scheduler& scheduler, int argc, wchar_t** argv, uint32_t terminalPid)
        : m_state(std::make_unique<State>(link, scheduler, argc, argv, terminalPid))
    {
        State& s   = *m_state;
        s.selected = Selected(argc, argv);
        if (!s.selected)
        {
            foundation::Log::Info("host: render: Vulkan not selected (no --render-vulkan, the terminal's Render.VulkanBackend off): "
                                  "no shader library, native programs or switch thread, and the Vulkan loader is not loaded");
            return;
        }
        // The library's pack is read now, on a thread of its own.
        render::legacy::Dx9ShaderLibraryDesc shaderDesc;
        shaderDesc.folder = ShaderFolderOf(Arg(argc, argv, L"--log"));
        shaderDesc.log    = render::Logger(RenderLine, nullptr);
        s.shaders         = render::legacy::Dx9ShaderLibrary::Open(std::move(shaderDesc));
    }

    RenderHost::~RenderHost() = default;

    void RenderHost::OnChainReady(assets::ClientFiles& chain)
    {
        if (m_state->shaders) m_state->shaders->BuildBase(BlsSourceOf(chain));
    }

    void RenderHost::Register(const std::shared_ptr<std::atomic<assets::ClientFiles*>>& chain)
    {
        State& s = *m_state;
        if (!s.selected) return;
        // The native programs the switch's native passes run (wxl/host/render/native/NativeShaders.hpp); the free files
        // are watched for changes.
        {
            render::native::RegistryDesc nativeDesc;
            // ...\Extensions\<this>\ -> ...\Extensions; --native-extensions <folder> for the tests (a build's Extensions).
            const wchar_t* nativeFolder = Arg(s.argc, s.argv, L"--native-extensions");
            nativeDesc.extensions = nativeFolder ? std::filesystem::path(nativeFolder) : std::filesystem::path(ExeFolder()).parent_path().parent_path();
            ChainAccess(nativeDesc, chain);
            nativeDesc.log   = render::Logger(RenderLine, nullptr);
            nativeDesc.watch = true;
            s.nativePrograms = render::native::Registry::Create(std::move(nativeDesc));
        }

        gateway::GxSwitchOptions switchOptions;
        switchOptions.probe          = RenderOptions(s.argc, s.argv, s.terminalPid);
        switchOptions.probeDone      = s.probeDone.get_future().share();
        switchOptions.probeResult    = &s.probeResult;
        switchOptions.shaders        = s.shaders;
        switchOptions.nativePrograms = s.nativePrograms;
        switchOptions.taskScheduler  = &s.scheduler.Tasks();
        {
            // Where the switch writes the texels on their way to an image (the terminal's Render.SwitchTexelStaging).
            const wchar_t* staging           = Arg(s.argc, s.argv, L"--texel-staging");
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
            const wchar_t* trail   = Arg(s.argc, s.argv, L"--gpu-trail");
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
        const wchar_t* switchLog = Arg(s.argc, s.argv, L"--log");
        if (switchLog && _wcsicmp(std::filesystem::path(switchLog).parent_path().filename().c_str(), L"Logs") == 0)
        {
            std::error_code             ec;
            const std::filesystem::path folder = std::filesystem::path(switchLog).parent_path().parent_path() / L"Cache" / L"wxl-host";
            std::filesystem::create_directories(folder, ec);
            const std::u8string file = (folder / L"switch-pipelines.bin").u8string();
            switchOptions.pipelineCacheFile.assign(reinterpret_cast<const char*>(file.data()), file.size());
        }
        s.gxSwitch = std::make_unique<gateway::GxSwitchGateway>(s.engine, std::move(switchOptions));
        s.gxSwitch->Register();
    }

    void RenderHost::StartProbe()
    {
        State& s = *m_state;
        // The renderer's start (wxl_docs: host/vulkan-design/hardware.md): the Vulkan 1.3 floor checked on every
        // GPU and the GPU chosen like Wow.exe's, on a thread of its own after the handshake, below normal priority:
        // the client waits for none of it (its cost is in the line). Vulkan is let go after; the switch asks for it
        // again when the terminal starts a session.
        // Below the floor there is no fallback once the game renders through the host; until then
        // (--render-floor log, the default) the line says so and the game goes on as before. The default is an assumption.
        const wchar_t* probeMode = Arg(s.argc, s.argv, L"--render-probe");
        const bool     alone     = probeMode && std::wcscmp(probeMode, L"on") == 0;
        if (!s.selected && !alone) return;
        if (!s.selected) foundation::Log::Info("host: render: probe alone (--render-probe on, the terminal's Render.Probe): Vulkan is not selected");
        const wchar_t* floorMode = Arg(s.argc, s.argv, L"--render-floor");
        const bool     fatal     = floorMode && std::wcscmp(floorMode, L"fatal") == 0;
        s.probe = std::jthread([&s, fatal] {
            SetThreadDescription(GetCurrentThread(), L"wxl-host-render-probe");
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            s.probeResult = render::Probe(RenderOptions(s.argc, s.argv, s.terminalPid), render::Logger(RenderLine, nullptr));
            s.probeDone.set_value();
            foundation::Log::Info("host: {}", s.probeResult.line);
            if (s.probeResult.floorMet) return;
            if (fatal) s.engine.Fatal(s.probeResult.fatalReason.c_str());
            foundation::Log::Info("host: render: below the floor the game stops with this reason once it renders through the host"
                                  "; in the D3D9 mode (Render.VulkanBackend off) the game goes on "
                                  "(--render-floor log)");
        });
    }

    void RenderHost::LogPeriodic()
    {
        if (m_state->gxSwitch) m_state->gxSwitch->LogPeriodic();
    }

    void RenderHost::JoinProbe()
    {
        if (m_state->probe.joinable()) m_state->probe.join();
    }

    void RenderHost::Stop()
    {
        if (m_state->gxSwitch) m_state->gxSwitch->Stop();
        if (m_state->shaders) m_state->shaders->Stop();
    }
}
