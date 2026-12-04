// SPDX-License-Identifier: GPL-3.0-or-later
// Per-plugin state of the plugin host (PluginSlots.hpp): settings, shared channels, bound function tables.

#include "PluginSlots.hpp"

#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <utility>

namespace wxl::host::gateway::plugins
{
    namespace
    {
        std::atomic<PluginSlots*> g_active{ nullptr };

        std::string_view Trim(std::string_view text)
        {
            constexpr std::string_view kBlank = " \t\r";
            const size_t               first  = text.find_first_not_of(kBlank);
            if (first == std::string_view::npos) return {};
            const size_t last = text.find_last_not_of(kBlank);
            return text.substr(first, last - first + 1);
        }

        /// The functions of one slot's table: the slot index is the template argument, so the plugin that calls is known
        /// without an argument.
        template <uint32_t I>
        struct Bound
        {
            static uint32_t __cdecl GetSetting(const char* key, char* out, uint32_t outCap)
            {
                PluginSlots* slots = PluginSlots::Active();
                return slots ? slots->GetSetting(I, key, out, outCap) : WXL_HOST_SETTING_ABSENT;
            }

            static int __cdecl OpenSharedChannel(const char* channel, uint64_t bytes, WXL_HostSharedChannel* out)
            {
                PluginSlots* slots = PluginSlots::Active();
                return slots ? slots->OpenChannel(I, channel, bytes, out) : 0;
            }

            static void __cdecl CloseSharedChannel(WXL_HostSharedChannel* channel)
            {
                if (PluginSlots* slots = PluginSlots::Active()) slots->CloseChannel(I, channel);
            }
        };

        template <uint32_t I>
        void Bind(WXL_HostApi& api)
        {
            api.GetSetting         = &Bound<I>::GetSetting;
            api.OpenSharedChannel  = &Bound<I>::OpenSharedChannel;
            api.CloseSharedChannel = &Bound<I>::CloseSharedChannel;
        }
    }

    bool ParseSettings(std::string_view block, SettingsMap& out, std::string& error)
    {
        out.clear();
        if (block.size() > protocol::plugins::kMaxPluginSettingsBytes)
        {
            error = std::format("the settings block is larger than {} bytes", protocol::plugins::kMaxPluginSettingsBytes);
            return false;
        }
        if (block.find('\0') != std::string_view::npos)
        {
            error = "the settings block holds a NUL byte";
            return false;
        }
        while (!block.empty())
        {
            const size_t           eol  = block.find('\n');
            const std::string_view line = Trim(block.substr(0, eol));
            block                       = eol == std::string_view::npos ? std::string_view() : block.substr(eol + 1);
            if (line.empty() || line.front() == '#' || line.front() == ';') continue;
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            const std::string_view key = Trim(line.substr(0, eq));
            if (key.empty()) continue;
            out[std::string(key)] = std::string(Trim(line.substr(eq + 1)));
        }
        return true;
    }

    void SettingsStage::Put(uint64_t token, std::string block)
    {
        {
            std::lock_guard<std::mutex> guard(m_lock);
            std::erase_if(m_blocks, [token](const auto& entry) { return entry.first == token; });
            m_blocks.emplace_back(token, std::move(block));
            while (m_blocks.size() > kKeep) m_blocks.erase(m_blocks.begin());
        }
        m_arrived.notify_all();
    }

    bool SettingsStage::Take(uint64_t token, uint32_t timeoutMs, std::string& block)
    {
        std::unique_lock<std::mutex> guard(m_lock);
        const auto                   find = [&] {
            return std::find_if(m_blocks.begin(), m_blocks.end(), [token](const auto& entry) { return entry.first == token; });
        };
        if (!m_arrived.wait_for(guard, std::chrono::milliseconds(timeoutMs), [&] { return find() != m_blocks.end(); })) return false;
        const auto it = find();
        block         = std::move(it->second);
        m_blocks.erase(it);
        return true;
    }

    PluginSlots::PluginSlots(uint32_t terminalPid, const WXL_HostApi& base) : m_terminalPid(terminalPid)
    {
        [this, &base]<uint32_t... I>(std::integer_sequence<uint32_t, I...>) {
            ((m_slots[I].api = base, Bind<I>(m_slots[I].api)), ...);
        }(std::make_integer_sequence<uint32_t, kMaxPlugins>{});
        g_active.store(this, std::memory_order_release);
    }

    PluginSlots::~PluginSlots()
    {
        PluginSlots* self = this;
        g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
    }

    PluginSlots* PluginSlots::Active()
    {
        return g_active.load(std::memory_order_acquire);
    }

