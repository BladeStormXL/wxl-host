// The terminal's side of the Vulkan switch as Module.cpp sees it (Render.VulkanBackend): the engine's renderer arguments,
// the device factory, the settings it follows, and the work it does at the client's frame events. One implementation
// per build: SwitchHostVulkan.cpp, or SwitchHostNone.cpp when the build has no Vulkan (WXL_HOST_VULKAN OFF), where Active()
// stays false and Render.VulkanBackend is refused with a line in the log (the game runs on the client's Direct3D 9).
//
// Every call but Configure, Active, Follow and Stop is made only while Active() is true.

#pragma once

#include "GxSettings.hpp"
#include "RenderSettings.hpp"

#include <cstdint>
#include <string>

namespace wxl::host::terminal
{
    class TerminalLink;
}

namespace wxl::host::terminal::switchhost
{
    using FatalFn = void (*)(const char* reason);

    class SwitchHost
    {
    public:
        /// Before the engine starts. Reads Render.VulkanBackend (at the start only: restart the game); when it is on,
        /// or when Render.Probe asks for the probe alone, adds the renderer's arguments to @p engineArguments, and when
        /// it is on, registers the switch's messages and the device factory (a refusal goes to @p onFatal, which does
        /// not return). Publishes wxl.gxnative.
        void Configure(const RenderSettings& render, std::wstring& engineArguments, TerminalLink& link, FatalFn onFatal);

        /// The game is drawn by the host in Vulkan.
        bool Active() const { return m_active; }

        /// Once the engine is launched and the file bridge attached: the settings applied, the hooks installed.
        void Start(const GxSettings& gx, const RenderSettings& render);

        /// The Render.* settings that are followed live.
        void Follow(const RenderSettings& render);

        /// Ends the switch's hooks and device (the client's stop).
        void Stop();

        /// The client's update: the periodic line, once every Gx.StreamInterval seconds.
        void Update(const GxSettings& gx);

        /// The world's frame block, at its begin and its end (wxl.gxnative v3).
        void WorldRender();
        void WorldSceneEnd();

        /// Render.SwitchNativePassTest: the test pass over the world (before the interface).
        void WorldRenderEnd(const RenderSettings& render);

        /// The client's frame: Gx.Capture armed when set (its rising edge), or once the switch has shown 300 frames
        /// when it was set at the start (an estimate: the login screen's interface is up by then).
        void Frame(const GxSettings& gx);

        void WorldEnter();
        void WorldLeave();

    private:
        void ApplyDevice(const RenderSettings& render);
        void ApplyNativeM2(const RenderSettings& render);
        void Roll(const char* when, bool force, int streamInterval);

        bool     m_active      = false;
        bool     m_capture     = false;  ///< Gx.Capture as last read while the switch runs
        bool     m_captureDone = false;
        uint32_t m_frames      = 0;
        int64_t  m_roll        = 0;      ///< QPC of the last "gx switch (periodic ...)" line
    };
}
