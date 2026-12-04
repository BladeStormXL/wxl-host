// The engine's Vulkan side as Main.cpp sees it: the translated programs of the game's shaders, the native programs, the
// GPU probe and the switch (the gateway that renders the terminal's GX stream). One implementation per build:
// RenderHostVulkan.cpp, or RenderHostNone.cpp when the build has no Vulkan (WXL_HOST_VULKAN OFF).
//
// Nothing of it starts unless the terminal selected Vulkan (--render-vulkan, from Render.VulkanBackend): a Direct3D 9
// session runs no probe, no shader build, no file watch and no switch thread, and does not load the Vulkan loader.
//
// Command line:
//   --render-vulkan                      Vulkan is selected: the probe, the shader library, the native programs and the switch
//   --render-probe on                    the probe alone, for the log, when Vulkan is not selected (Render.Probe)
//   --render-adapter <index|vvvv:dddd>   --render-exe <path>   --render-floor log|fatal   --render-implicit-layers
//   --texel-staging device|system   --gpu-trail 0..3   --native-extensions <folder>   (the switch)
//   --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]   (BuildShaders)
//
// A build without Vulkan answers the terminal's RenderGpuQuery with "no GPU" and the reason (the terminal then stops
// the game with it), and --build-shaders says that the build has no Vulkan and exits with 1.

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace wxl::host::assets
{
    class ClientFiles;
}

namespace wxl::host::link
{
    class EngineLink;
}

namespace wxl::host::runtime
{
    class Scheduler;
}

namespace wxl::host::app
{
    /// --build-shaders <game folder> [--cache <folder>] [--locale <xxXX>]: translates every program of the game's .bls
    /// into the library of <game>\Cache\VulkanShaders (GameShaders.hpp), so that even the first session reads every
    /// program from the pack. Without Vulkan: says so and returns 1.
    int BuildShaders(int argc, wchar_t** argv);

    class RenderHost
    {
    public:
        /// @p argc and @p argv must outlive the object. Opens the translated programs' library (its pack is read on a
        /// thread of its own) when Vulkan is selected; does nothing otherwise.
        RenderHost(link::EngineLink& link, runtime::Scheduler& scheduler, int argc, wchar_t** argv, uint32_t terminalPid);
        ~RenderHost();
        RenderHost(const RenderHost&)            = delete;
        RenderHost& operator=(const RenderHost&) = delete;

        /// Whether the terminal selected Vulkan and the build has it.
        static bool Selected(int argc, wchar_t** argv);

        /// The threads the host adds to the task scheduler's external ones: the switch's when Vulkan is selected.
        static uint32_t ExternalThreads(int argc, wchar_t** argv);

        /// The client's archives are all open: the game's .bls are translated in the background, below normal priority,
        /// so that no draw translates one.
        void OnChainReady(assets::ClientFiles& chain);

        /// The native programs (read from @p chain's files once it is set, and from the extensions' folders) and the
        /// switch's handlers on the link; before EngineLink::Start.
        void Register(const std::shared_ptr<std::atomic<assets::ClientFiles*>>& chain);

        /// The probe on a thread of its own, below normal priority (after the handshake: the client waits for none of it).
        void StartProbe();

        /// The switch's periodic lines.
        void LogPeriodic();

        /// Waits for the probe's thread.
        void JoinProbe();

        /// Ends the switch and the background build.
        void Stop();

    private:
        struct State;
        std::unique_ptr<State> m_state;
    };
}