    uint32_t PluginSlots::Acquire(std::shared_ptr<const SettingsMap> settings)
    {
        std::lock_guard<std::mutex> guard(m_lock);
        for (uint32_t i = 0; i < kMaxPlugins; ++i)
        {
            Slot& slot = m_slots[i];
            if (slot.used) continue;
            slot.used     = true;
            slot.name.clear();
            slot.settings = settings ? std::move(settings) : std::make_shared<const SettingsMap>();
            return i;
        }
        return kNoSlot;
    }

    void PluginSlots::Release(uint32_t slotIndex)
    {
        if (slotIndex >= kMaxPlugins) return;
        std::vector<std::unique_ptr<transport::SharedChannel>> closing;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            Slot& slot = m_slots[slotIndex];
            closing.swap(slot.channels);
            slot.used = false;
            slot.name.clear();
            slot.settings.reset();
        }
    }

    void PluginSlots::SetName(uint32_t slotIndex, const std::string& name)
    {
        if (slotIndex >= kMaxPlugins) return;
        std::lock_guard<std::mutex> guard(m_lock);
        m_slots[slotIndex].name = name;
    }

    void PluginSlots::SetSettings(uint32_t slotIndex, std::shared_ptr<const SettingsMap> settings)
    {
        if (slotIndex >= kMaxPlugins) return;
        std::lock_guard<std::mutex> guard(m_lock);
        if (m_slots[slotIndex].used) m_slots[slotIndex].settings = std::move(settings);
    }

    const WXL_HostApi* PluginSlots::Table(uint32_t slotIndex) const
    {
        return slotIndex < kMaxPlugins ? &m_slots[slotIndex].api : nullptr;
    }

    uint32_t PluginSlots::GetSetting(uint32_t slotIndex, const char* key, char* out, uint32_t outCap)
    {
        if (slotIndex >= kMaxPlugins || !key) return WXL_HOST_SETTING_ABSENT;
        std::shared_ptr<const SettingsMap> settings;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (!m_slots[slotIndex].used) return WXL_HOST_SETTING_ABSENT;
            settings = m_slots[slotIndex].settings;
        }
        if (!settings) return WXL_HOST_SETTING_ABSENT;
        const auto it = settings->find(key);
        if (it == settings->end()) return WXL_HOST_SETTING_ABSENT;
        const std::string& value = it->second;
        if (out && outCap)
        {
            const size_t count = std::min<size_t>(value.size(), outCap - 1u);
            std::memcpy(out, value.data(), count);
            out[count] = '\0';
        }
        return static_cast<uint32_t>(value.size());
    }

    int PluginSlots::OpenChannel(uint32_t slotIndex, const char* channel, uint64_t bytes, WXL_HostSharedChannel* out)
    {
        if (slotIndex >= kMaxPlugins || !channel || !out || out->structSize < sizeof(WXL_HostSharedChannel)) return 0;
        std::string name;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (!m_slots[slotIndex].used) return 0;
            name = m_slots[slotIndex].name;
        }
        if (name.empty())
        {
            foundation::Log::Info("host: shared channel '{}' refused: the plugin has no name yet (open channels from OnStart)", channel);
            return 0;
        }
        auto        shared = std::make_unique<transport::SharedChannel>();
        std::string error;
        if (!shared->Open(m_terminalPid, name, channel, bytes, error))
        {
            foundation::Log::Info("host: plugin '{}': shared channel '{}' failed: {}", name, channel, error);
            return 0;
        }
        out->created     = shared->Created() ? 1u : 0u;
        out->base        = shared->Base();
        out->bytes       = shared->Bytes();
        out->eventForX64 = shared->EventForX64();
        out->eventForX86 = shared->EventForX86();
        out->internal    = shared.get();
        std::lock_guard<std::mutex> guard(m_lock);
        if (!m_slots[slotIndex].used) return 0;
        m_slots[slotIndex].channels.push_back(std::move(shared));
        return 1;
    }

    void PluginSlots::CloseChannel(uint32_t slotIndex, WXL_HostSharedChannel* channel)
    {
        if (slotIndex >= kMaxPlugins || !channel) return;
        std::unique_ptr<transport::SharedChannel> closing;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            auto& list = m_slots[slotIndex].channels;
            const auto it = std::find_if(list.begin(), list.end(), [channel](const auto& held) { return held.get() == channel->internal; });
            if (it != list.end())
            {
                closing = std::move(*it);
                list.erase(it);
            }
        }
        std::memset(channel, 0, sizeof(*channel));
        channel->structSize = sizeof(WXL_HostSharedChannel);
    }
}
