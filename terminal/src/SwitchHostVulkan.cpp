// The terminal's side of the Vulkan switch in a build with Vulkan (SwitchHost.hpp). The code is what Module.cpp held
// for Render.VulkanBackend: the engine's renderer arguments, the device factory, the settings it follows, the frame events.

#include "SwitchHost.hpp"

#include "LongLog.hpp"
#include "bridges/gx/GxCapture.hpp"
#include "bridges/gx/GxDeviceVk.hpp"
#include "bridges/gx/GxNative.hpp"
#include "bridges/gx/NativeM2.hpp"
#include "bridges/gx/SceneTags.hpp"

#include <wxl/wxl.hpp>

#include <windows.h>

#include <algorithm>
#include <string>

namespace wxl::host::terminal::switchhost
{
    namespace vk = wxl::host::terminal::gx::vkdevice;
    namespace m2 = wxl::host::terminal::gx::nativem2;

    void SwitchHost::Configure(const RenderSettings& render, std::wstring& engineArguments, TerminalLink& link, FatalFn onFatal)
    {
        m_active = render.VulkanBackend;
        // The engine starts nothing of Vulkan unless told: --render-vulkan for the switch (which needs the engine's GPU
        // probe, the answer to its RenderGpuQuery), --render-probe on for the probe alone (Render.Probe, a diagnostic).
        if (m_active)
            engineArguments += L" --render-vulkan";
        else if (render.Probe)
            engineArguments += L" --render-probe on";
        if (m_active || render.Probe)
        {
            const std::string& adapter = render.Adapter;
            if (!adapter.empty() && adapter.find_first_of(" \t\"") == std::string::npos)
                engineArguments += L" --render-adapter " + std::wstring(adapter.begin(), adapter.end());
            else if (!adapter.empty())
                wxl::Log::Warn("terminal: Render.Adapter '{}' ignored: an index or vvvv:dddd, without spaces", adapter);
            if (render.Floor == 1 || m_active) engineArguments += L" --render-floor fatal";
        }
        if (m_active)
        {
            // Where the engine writes the texels on their way to an image (read at the engine's start).
            engineArguments += render.SwitchTexelsInSystemMemory ? L" --texel-staging system" : L" --texel-staging device";
            // How far the GPU got, for a lost device's report (read at the engine's start).
            engineArguments += L" --gpu-trail " + std::to_wstring(std::clamp(render.SwitchGpuTrail, 0, 3));
            wxl::Log::Info("terminal: the switch's texels written by the engine into {} (Render.SwitchTexelsInSystemMemory)",
                           render.SwitchTexelsInSystemMemory ? "the system's memory, copied by the GPU" : "the GPU's memory through the bus");
        }
        // wxl.gxnative in both modes (Available() answers 0 with the client's D3D9).
        wxl::host::terminal::gx::native::Publish(m_active);
        if (m_active)
        {
            vk::RegisterMessages(link);
            if (!vk::InstallFactory(link, onFatal))
                onFatal("Render.VulkanBackend is on but this core has no wxl.graphics.device v2 (see wxl-core.log)");
        }
    }

    void SwitchHost::Start(const GxSettings& gx, const RenderSettings& render)
    {
        wxl::host::terminal::gx::capture::SetLogger([](const char* line) { wxl::host::terminal::LogLong(line); });
        m_capture = gx.Capture;
        wxl::Log::Info("gx switch: Gx.Stream does not apply (no D3D9 device); Gx.Capture writes a "
                       "keyframe of the switch's stream and the engine's image of it{}",
                       m_capture ? " (on: after the first 300 frames)" : "");
        ApplyDevice(render);
        wxl::host::terminal::gx::scenetags::Install();
        ApplyNativeM2(render);
        m2::Install();
    }

    void SwitchHost::ApplyDevice(const RenderSettings& render)
    {
        vk::SetOptions(render.SwitchFramesInFlight, render.SwitchShadowAnisotropy);
        vk::SetCaptureDeltas(render.SwitchCaptureDeltas);
        vk::SetPipelineWarm(render.SwitchPipelineWarm);
        vk::SetAlphaTestVariants(render.SwitchAlphaTestVariants);
        vk::SetDisplayCheck(render.SwitchDisplayCheck);
        vk::SetNativePasses(render.SwitchNativePasses);
        vk::SetKeyedMutex(render.SwitchKeyedMutex);
    }

    void SwitchHost::ApplyNativeM2(const RenderSettings& render)
    {
        m2::SetEnabled(render.SwitchNativeM2);
        m2::SetDebugTint(render.SwitchNativeM2DebugTint);
    }

    void SwitchHost::Follow(const RenderSettings& render)
    {
        ApplyDevice(render);
        ApplyNativeM2(render);
    }

    void SwitchHost::Stop()
    {
        m2::Shutdown();
        wxl::host::terminal::gx::scenetags::Shutdown();
        vk::Shutdown();
    }

    void SwitchHost::Roll(const char* when, bool force, int streamInterval)
    {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const int interval = streamInterval > 0 ? streamInterval : 60;
        if (!force && now.QuadPart - m_roll < int64_t(interval) * frequency.QuadPart) return;
        m_roll = now.QuadPart;
        const std::string line = vk::Roll(when);
        if (!line.empty()) wxl::host::terminal::LogLong(line);
        const std::string native = wxl::host::terminal::gx::native::Roll(when);
        if (!native.empty()) wxl::host::terminal::LogLong(native);
        const std::string m2Line = m2::Roll(when);
        if (!m2Line.empty()) wxl::host::terminal::LogLong(m2Line);
    }

    void SwitchHost::Update(const GxSettings& gx) { Roll("periodic", false, gx.StreamInterval); }

    void SwitchHost::WorldRender() { wxl::host::terminal::gx::native::WorldBegin(); }

    void SwitchHost::WorldSceneEnd() { wxl::host::terminal::gx::native::WorldEnd(); }

    void SwitchHost::WorldRenderEnd(const RenderSettings& render)
    {
        wxl::host::terminal::gx::native::TestPass(render.SwitchNativePassTest);
    }

    void SwitchHost::Frame(const GxSettings& gx)
    {
        const bool capture = gx.Capture;
        if (capture && !m_capture)
        {
            vk::ArmKeyframe();
            m_captureDone = true;
        }
        if (capture && m_capture && !m_captureDone && ++m_frames >= 300 && vk::Active()) m_captureDone = vk::ArmKeyframe();
        m_capture = capture;
    }

    void SwitchHost::WorldEnter() { Roll("world enter", true, 0); }

    void SwitchHost::WorldLeave()
    {
        m2::Reset();
        Roll("world leave", true, 0);
    }
}
