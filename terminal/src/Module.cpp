// wxl-host (terminal): the x86 extension that starts the x64 engine, keeps the link with it, and stops
// the game when the engine is missing, has another protocol, or dies (no fallback path,
// wxl_docs: host/architecture/overview.md#no-fallback-path).
//
// Loaded at the "startup" stage (wxl.json; entry of InitializeGlobal 0x004067F0), before
// ClientServices::LoadCDKey 0x006B0190 opens the client's first archive (Data\base.MPQ, at 0x00406846): the link is up
// and the file bridge attached before any file of the client. Ready then: Storm, the current folder, SFile's
// paths, the log, the core's services and detours. Not ready: the command line, the CVars (the locale is read at
// OpenArchives 0x00405DD0), the console, the client's events (OnUpdate comes later).
//
// Early launch (setting Terminal.EarlyLaunch): OnStart launches the engine and attaches the bridge without
// waiting; the client's main thread waits for the handshake at its first file call, inside the bridge's first call
// (TerminalLink::EnsureReady). A failure there stops the game. Log line, once the engine is up:
//   terminal: engine ready (pid <p>): CreateProcessW <ms>, created at <ms>, ready at <ms>, first need at <ms> on <thread>,
//   Wow.exe waited <ms> for it (<mode>); Wow.exe was <ms> old at the launch

#include "FilesSettings.settings.hpp"
#include "GxSettings.settings.hpp"
#include "HostSettings.hpp"
#include "RenderSettings.settings.hpp"
#include "TerminalSettings.settings.hpp"
#include "bridges/FilesBridge.hpp"
#include "bridges/HostBridge.hpp"
#include "bridges/gx/GxBridge.hpp"
#include "bridges/gx/GxCapture.hpp"
#include "bridges/gx/GxDeviceVk.hpp"
#include "bridges/gx/GxNative.hpp"
#include "bridges/gx/NativeM2.hpp"
#include "bridges/gx/SceneTags.hpp"
#include "LongLog.hpp"
#include "wxl/host/cpu/Features.hpp"
#include "wxl/host/kernels/Kernels.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/offsets/free/S.hpp>
#include <wxl/wxl.hpp>

#include <windows.h>
#include <winternl.h>

#include <algorithm>

#include <cstdio>
#include <cstring>
#include <string>

using namespace wxl;

namespace
{
    std::wstring FolderOf(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
    }

    std::wstring ModulePath(HMODULE module)
    {
        wchar_t path[MAX_PATH];
        const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
        return std::wstring(path, n);
    }

