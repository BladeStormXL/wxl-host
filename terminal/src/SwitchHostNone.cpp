// The terminal's side of the Vulkan switch in a build without Vulkan (SwitchHost.hpp): there is none.

#include "SwitchHost.hpp"

#include <wxl/Log.hpp>

namespace wxl::host::terminal::switchhost
{
    void SwitchHost::Configure(const RenderSettings& render, int, const std::wstring&, TerminalLink&, FatalFn)
    {
        if (render.VulkanBackend)
            wxl::Log::Warn("terminal: Render.VulkanBackend is on but this build has no Vulkan (WXL_HOST_VULKAN=OFF): the game runs on "
                           "the client's Direct3D 9");
    }

    void SwitchHost::EngineReady() {}

    void SwitchHost::Start(const GxSettings&, const RenderSettings&) {}

    void SwitchHost::Follow(const RenderSettings&) {}

    void SwitchHost::Stop() {}

    void SwitchHost::Update(const GxSettings&) {}

    void SwitchHost::WorldRender() {}

    void SwitchHost::WorldSceneEnd() {}

    void SwitchHost::WorldRenderEnd(const RenderSettings&) {}

    void SwitchHost::Frame(const GxSettings&) {}

    void SwitchHost::WorldEnter() {}

    void SwitchHost::WorldLeave() {}
}
