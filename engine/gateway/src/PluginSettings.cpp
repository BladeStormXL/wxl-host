// SPDX-License-Identifier: GPL-3.0-or-later
// The settings a plugin gets from its x86 extension: the block of a load request (inline or staged through a ring
// message) and the message that replaces the settings later.

#include "wxl/host/gateway/PluginHost.hpp"

#include "PluginSlots.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"

#include <cstdio>
#include <cstring>
#include <format>

namespace wxl::host::gateway
{
    namespace
    {
        /// How long a load waits for its staged settings block, which was posted before the call.
        constexpr uint32_t kStageWaitMs = 5000;
    }

    void PluginHost::Register()
    {
        PublishBuiltinServices();
        m_link.OnPluginCall(protocol::plugins::kCallPluginLoad, &PluginHost::HandlePluginLoadCall, this);
        m_link.OnPluginMessage(protocol::plugins::kMessagePluginSettingsStage, &PluginHost::HandleSettingsStage, this);
        m_link.OnPluginMessage(protocol::plugins::kMessagePluginSettings, &PluginHost::HandleSettingsUpdate, this);
    }

    void __cdecl PluginHost::HandlePluginLoadCall(void* user, const transport::SlotRequest& request)
    {
        auto*                              self = static_cast<PluginHost*>(user);
        protocol::plugins::PluginLoadReply reply{};
        reply.structSize = sizeof(reply);

        const auto refuse = [&](const std::string& text) {
            reply.status = 1u;
            std::snprintf(reply.message, sizeof(reply.message), "%s", text.c_str());
            self->m_link.CompleteWith(request, reply);
        };

        if (request.size < sizeof(protocol::plugins::PluginLoadRequest))
        {
            refuse(std::format("malformed PluginLoadRequest ({} bytes)", request.size));
            return;
        }

        protocol::plugins::PluginLoadRequest req{};
        std::memcpy(&req, request.payload, sizeof(req));
        req.pathUtf8[sizeof(req.pathUtf8) - 1] = '\0';

        PluginLoadOptions options;
        options.expectedProtocol = req.protocolVersion;
        if (req.settingsBytes > protocol::plugins::kMaxPluginSettingsBytes)
        {
            refuse(std::format("the settings block exceeds {} bytes", protocol::plugins::kMaxPluginSettingsBytes));
            return;
        }
        if (req.flags & protocol::plugins::kLoadSettingsStaged)
        {
            std::string block;
            if (!self->m_stage->Take(req.stageToken, kStageWaitMs, block) || block.size() != req.settingsBytes)
            {
                refuse("the staged settings block did not arrive");
                return;
            }
            options.settings = std::move(block);
        }
        else
        {
            if (req.settingsBytes > request.size - sizeof(req))
            {
                refuse(std::format("malformed PluginLoadRequest: {} settings bytes in a {} byte payload", req.settingsBytes, request.size));
                return;
            }
            options.settings.assign(reinterpret_cast<const char*>(request.payload) + sizeof(req), req.settingsBytes);
        }

        std::string error;
        bool        already = false;
        if (self->LoadPlugin(req.pathUtf8, error, &already, options))
        {
            reply.status        = 0u;
            reply.alreadyLoaded = already ? 1u : 0u;
        }
        else
        {
            reply.status = 2u;
            std::snprintf(reply.message, sizeof(reply.message), "%s", error.c_str());
        }
        self->m_link.CompleteWith(request, reply);
    }

    void __cdecl PluginHost::HandleSettingsStage(void* user, uint16_t, const void* payload, uint32_t bytes)
    {
        auto*                                  self = static_cast<PluginHost*>(user);
        protocol::plugins::PluginSettingsStage head{};
        if (!payload || bytes < sizeof(head)) return;
        std::memcpy(&head, payload, sizeof(head));
        if (head.settingsBytes > protocol::plugins::kMaxPluginSettingsBytes || head.settingsBytes > bytes - sizeof(head)) return;
        self->m_stage->Put(head.token, std::string(static_cast<const char*>(payload) + sizeof(head), head.settingsBytes));
    }

    void __cdecl PluginHost::HandleSettingsUpdate(void* user, uint16_t, const void* payload, uint32_t bytes)
    {
        auto*                                   self = static_cast<PluginHost*>(user);
        protocol::plugins::PluginSettingsUpdate head{};
        if (!payload || bytes < sizeof(head)) return;
        std::memcpy(&head, payload, sizeof(head));
        const uint64_t body = static_cast<uint64_t>(head.nameBytes) + head.settingsBytes;
        if (head.nameBytes == 0 || head.nameBytes > protocol::plugins::kMaxPluginNameBytes || body > bytes - sizeof(head)) return;
        const char*       text = static_cast<const char*>(payload) + sizeof(head);
        const std::string name(text, head.nameBytes);
        std::string       error;
        if (!self->UpdateSettings(name.c_str(), std::string_view(text + head.nameBytes, head.settingsBytes), error))
            foundation::Log::Info("host: plugin settings update refused: {}", error);
    }
}
