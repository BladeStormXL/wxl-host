// SPDX-License-Identifier: GPL-3.0-or-later
// The terminal's end of the link (TerminalLink.hpp), its plugin requests: the handlers of the plugins' messages, a
// plugin's load with its settings (inline or staged ahead through the ring) and a plugin's settings update.

#include "wxl/host/terminal/TerminalLink.hpp"
#include "TerminalLinkInternal.hpp"

#include <atomic>
#include <cstring>

namespace wxl::host::terminal
{
    using namespace wxl::host::transport;
    using namespace detail;

    namespace
    {
        /// Names a settings block sent ahead of its load call: this process and a counter, so two loads never collide.
        uint64_t NextStageToken()
        {
            static std::atomic<uint32_t> counter{ 0 };
            return (static_cast<uint64_t>(GetCurrentProcessId()) << 32) | (counter.fetch_add(1, std::memory_order_relaxed) + 1u);
        }
    }

    bool TerminalLink::OnPluginMessage(uint16_t id, PluginMessageFn fn, void* user)
    {
        if (id < protocol::plugins::kPluginSlotBase || id > protocol::plugins::kPluginOpcodeMax) return false;
        const uint32_t idx = static_cast<uint32_t>(id - protocol::plugins::kPluginSlotBase);
        AcquireSRWLockExclusive(&m_pluginRegLock);
        m_pluginHandlers[idx].fn.store(nullptr, std::memory_order_release);
        m_pluginHandlers[idx].user = user;
        m_pluginHandlers[idx].fn.store(fn, std::memory_order_release);
        ReleaseSRWLockExclusive(&m_pluginRegLock);
        return true;
    }

    bool TerminalLink::LoadPlugin(const char* dllPathUtf8, std::string_view settings, uint32_t expectedProtocol, std::string& error,
                                  uint32_t timeoutMs)
    {
        if (!dllPathUtf8 || !dllPathUtf8[0])
        {
            error = "plugin path is empty";
            return false;
        }
        const size_t len = std::strlen(dllPathUtf8);
        if (len >= protocol::plugins::kMaxPluginPathBytes)
        {
            error = "plugin path exceeds maximum length";
            return false;
        }
        if (settings.size() > protocol::plugins::kMaxPluginSettingsBytes)
        {
            error = Format("plugin settings exceed %u bytes", protocol::plugins::kMaxPluginSettingsBytes);
            return false;
        }
        protocol::plugins::PluginLoadRequest req{};
        req.structSize      = sizeof(req);
        req.protocolVersion = expectedProtocol;
        req.settingsBytes   = static_cast<uint32_t>(settings.size());
        std::memcpy(req.pathUtf8, dllPathUtf8, len + 1);

        // A block that does not fit the slot goes ahead through the ring (the terminal cannot lease arena pages: the
        // engine allocates them); the call names it by its token.
        const bool staged = settings.size() > protocol::plugins::kMaxInlineSettingsBytes;
        if (staged)
        {
            req.flags |= protocol::plugins::kLoadSettingsStaged;
            req.stageToken = NextStageToken();
            const protocol::plugins::PluginSettingsStage head{ sizeof(protocol::plugins::PluginSettingsStage), req.settingsBytes,
                                                              req.stageToken };
            std::vector<uint8_t> message(sizeof(head) + settings.size());
            std::memcpy(message.data(), &head, sizeof(head));
            std::memcpy(message.data() + sizeof(head), settings.data(), settings.size());
            if (!Post(protocol::plugins::kMessagePluginSettingsStage, message.data(), static_cast<uint32_t>(message.size())))
            {
                error = "the plugin settings block could not be posted";
                return false;
            }
        }
        std::vector<uint8_t> request(sizeof(req) + (staged ? 0 : settings.size()));
        std::memcpy(request.data(), &req, sizeof(req));
        if (!staged && !settings.empty()) std::memcpy(request.data() + sizeof(req), settings.data(), settings.size());

        protocol::plugins::PluginLoadReply reply{};
        uint32_t                           replyBytes = 0;
        const CallStatus                   call       = CallCopy(protocol::plugins::kCallPluginLoad, request.data(),
                                                                 static_cast<uint32_t>(request.size()), &reply, sizeof(reply), &replyBytes,
                                                                 nullptr, 0, nullptr, timeoutMs);
        if (call != CallStatus::Ok)
        {
            error = Format("plugin load IPC failed (status %u)", static_cast<unsigned>(call));
            return false;
        }
        if (replyBytes < sizeof(reply) || reply.status != 0)
        {
            const std::string msg = Narrow(reply.message, sizeof(reply.message));
            error                 = msg.empty() ? Format("host refused plugin (status %u)", reply.status) : msg;
            return false;
        }
        error.clear();
        return true;
    }

    bool TerminalLink::UpdatePluginSettings(std::string_view pluginName, std::string_view settings, std::string& error)
    {
        if (pluginName.empty() || pluginName.size() > protocol::plugins::kMaxPluginNameBytes)
        {
            error = "plugin name is empty or too long";
            return false;
        }
        if (settings.size() > protocol::plugins::kMaxPluginSettingsBytes)
        {
            error = Format("plugin settings exceed %u bytes", protocol::plugins::kMaxPluginSettingsBytes);
            return false;
        }
        const protocol::plugins::PluginSettingsUpdate head{ sizeof(protocol::plugins::PluginSettingsUpdate),
                                                            static_cast<uint32_t>(pluginName.size()),
                                                            static_cast<uint32_t>(settings.size()), 0u };
        std::vector<uint8_t> message(sizeof(head) + pluginName.size() + settings.size());
        std::memcpy(message.data(), &head, sizeof(head));
        std::memcpy(message.data() + sizeof(head), pluginName.data(), pluginName.size());
        if (!settings.empty()) std::memcpy(message.data() + sizeof(head) + pluginName.size(), settings.data(), settings.size());
        if (!Post(protocol::plugins::kMessagePluginSettings, message.data(), static_cast<uint32_t>(message.size())))
        {
            error = "the plugin settings update could not be posted";
            return false;
        }
        error.clear();
        return true;
    }
}