    HMODULE ThisModule()
    {
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ThisModule), &module);
        return module;
    }

    /// When the loader of Wow.exe made the entries of Wow.exe and of WarcraftXL.dll, in ms from the process' creation
    /// (-1 unknown): LDR_DATA_TABLE_ENTRY::LoadTime, offset 0x88 in x86 Windows 8 to 11 (not in winternl.h: every
    /// value is checked to lie between the creation and now). The entry is made once the file is mapped (measured
    /// on the engine's DLL), so "WarcraftXL.dll mapped at" bounds when wxl-core's DllMain could act: the
    /// window an earlier launch of the engine would have.
    struct LoaderTimes
    {
        double wow  = -1;
        double core = -1;
    };

    LoaderTimes ReadLoaderTimes()
    {
        LoaderTimes t;
        FILETIME    created, exited, kernel, user, now;
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
        GetSystemTimePreciseAsFileTime(&now);
        const auto     ticks = [](const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        const uint64_t c = ticks(created), n = ticks(now);
        const auto     ms = [&](uint64_t at) { return at >= c && at <= n ? static_cast<double>(at - c) / 10000.0 : -1.0; };
        const void*    core = GetModuleHandleW(L"WarcraftXL.dll");
        const PEB*        peb  = NtCurrentTeb()->ProcessEnvironmentBlock;
        const LIST_ENTRY* head = &peb->Ldr->InMemoryOrderModuleList;
        bool              first = true;
        for (const LIST_ENTRY* link = head->Flink; link && link != head; link = link->Flink)
        {
            const auto* entry = reinterpret_cast<const uint8_t*>(link) - 0x08;  // InMemoryOrderLinks
            const void* base  = *reinterpret_cast<void* const*>(entry + 0x18);  // DllBase
            uint64_t    at    = 0;
            std::memcpy(&at, entry + 0x88, sizeof at);                          // LoadTime
            if (first) t.wow = ms(at);
            if (core && base == core) t.core = ms(at);
            first = false;
        }
        return t;
    }

    /// How long this process (Wow.exe) has existed, in ms.
    double ProcessAgeMillis()
    {
        FILETIME created, exited, kernel, user, now;
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
        GetSystemTimePreciseAsFileTime(&now);
        const auto ticks = [](const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        return static_cast<double>(ticks(now) - ticks(created)) / 10000.0;
    }

    constexpr uintptr_t kReleaseD3dResources = 0x00690150; ///< CGxDeviceD3d::IReleaseD3dResources (wxl/offsets/CGxDeviceD3d.hpp)

    using ReleaseResourcesFn = void(__fastcall*)(void* self, void* edx, int32_t freeTextures);
    Hook<ReleaseResourcesFn>        g_releaseResources;

    /// The client lets its device's objects go before each of its Resets and before it destroys the device: the
    /// capture forgets the shader registers it holds, which the device no longer keeps.
    void __fastcall ReleaseResourcesDetour(void* self, void* edx, int32_t freeTextures)
    {
        wxl::host::terminal::gx::capture::RegistersLost();
        g_releaseResources(self, edx, freeTextures);
    }

    /// Stops the game through the client's error path; never returns.
    [[noreturn]] void StopTheGame(const char* reason)
    {
        Log::Error("terminal: FATAL {} - the game stops (no fallback without the engine)", reason);
        const auto fatal = reinterpret_cast<offsets::SErrDisplayAppFatalFn>(offsets::SErrDisplayAppFatal);
        fatal("wxl-host: %s", reason);
        // SErrDisplayAppFatal exits the process; should it ever return, leave anyway.
        MessageBoxA(nullptr, reason, "wxl-host", MB_OK | MB_ICONERROR);
        ExitProcess(1);
    }
}

class Terminal : public Extension
{
    wxl::host::terminal::TerminalLink m_link;
    wxl::host::terminal::MultiSettings<TerminalSettings, FilesSettings, GxSettings, RenderSettings> m_allSettings;
    Listener                   m_renderFollow;
    bool                       m_vulkanBackend = false; ///< Render.VulkanBackend, read at the start
    bool                       m_switchCapture = false; ///< Gx.Capture as last read while the switch runs
    bool                       m_switchCaptureDone = false;
    uint32_t                   m_switchFrames  = 0;
    int64_t                    m_switchRoll   = 0;      ///< QPC of the last "gx switch (periodic ...)" line
    uint32_t                   m_frame = 0;
    uint32_t                   m_startThread = 0;
    double                     m_ageAtLaunch = 0;
    LoaderTimes                m_loader;

    void OnStart() override
    {
        const std::wstring folder = FolderOf(ModulePath(ThisModule()));
        const std::wstring game   = FolderOf(ModulePath(nullptr));

        wxl::host::terminal::StartOptions options;
        options.enginePath = folder + L"\\wxl-host64.exe";
        options.logPath    = game + L"\\Logs\\wxl-host.log";
        options.errorsDir  = game + L"\\Errors";

        m_allSettings.Start();
        const auto& sTerm   = m_allSettings.Get<TerminalSettings>();
        const auto& sFiles  = m_allSettings.Get<FilesSettings>();
        const auto& sRender = m_allSettings.Get<RenderSettings>();
        const auto& sGx     = m_allSettings.Get<GxSettings>();

        const bool early = sTerm.EarlyLaunch;
        // The engine's file service, on its command line (the engine logs what it took and why).
        static const wchar_t* kOpenData[] = { L"inline", L"lane", L"none" };
        options.extraArguments = std::wstring(L"--open-data ") + kOpenData[std::clamp(sFiles.OpenData, 0, 2)] +
                                 L" --io-latency " + std::to_wstring(std::max(0, sFiles.LatencyThreads)) + L" --io-bulk " +
                                 std::to_wstring(std::max(0, sFiles.BulkThreads)) + (sFiles.FileTrace ? L"" : L" --file-trace off") +
                                 (sFiles.Inflate == 0 ? L" --inflate zlib" : L" --inflate libdeflate");
        // The kernels' level, chosen here from the processor and given to the engine, which logs its own.
        wxl::host::kernels::Request kernels;
        if (!wxl::host::kernels::ParseRequest(sTerm.Kernels, kernels))
            Log::Warn("terminal: Terminal.Kernels '{}' not understood (auto, sse2, sse42, avx2 or avx512): auto", sTerm.Kernels);
        Log::Info("terminal: {}", wxl::host::kernels::Select(kernels, wxl::host::cpu::Detect()).line);
        const char* kernelsArg = kernels.automatic ? "auto" : wxl::host::kernels::LevelName(kernels.cap);
        options.extraArguments += L" --kernels " + std::wstring(kernelsArg, kernelsArg + std::strlen(kernelsArg));
        // The renderer's start, on the engine's command line.
        const std::string& adapter = sRender.Adapter;
        if (!adapter.empty() && adapter.find_first_of(" \t\"") == std::string::npos)
            options.extraArguments += L" --render-adapter " + std::wstring(adapter.begin(), adapter.end());
        else if (!adapter.empty())
            Log::Warn("terminal: Render.Adapter '{}' ignored: an index or vvvv:dddd, without spaces", adapter);
        // The switch asks the engine which GPU it renders on: the probe's answer (RenderGpuReply). Without it the engine
        // answers "no GPU" and the game would stop: Render.Probe off does not apply then.
        if (!sRender.Probe && !sRender.VulkanBackend) options.extraArguments += L" --render-probe off";
        if (!sRender.Probe && sRender.VulkanBackend)
            Log::Info("terminal: Render.Probe off ignored: Render.VulkanBackend needs the engine's GPU probe");
        if (sRender.Floor == 1 || sRender.VulkanBackend) options.extraArguments += L" --render-floor fatal";
        // The per-draw timers' sample, the terminal's capture timers and the engine's (on its command line).
        const int timingSample = std::clamp(sGx.TimingSample, 1, 64);
        options.extraArguments += L" --timing-sample " + std::to_wstring(timingSample);
        wxl::host::terminal::gx::capture::SetCostSample(static_cast<uint32_t>(timingSample));
        // Where the engine writes the texels on their way to an image (read at the engine's start).
        options.extraArguments += sRender.SwitchTexelsInSystemMemory ? L" --texel-staging system" : L" --texel-staging device";
        // How far the GPU got, for a lost device's report (read at the engine's start).
        options.extraArguments += L" --gpu-trail " + std::to_wstring(std::clamp(sRender.SwitchGpuTrail, 0, 3));
        Log::Info("terminal: the switch's texels written by the engine into {} (Render.SwitchTexelsInSystemMemory)",
                  sRender.SwitchTexelsInSystemMemory ? "the system's memory, copied by the GPU" : "the GPU's memory through the bus");
        Log::Info("terminal: capture and engine timers (Gx.TimingSample): {}; a draw and a constants write are timed one call in {} and "
                  "scaled, the other calls every time",
                  timingSample == 1 ? "every call" : "sampled", timingSample);
        m_vulkanBackend = sRender.VulkanBackend;
        // wxl.gxnative in both modes (Available() answers 0 with the client's D3D9).
        wxl::host::terminal::gx::native::Publish(m_vulkanBackend);
        if (m_vulkanBackend)
        {
            wxl::host::terminal::gx::vkdevice::RegisterMessages(m_link);
            if (!wxl::host::terminal::gx::vkdevice::InstallFactory(m_link, &StopTheGame))
                StopTheGame("Render.VulkanBackend is on but this core has no wxl.graphics.device v2 (see wxl-core.log)");
        }
        m_startThread    = GetCurrentThreadId();
        m_ageAtLaunch    = ProcessAgeMillis();
        m_loader         = ReadLoaderTimes();

        m_link.OnFatal([](const char* reason) { StopTheGame(reason); });
        m_link.OnReady([this, early] {
            const auto& t    = m_link.Times();
            const bool  main = GetCurrentThreadId() == m_startThread;
            Log::Info("terminal {}: engine ready (pid {}): CreateProcessW {:.1f} ms, created at {:.1f}, ready at {:.1f}, first need at {:.1f} on "
                      "{}, Wow.exe waited {:.1f} ms for it ({}); Wow.exe was {:.1f} ms old at the launch (its loader at {:.1f}, WarcraftXL.dll mapped "
                      "at {:.1f}); protocol {}.{} schema 0x{:016X}, "
                      "arena {} MiB, {} slots",
                      Version(), m_link.EnginePid(), t.createCallMs, t.createdAtMs, t.readyAtMs, t.neededAtMs,
                      main ? "the main thread" : "another thread", t.waitedMs,
                      early ? "EarlyLaunch: launched at load, awaited at the first file call" : "EarlyLaunch off: awaited at load",
                      m_ageAtLaunch, m_loader.wow, m_loader.core, wxl::host::protocol::kVersionMajor, wxl::host::protocol::kVersionMinor,
                      wxl::host::protocol::kSchemaHash,
                      m_link.Header().arenaBytes >> 20, m_link.Header().syncSlotCount);
        });
        std::string error;
        if (!m_link.Launch(options, error)) StopTheGame(error.c_str());
        wxl::host::terminal::hostbridge::Publish(m_link, folder);
        m_link.SetActivity(wxl::host::transport::Activity::Active);
        if (!early && !m_link.WaitReady(error)) StopTheGame(error.c_str());

        // Every archive and file of the client through the engine; Wow.exe opens none itself. Attaching
        // needs no engine: the bridge's first call waits for it (TerminalLink::EnsureReady).
        wxl::host::terminal::files::SetReportMissing(sFiles.MissingNames);
        wxl::host::terminal::files::SetExistsInArchives(sFiles.ExistsInArchives);
        if (!wxl::host::terminal::files::Install(m_link, &StopTheGame)) StopTheGame("the file bridge did not attach (see wxl-core.log)");
        if (early)
            Log::Info("terminal {}: engine launched at load (Wow.exe {:.1f} ms old), awaited at the first file call (EarlyLaunch)", Version(),
                      m_ageAtLaunch);

        if (m_vulkanBackend)
        {
            wxl::host::terminal::gx::capture::SetLogger([](const char* line) { wxl::host::terminal::LogLong(line); });
            m_switchCapture = m_allSettings.Get<GxSettings>().Capture;
            Log::Info("gx switch: Gx.Stream does not apply (no D3D9 device); Gx.Capture writes a "
                      "keyframe of the switch's stream and the engine's image of it{}",
                      m_switchCapture ? " (on: after the first 300 frames)" : "");
            wxl::host::terminal::gx::vkdevice::SetOptions(sRender.SwitchFramesInFlight, sRender.SwitchShadowAnisotropy);
            wxl::host::terminal::gx::vkdevice::SetCaptureDeltas(sRender.SwitchCaptureDeltas);
            wxl::host::terminal::gx::vkdevice::SetPipelineWarm(sRender.SwitchPipelineWarm);
            wxl::host::terminal::gx::vkdevice::SetAlphaTestVariants(sRender.SwitchAlphaTestVariants);
            wxl::host::terminal::gx::vkdevice::SetDisplayCheck(sRender.SwitchDisplayCheck);
            wxl::host::terminal::gx::vkdevice::SetNativePasses(sRender.SwitchNativePasses);
            wxl::host::terminal::gx::scenetags::Install();
            wxl::host::terminal::gx::nativem2::SetEnabled(sRender.SwitchNativeM2);
            wxl::host::terminal::gx::nativem2::SetDebugTint(sRender.SwitchNativeM2DebugTint);
            wxl::host::terminal::gx::nativem2::Install();
            m_renderFollow = On(m_allSettings.Changed(), [this](const SettingChangedArgs&) {
                const auto& r = m_allSettings.Get<RenderSettings>();
                wxl::host::terminal::gx::vkdevice::SetOptions(r.SwitchFramesInFlight, r.SwitchShadowAnisotropy);
                wxl::host::terminal::gx::vkdevice::SetCaptureDeltas(r.SwitchCaptureDeltas);
                wxl::host::terminal::gx::vkdevice::SetPipelineWarm(r.SwitchPipelineWarm);
                wxl::host::terminal::gx::vkdevice::SetAlphaTestVariants(r.SwitchAlphaTestVariants);
                wxl::host::terminal::gx::vkdevice::SetDisplayCheck(r.SwitchDisplayCheck);
                wxl::host::terminal::gx::vkdevice::SetNativePasses(r.SwitchNativePasses);
                wxl::host::terminal::gx::nativem2::SetEnabled(r.SwitchNativeM2);
                wxl::host::terminal::gx::nativem2::SetDebugTint(r.SwitchNativeM2DebugTint);
            });
            return;
        }

        // The GX stream observer and the capture (D3D9 mode).
        wxl::host::terminal::gxbridge::Install(sGx.Stream, sGx.Capture, sGx.CaptureFrames, sGx.CaptureMirror);

        // The release before the client's own (IReleaseD3dResources) is attached once: it costs nothing a frame.
        if (!g_releaseResources.Attach("CGxDeviceD3d::IReleaseD3dResources (gx capture)", kReleaseD3dResources, &ReleaseResourcesDetour))
            Log::Warn("gx capture: CGxDeviceD3d::IReleaseD3dResources 0x{:08X} not hooked: the capture keeps its shader registers across a reset",
                      kReleaseD3dResources);
    }

    void OnStop() override
    {
        wxl::host::terminal::gx::nativem2::Shutdown();
        wxl::host::terminal::gx::scenetags::Shutdown();
        wxl::host::terminal::gx::vkdevice::Shutdown();
        wxl::host::terminal::gxbridge::Stop();
        wxl::host::terminal::files::Stopping();
        m_link.Stop();
        Log::Info("terminal: engine stopped");
    }

    void RollSwitch(const char* when, bool force)
    {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const int interval = m_allSettings.Get<GxSettings>().StreamInterval > 0 ? m_allSettings.Get<GxSettings>().StreamInterval : 60;
        if (!force && now.QuadPart - m_switchRoll < int64_t(interval) * frequency.QuadPart) return;
        m_switchRoll = now.QuadPart;
        const std::string line = wxl::host::terminal::gx::vkdevice::Roll(when);
        if (!line.empty()) wxl::host::terminal::LogLong(line);
        const std::string native = wxl::host::terminal::gx::native::Roll(when);
        if (!native.empty()) wxl::host::terminal::LogLong(native);
        const std::string m2Line = wxl::host::terminal::gx::nativem2::Roll(when);
        if (!m2Line.empty()) wxl::host::terminal::LogLong(m2Line);
    }

    void OnUpdate(float dt, uint32_t) override
    {
        m_link.FrameBegin(++m_frame, static_cast<uint32_t>(dt * 1e6f));
        wxl::host::terminal::files::Tick();
        if (m_vulkanBackend)
        {
            RollSwitch("periodic", false);
            return;
        }
    }

    /// The world's frame block, at its begin and its end (wxl.gxnative v3).
    void OnWorldRender(void*) override
    {
        if (m_vulkanBackend) wxl::host::terminal::gx::native::WorldBegin();
    }

    void OnWorldSceneEnd(void*, void*) override
    {
        if (m_vulkanBackend) wxl::host::terminal::gx::native::WorldEnd();
    }

    /// Render.SwitchNativePassTest: the test pass over the world (before the interface).
    void OnWorldRenderEnd(void*) override
    {
        if (m_vulkanBackend) wxl::host::terminal::gx::native::TestPass(m_allSettings.Get<RenderSettings>().SwitchNativePassTest);
    }

    void OnFrame(void*) override
    {
        if (m_vulkanBackend)
        {
            // Gx.Capture: armed when set (its rising edge), or once the switch has shown 300 frames when it was set at
            // the start (an estimate: the login screen's interface is up by then).
            const bool capture = m_allSettings.Get<GxSettings>().Capture;
            if (capture && !m_switchCapture)
            {
                wxl::host::terminal::gx::vkdevice::ArmKeyframe();
                m_switchCaptureDone = true;
            }
            if (capture && m_switchCapture && !m_switchCaptureDone && ++m_switchFrames >= 300 && wxl::host::terminal::gx::vkdevice::Active())
                m_switchCaptureDone = wxl::host::terminal::gx::vkdevice::ArmKeyframe();
            m_switchCapture = capture;
            m_link.FrameEnd(m_frame);
            return;
        }
        const auto& gx = m_allSettings.Get<GxSettings>();
        wxl::host::terminal::gxbridge::OnFrame(gx.StreamInterval, gx.Capture, gx.CaptureFrames, gx.CaptureMirror);
        m_link.FrameEnd(m_frame);
    }

    void OnWorldEnter(MapId map) override
    {
        if (m_vulkanBackend)
        {
            RollSwitch("world enter", true);
            return;
        }
        wxl::host::terminal::gxbridge::WorldEnter(map);
    }

    void OnWorldLeave(MapId map) override
    {
        if (m_vulkanBackend)
        {
            wxl::host::terminal::gx::nativem2::Reset();
            RollSwitch("world leave", true);
            return;
        }
        wxl::host::terminal::gxbridge::WorldLeave(map);
    }
};

Export<Terminal> extension;
