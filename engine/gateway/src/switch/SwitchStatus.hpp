// What the switch's gateway tells the terminal about a session: GxSwitchStatus (protocol message 31), and how a session
// that cannot open, or must stop, says why (the engine's own reason reaches the game; the terminal keeps it
// over the "stopped" that follows, SwitchDisplay.cpp).
//
// States of GxSwitchStatus (protocol/schema/protocol.lua, message 31): 1 running, 2 refused or failed, 3 stopped.
// The text that follows the state is cut at kMaxTextBytes, as RenderGpuReply's.
//
// Log lines (Logs\wxl-host.log), written by Fail:
//   host: gx switch: refused (<why>)                         the session could not open (section, events, Vulkan)
//   host: gx switch: Resize(<w>x<h>) failed (<why>)
//   host: gx switch: BeginFrame failed (<why>)
//   host: gx switch: EndFrame failed (<why>)
//   host: gx switch: the stream stops: a chunk could not be read (frame <n>: <why>)

#pragma once

#include "wxl/host/link/EngineLink.hpp"

#include <cstdint>
#include <cstring>
#include <string_view>

namespace wxl::host::gateway::sw
{
    /// The `state` of GxSwitchStatus.
    enum class SwitchState : uint32_t
    {
        running = 1,  ///< started, or resized
        failed  = 2,  ///< refused at the start, or failed during the session: the text says why
        stopped = 3,  ///< the session ended (after a failure, or on GxSwitchStop)
    };

    /// The most text a reply carries after its fixed part.
    inline constexpr uint32_t kMaxTextBytes = 4000;

    /// Posts @p fixed (a protocol message with a `textBytes` field, sent as Message::kId) followed by @p text, cut at
    /// kMaxTextBytes; `fixed.textBytes` is set here.
    template <class Message>
    void PostWithText(link::EngineLink& link, Message fixed, std::string_view text)
    {
        const uint32_t bytes = static_cast<uint32_t>(text.size() < kMaxTextBytes ? text.size() : kMaxTextBytes);
        fixed.textBytes      = bytes;
        link.Out().PostWith(static_cast<uint16_t>(Message::kId), static_cast<uint32_t>(sizeof fixed) + bytes, [&](uint8_t* at) {
            std::memcpy(at, &fixed, sizeof fixed);
            if (bytes) std::memcpy(at + sizeof fixed, text.data(), bytes);
        });
    }

    /// The session's answers to the terminal.
    class SwitchStatus
    {
    public:
        explicit SwitchStatus(link::EngineLink& link) : m_link(link) {}

        /// Sends GxSwitchStatus with @p state and @p text.
        void Post(SwitchState state, std::string_view text);

        void Running(std::string_view text) { Post(SwitchState::running, text); }
        void Stopped(std::string_view text) { Post(SwitchState::stopped, text); }

        /// A refusal or a failure: writes "host: gx switch: <what> (<why>)" and sends state 2 with @p why.
        void Fail(std::string_view what, std::string_view why);

    private:
        link::EngineLink& m_link;
    };
}
