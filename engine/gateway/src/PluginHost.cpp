// SPDX-License-Identifier: GPL-3.0-or-later
// The x64 host plugin loader: load, start, stop, settings updates, and the service registry.

#include "wxl/host/gateway/PluginHost.hpp"

#include "PluginFiles.hpp"
#include "PluginScheduler.hpp"
#include "PluginSlots.hpp"
#include "PluginText.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"

#include <windows.h>

#include <algorithm>
#include <format>

namespace wxl::host::gateway
{
    PluginHost* PluginHost::s_active = nullptr;

    namespace
    {
        std::string CanonicalKey(const std::filesystem::path& p)
        {
            std::error_code ec;
            const auto      norm = std::filesystem::weakly_canonical(p, ec);
            std::string     key  = plugins::PathToUtf8(ec ? p : norm);
            for (char& c : key)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            return key;
        }

        /// The error of a protocol mismatch, or empty when the plugin speaks the version the extension expects.
        std::string ProtocolError(const std::string& name, uint32_t declared, const PluginLoadOptions& options)
        {
            if (!options.expectedProtocol || *options.expectedProtocol == declared) return {};
            return std::format("plugin '{}' speaks protocol {}, the extension expects {}", name, declared, *options.expectedProtocol);
        }
    }

    PluginHost::PluginHost(link::EngineLink& link, PluginHostOptions options)
        : m_link(link), m_options(std::move(options))
    {
        m_extensionsDirUtf8 = plugins::PathToUtf8(m_options.extensionsDir);
        m_gameDirUtf8       = plugins::PathToUtf8(m_options.gameDir);
        m_logPathUtf8       = plugins::PathToUtf8(m_options.logPath);
        BuildHostApiTable();
        CreateServices();
        s_active = this;
    }

    PluginHost::~PluginHost()
    {
        StopAll();
        if (s_active == this) s_active = nullptr;
    }

    bool PluginHost::LoadPlugin(const char* dllPathUtf8, std::string& error, bool* alreadyLoaded, const PluginLoadOptions& options)
    {
        if (alreadyLoaded) *alreadyLoaded = false;
        if (!dllPathUtf8 || !dllPathUtf8[0])
        {
            error = "empty plugin path";
            return false;
        }
        const std::wstring widePath = plugins::Utf8ToWide(dllPathUtf8);
        if (widePath.empty())
        {
            error = "invalid UTF-8 plugin path";
            return false;
        }
        const std::filesystem::path fsPath(widePath);
        const std::string           key = CanonicalKey(fsPath);

        plugins::SettingsMap settings;
        std::string          settingsError;
        if (!plugins::ParseSettings(options.settings, settings, settingsError))
        {
            error = "invalid plugin settings: " + settingsError;
            return false;
        }

        // A missing file is the usual failure (an engine built without the plugin, or not installed with it): say so in
        // words, not as a loader error code.
        std::error_code existsError;
        if (!std::filesystem::exists(fsPath, existsError))
        {
            error = std::format("plugin not found, this engine was built or installed without it: '{}'", dllPathUtf8);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        std::lock_guard<std::mutex> loading(m_loadLock);
        bool                        startNow  = false;
        bool                        found     = false;
        uint32_t                    foundSlot = 0;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_stopped)
            {
                error = "host is stopping";
                return false;
            }
            for (const auto& existing : m_plugins)
            {
                if (existing.canonicalPath != key) continue;
                const std::string mismatch = ProtocolError(existing.name, existing.desc.protocolVersion, options);
                if (!mismatch.empty())
                {
                    error = mismatch;
                    return false;
                }
                found     = true;
                foundSlot = existing.slot;
                break;
            }
            startNow = m_started;
        }
        if (found)
        {
            if (alreadyLoaded) *alreadyLoaded = true;
            if (!options.settings.empty()) ApplySettings(foundSlot, std::move(settings));
            return true;
        }

