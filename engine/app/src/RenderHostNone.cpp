// The engine's Vulkan side in a build without Vulkan (RenderHost.hpp): none of it exists. The terminal's one question
// about it, which GPU renders (RenderGpuQuery), is answered "none" with the reason, so that a terminal that selected
// Vulkan stops the game with that reason instead of waiting for a reply.

#include "RenderHost.hpp"

#include "CommandLine.hpp"

#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/Protocol.gen.hpp"

#include <cstdio>
#include <cstring>
#include <string_view>

namespace wxl::host::app
{
    namespace
    {
        constexpr std::string_view kReason = "this engine was built without Vulkan (WXL_HOST_VULKAN=OFF)";
    }

    struct RenderHost::State
    {
        link::EngineLink& engine;
    };

    int BuildShaders(int, wchar_t**)
    {
        std::printf("build-shaders: %.*s\n", static_cast<int>(kReason.size()), kReason.data());
        return 1;
    }

    bool RenderHost::Selected(int, wchar_t**) { return false; }

    uint32_t RenderHost::ExternalThreads(int, wchar_t**) { return 0; }

    RenderHost::RenderHost(link::EngineLink& link, runtime::Scheduler&, int argc, wchar_t** argv, uint32_t)
        : m_state(std::make_unique<State>(State{ link }))
    {
        if (cmdline::Flag(argc, argv, L"--render-vulkan"))
            foundation::Log::Info("host: render: the terminal selected Vulkan (--render-vulkan), but {}", kReason);
    }

    RenderHost::~RenderHost() = default;

    void RenderHost::OnChainReady(assets::ClientFiles&) {}

    void RenderHost::Register(const std::shared_ptr<std::atomic<assets::ClientFiles*>>&)
    {
        link::EngineLink& engine = m_state->engine;
        engine.OnMessage(protocol::MessageId::RenderGpuQuery, [&engine](const transport::RecordView&) {
            protocol::RenderGpuReply reply{};
            reply.textBytes = static_cast<uint32_t>(kReason.size());
            const uint32_t bytes = static_cast<uint32_t>(sizeof reply + kReason.size());
            engine.Out().PostWith(static_cast<uint16_t>(protocol::RenderGpuReply::kId), bytes, [&reply](uint8_t* at) {
                std::memcpy(at, &reply, sizeof reply);
                std::memcpy(at + sizeof reply, kReason.data(), kReason.size());
            });
            foundation::Log::Info("host: gx switch: RenderGpuReply floorMet=0 ({})", kReason);
        });
    }

    void RenderHost::StartProbe() {}

    void RenderHost::LogPeriodic() {}

    void RenderHost::JoinProbe() {}

    void RenderHost::Stop() {}
}
