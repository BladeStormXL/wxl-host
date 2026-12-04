// SPDX-License-Identifier: GPL-3.0-or-later
// Per-plugin state of the plugin host: the settings a plugin reads, the shared channels it opened, and the table of
// host functions it receives. The functions that need to know which plugin calls (GetSetting, the channel functions)
// cannot take that from their arguments, so each plugin gets a table of its own whose entries are bound to its slot.

#pragma once

#include "wxl/HostPluginApi.h"
#include "wxl/host/transport/PluginShare.hpp"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wxl::host::gateway::plugins
{
    /// Plugins that can be loaded at once in one host process (one bound table each).
    inline constexpr uint32_t kMaxPlugins = 32;

    /// Value of PluginSlots::Acquire when every slot is in use.
    inline constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

    /// The settings of one plugin: key to UTF-8 value.
    using SettingsMap = std::unordered_map<std::string, std::string>;

    /// Parses a settings block: UTF-8 lines "key=value" separated by LF or CRLF. The key and the value are trimmed
    /// of spaces and tabs; empty lines, lines starting with '#' or ';', and lines without '=' or with an empty key
    /// are skipped; a repeated key keeps its last value. False with the reason when the block is larger than
    /// protocol::plugins::kMaxPluginSettingsBytes or holds a NUL byte.
    bool ParseSettings(std::string_view block, SettingsMap& out, std::string& error);

    /// Blocks received by message ahead of the load call that uses them (a block too large for the call's payload).
    class SettingsStage
    {
    public:
        /// Keeps a block under its token; an older block is dropped when more than kKeep are waiting.
        void Put(uint64_t token, std::string block);

        /// Takes the block of a token, waiting up to timeoutMs for its message. False on timeout.
        bool Take(uint64_t token, uint32_t timeoutMs, std::string& block);

    private:
        static constexpr size_t kKeep = 8;

        std::mutex                                       m_lock;
        std::condition_variable                          m_arrived;
        std::vector<std::pair<uint64_t, std::string>>    m_blocks;
    };

    /// The slots of the loaded plugins, and the function tables bound to them.
    class PluginSlots
    {
    public:
        /// terminalPid names the shared channels. base is the table copied into every slot before binding.
        PluginSlots(uint32_t terminalPid, const WXL_HostApi& base);
        ~PluginSlots();
        PluginSlots(const PluginSlots&)            = delete;
        PluginSlots& operator=(const PluginSlots&) = delete;

        /// Takes a free slot holding `settings`; kNoSlot when all are in use.
        uint32_t Acquire(std::shared_ptr<const SettingsMap> settings);

        /// Frees a slot: closes its channels and drops its name and settings.
        void Release(uint32_t slot);

        /// Sets the name the plugin declared; the shared channels are named after it.
        void SetName(uint32_t slot, const std::string& name);

        /// Replaces the settings of a slot.
        void SetSettings(uint32_t slot, std::shared_ptr<const SettingsMap> settings);

        /// The function table bound to a slot, handed to the plugin's entry point.
        const WXL_HostApi* Table(uint32_t slot) const;

        /// WXL_HostApi::GetSetting for a slot.
        uint32_t GetSetting(uint32_t slot, const char* key, char* out, uint32_t outCap);

        /// WXL_HostApi::OpenSharedChannel for a slot.
        int OpenChannel(uint32_t slot, const char* channel, uint64_t bytes, WXL_HostSharedChannel* out);

        /// WXL_HostApi::CloseSharedChannel for a slot.
        void CloseChannel(uint32_t slot, WXL_HostSharedChannel* channel);

        /// The table the host functions reach, set while a PluginHost lives (one host per process).
        static PluginSlots* Active();

    private:
        struct Slot
        {
            bool                                                     used = false;
            std::string                                              name;
            std::shared_ptr<const SettingsMap>                       settings;
            std::vector<std::unique_ptr<transport::SharedChannel>>   channels;
            WXL_HostApi                                              api{};
        };

        uint32_t                      m_terminalPid;
        mutable std::mutex            m_lock;
        std::array<Slot, kMaxPlugins> m_slots;
    };
}