        const uint32_t slot = m_slots->Acquire(std::make_shared<const plugins::SettingsMap>(std::move(settings)));
        if (slot == plugins::kNoSlot)
        {
            error = std::format("too many plugins loaded (limit {})", plugins::kMaxPlugins);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        HMODULE mod = LoadLibraryExW(fsPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!mod)
        {
            m_slots->Release(slot);
            error = std::format("LoadLibraryExW failed for '{}' (error {})", dllPathUtf8, GetLastError());
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        const auto entry = reinterpret_cast<WXL_HostPluginEntryFn>(GetProcAddress(mod, WXL_HOST_PLUGIN_ENTRY_SYMBOL));
        if (!entry)
        {
            FreeLibrary(mod);
            m_slots->Release(slot);
            error = std::format("plugin '{}' does not export {}", dllPathUtf8, WXL_HOST_PLUGIN_ENTRY_SYMBOL);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        WXL_HostPluginDesc desc{};
        desc.structSize = sizeof(desc);
        desc.order      = 500u;
        if (!entry(m_slots->Table(slot), &desc))
        {
            if (m_scheduler) m_scheduler->StopThreadsOf(mod);
            FreeLibrary(mod);
            m_slots->Release(slot);
            error = std::format("plugin '{}' declined loading in {}", dllPathUtf8, WXL_HOST_PLUGIN_ENTRY_SYMBOL);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        LoadedPlugin plugin{};
        plugin.canonicalPath = key;
        plugin.name          = (desc.name && desc.name[0]) ? desc.name : plugins::PathToUtf8(fsPath.stem());
        plugin.order         = desc.order;
        plugin.slot          = slot;
        plugin.module        = mod;
        plugin.desc          = desc;

        const std::string mismatch = ProtocolError(plugin.name, desc.protocolVersion, options);
        if (!mismatch.empty())
        {
            if (m_scheduler) m_scheduler->StopThreadsOf(mod);
            FreeLibrary(mod);
            m_slots->Release(slot);
            error = mismatch;
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }
        m_slots->SetName(slot, plugin.name);

        if (startNow)
        {
            if (plugin.desc.OnStart && !plugin.desc.OnStart(plugin.desc.user))
            {
                if (m_scheduler) m_scheduler->StopThreadsOf(mod);
                FreeLibrary(mod);
                m_slots->Release(slot);
                error = std::format("plugin '{}' failed in OnStart", plugin.name);
                foundation::Log::Info("host: plugin load error: {}", error);
                return false;
            }
            plugin.started = true;
        }

        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_plugins.push_back(std::move(plugin));
            const auto& added = m_plugins.back();
            foundation::Log::Info("host: plugin '{}' loaded (order {}, protocol {}, started {})", added.name, added.order,
                                  added.desc.protocolVersion, added.started ? "yes" : "pending");
        }
        return true;
    }

    bool PluginHost::UpdateSettings(const char* pluginName, std::string_view settingsBlock, std::string& error)
    {
        if (!pluginName || !pluginName[0])
        {
            error = "empty plugin name";
            return false;
        }
        plugins::SettingsMap settings;
        std::string          settingsError;
        if (!plugins::ParseSettings(settingsBlock, settings, settingsError))
        {
            error = "invalid plugin settings: " + settingsError;
            return false;
        }
        uint32_t slot = plugins::kNoSlot;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            for (const auto& plugin : m_plugins)
                if (plugin.name == pluginName) slot = plugin.slot;
        }
        if (slot == plugins::kNoSlot)
        {
            error = std::format("no plugin named '{}' is loaded", pluginName);
            return false;
        }
        ApplySettings(slot, std::move(settings));
        return true;
    }

    void PluginHost::ApplySettings(uint32_t slot, plugins::SettingsMap&& settings)
    {
        // The serial lock is taken before the lookup: a stop that swapped the plugin out waits for this call to end.
        std::lock_guard<std::mutex> serial(m_settingsCallLock);
        WXL_HostSettingsFn          fn   = nullptr;
        void*                       user = nullptr;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            for (const auto& plugin : m_plugins)
            {
                if (plugin.slot != slot) continue;
                if (plugin.started) fn = plugin.desc.OnSettings;
                user = plugin.desc.user;
            }
        }
        m_slots->SetSettings(slot, std::make_shared<const plugins::SettingsMap>(std::move(settings)));
        if (fn) fn(user);
    }

    void PluginHost::NotifyChainReady()
    {
        if (m_files) m_files->NotifyChainReady();
    }

    void PluginHost::StartAll()
    {
        std::vector<size_t> order;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_started) return;
            std::stable_sort(m_plugins.begin(), m_plugins.end(),
                             [](const LoadedPlugin& a, const LoadedPlugin& b) { return a.order < b.order; });
            order.resize(m_plugins.size());
            for (size_t i = 0; i < m_plugins.size(); ++i) order[i] = i;
            m_started = true;
        }

        for (size_t idx : order)
        {
            WXL_HostPluginDesc desc{};
            std::string        name;
            {
                std::lock_guard<std::mutex> guard(m_lock);
                if (idx >= m_plugins.size() || m_plugins[idx].started) continue;
                desc = m_plugins[idx].desc;
                name = m_plugins[idx].name;
            }
            if (desc.OnStart && !desc.OnStart(desc.user))
            {
                foundation::Log::Info("host: plugin '{}' failed in OnStart", name);
                continue;
            }
            std::lock_guard<std::mutex> guard(m_lock);
            if (idx < m_plugins.size()) m_plugins[idx].started = true;
            foundation::Log::Info("host: plugin '{}' started", name);
        }
    }

    void PluginHost::OnFrameEnd(uint32_t frame)
    {
        std::lock_guard<std::mutex> guard(m_lock);
        for (const auto& p : m_plugins)
            if (p.started && p.desc.OnFrameEnd) p.desc.OnFrameEnd(p.desc.user, frame);
    }

    void PluginHost::LogPeriodic()
    {
        std::vector<PeriodicEntry> copy;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            copy = m_periodics;
        }
        for (const auto& p : copy)
            if (p.fn) p.fn(p.user);
    }

    void PluginHost::StopAll()
    {
        std::lock_guard<std::mutex> loading(m_loadLock);
        std::vector<LoadedPlugin>   plugins;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_stopped) return;
            m_stopped = true;
            m_periodics.clear();
            plugins.swap(m_plugins);
        }
        if (m_files) m_files->Shutdown();

        for (uint16_t op = protocol::plugins::kPluginSlotBase; op <= protocol::plugins::kPluginOpcodeMax; ++op)
        {
            m_link.OnPluginMessage(op, nullptr, nullptr);
            m_link.OnPluginCall(op, nullptr, nullptr);
        }
        {
            std::lock_guard<std::mutex> barrier(m_settingsCallLock);  // an OnSettings in flight ends first
        }

        for (auto it = plugins.rbegin(); it != plugins.rend(); ++it)
        {
            if (m_scheduler) m_scheduler->StopThreadsOf(it->module);
            if (it->started && it->desc.OnStop)
            {
                it->desc.OnStop(it->desc.user);
                foundation::Log::Info("host: plugin '{}' stopped", it->name);
            }
            if (m_scheduler) m_scheduler->StopThreadsOf(it->module);  // a thread OnStop started
            m_slots->Release(it->slot);
        }
        if (m_scheduler)
        {
            std::vector<void*> modules;
            for (const LoadedPlugin& plugin : plugins) modules.push_back(plugin.module);
            m_scheduler->Drain(modules);
        }
        for (auto it = plugins.rbegin(); it != plugins.rend(); ++it)
            if (it->module) FreeLibrary(static_cast<HMODULE>(it->module));
        if (m_scheduler) m_scheduler->Shutdown();
    }

    bool PluginHost::PublishService(const char* name, uint32_t version, const void* api)
    {
        if (!name || !name[0] || !api) return false;
        std::lock_guard<std::mutex> guard(m_lock);
        auto&                       list = m_services[name];
        for (auto& entry : list)
        {
            if (entry.version == version)
            {
                entry.api = api;
                return true;
            }
        }
        list.push_back(ServiceEntry{ version, api });
        return true;
    }

    const void* PluginHost::GetService(const char* name, uint32_t version) const
    {
        if (!name || !name[0]) return nullptr;
        std::lock_guard<std::mutex> guard(m_lock);
        const auto                  it = m_services.find(name);
        if (it == m_services.end()) return nullptr;
        for (const auto& entry : it->second)
            if (entry.version == version) return entry.api;
        return nullptr;
    }

    size_t PluginHost::PluginCount() const
    {
        std::lock_guard<std::mutex> guard(m_lock);
        return m_plugins.size();
    }
}
