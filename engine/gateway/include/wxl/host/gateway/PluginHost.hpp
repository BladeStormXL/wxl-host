// SPDX-License-Identifier: GPL-3.0-or-later
// Dynamic x64 plugin loader, inter-plugin service registry, and IPC bridge for wxl-host.
//
// The ABI a plugin sees is protocol/include/wxl/HostPluginApi.h (version 2). The host is split by responsibility:
//   PluginHost.cpp        load, start, stop, settings updates, the service registry;
//   PluginHostApi.cpp     the function table and its thunks (messages, calls, leases, log);
//   PluginSettings.cpp    the settings block of a load and the messages that carry settings;
//   PluginSlots.cpp       the per-plugin state: settings, shared channels, the tables bound to each plugin;
//   PluginFiles.cpp       the files service (WXL_HOST_SVC_FILES);
//   PluginScheduler.cpp   the scheduler service (WXL_HOST_SVC_SCHEDULER) and the dedicated threads.

#pragma once

#include "wxl/HostPluginApi.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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

namespace wxl::host::transport
{
    struct SlotRequest;
}

namespace wxl::host::gateway::plugins
{
    class FilesService;
    class PluginSlots;
    class SchedulerService;
    class SettingsStage;
    using SettingsMap = std::unordered_map<std::string, std::string>;
}

namespace wxl::host::gateway
{
    /// Configuration supplied by the host composition root when creating PluginHost.
    struct PluginHostOptions
    {
        std::filesystem::path extensionsDir;
        std::filesystem::path gameDir;
        std::filesystem::path logPath;
        uint32_t              terminalPid = 0;
        /// The engine's scheduler, started. Plugins never see it: they reach its task-set table through the scheduler
        /// service, which adds their dedicated threads. Without it the scheduler service is not published.
        runtime::Scheduler* scheduler = nullptr;
        /// Holds the client's file chain once the files gateway published it. Without it the files service is not
        /// published.
        std::shared_ptr<std::atomic<assets::ClientFiles*>> clientFiles;
    };

    /// What a load carries besides the DLL path.
    struct PluginLoadOptions
    {
        /// The plugin's settings: UTF-8 "key=value" lines (see plugins::ParseSettings). Empty leaves the settings of an
        /// already loaded plugin as they are.
        std::string settings;
        /// The protocol version the x86 extension expects; the load fails when the plugin declares another. Not set for
        /// a load that has no x86 counterpart (the host command line).
        std::optional<uint32_t> expectedProtocol;
    };

    /// Owns loaded x64 host plugins, the inter-plugin service registry, and the kCallPluginLoad IPC endpoint.
    class PluginHost
    {
    public:
        /// External task scheduler threads the host reserves for plugins: the dedicated threads and the other threads
        /// that submit or wait on task sets. The composition root adds it to the scheduler's external thread count.
        static constexpr uint32_t kTaskThreads = 8;

        PluginHost(link::EngineLink& link, PluginHostOptions options);
        ~PluginHost();
        PluginHost(const PluginHost&)            = delete;
        PluginHost& operator=(const PluginHost&) = delete;

        /// Publishes built-in host services and registers the plugin control handlers (kCallPluginLoad and the settings
        /// messages) on the link.
        void Register();

        /// Loads an x64 plugin DLL by UTF-8 path; starts it immediately if StartAll has already run. Fails when the
        /// plugin's protocol version differs from options.expectedProtocol, also for a plugin loaded already. A load of a
        /// plugin loaded already succeeds with *alreadyLoaded set, and replaces its settings when options.settings is set.
        bool LoadPlugin(const char* dllPathUtf8, std::string& error, bool* alreadyLoaded = nullptr, const PluginLoadOptions& options = {});

        /// Replaces the settings of a loaded plugin by its declared name and calls its OnSettings (when it started). False
        /// with the reason when the block is invalid or no such plugin is loaded.
        bool UpdateSettings(const char* pluginName, std::string_view settingsBlock, std::string& error);

        /// Says the client's archive chain is ready: calls the callbacks plugins registered, and runs later ones at once.
        /// Called on the requests thread, after the chain is published in PluginHostOptions::clientFiles.
        void NotifyChainReady();

        /// Starts all pre-loaded plugins in ascending priority order.
        void StartAll();

        /// Invokes OnFrameEnd on plugins that registered a frame-end hook (called on ingest thread).
        void OnFrameEnd(uint32_t frame);

        /// Invokes periodic profiling callbacks registered by plugins.
        void LogPeriodic();

        /// Stops all started plugins in reverse start order and unloads their DLL handles. For each plugin the
        /// dedicated threads are stopped and joined first, then OnStop runs, then its shared channels close.
        void StopAll();

        /// Publishes a named x64 service table for other host plugins to consume.
        bool PublishService(const char* name, uint32_t version, const void* api);

        /// Resolves a named x64 service table by exact name and version.
        const void* GetService(const char* name, uint32_t version) const;

        /// Returns the number of currently loaded plugins.
        size_t PluginCount() const;

    private:
        struct LoadedPlugin
        {
            std::string        canonicalPath;
            std::string        name;
            uint32_t           order  = 500;
            uint32_t           slot   = 0;
            void*              module = nullptr;
            WXL_HostPluginDesc desc{};
            bool               started = false;
        };

        struct ServiceEntry
        {
            uint32_t    version = 0;
            const void* api     = nullptr;
        };

        struct PeriodicEntry
        {
            WXL_HostPeriodicFn fn   = nullptr;
            void*              user = nullptr;
        };

        void BuildHostApiTable();
        void CreateServices();
        void PublishBuiltinServices();

        /// Gives a slot new settings and calls the plugin's OnSettings once it started.
        void ApplySettings(uint32_t slot, plugins::SettingsMap&& settings);

        static void        __cdecl ApiLog(uint32_t level, const char* pluginName, const char* message);
        static void        __cdecl ApiFatal(const char* reason);
        static int         __cdecl ApiRegisterMessage(uint16_t messageId, WXL_HostMessageFn fn, void* user);
        static int         __cdecl ApiRegisterCall(uint16_t callKind, WXL_HostCallFn fn, void* user);
        static int         __cdecl ApiPostToTerminal(uint16_t messageId, const void* payload, uint32_t bytes);
        static void        __cdecl ApiCompleteCall(const WXL_HostCallContext* call, uint32_t status, const void* reply, uint32_t replyBytes);
        static void        __cdecl ApiCompleteCallWithLease(const WXL_HostCallContext* call, uint32_t status, const void* reply,
                                                            uint32_t replyBytes, const WXL_HostLease* lease);
        static int         __cdecl ApiAllocateLease(uint32_t bytes, uint32_t timeoutMs, WXL_HostLease* outLease);
        static int         __cdecl ApiPublishService(const char* name, uint32_t version, const void* api);
        static const void* __cdecl ApiGetService(const char* name, uint32_t version);
        static int         __cdecl ApiRegisterPeriodic(WXL_HostPeriodicFn fn, void* user);
        static const char* __cdecl ApiGetExtensionsDir();
        static const char* __cdecl ApiGetGameDir();
        static const char* __cdecl ApiGetLogPath();
        static uint32_t    __cdecl ApiGetTerminalPid();
        static void*       __cdecl ApiGetTerminalProcess();

        static void __cdecl HandlePluginLoadCall(void* user, const transport::SlotRequest& request);
        static void __cdecl HandleSettingsStage(void* user, uint16_t id, const void* payload, uint32_t bytes);
        static void __cdecl HandleSettingsUpdate(void* user, uint16_t id, const void* payload, uint32_t bytes);

        /// The host the C function table reaches (one host process per game client).
        static PluginHost* s_active;

        link::EngineLink&  m_link;
        PluginHostOptions  m_options;
        std::string        m_extensionsDirUtf8;
        std::string        m_gameDirUtf8;
        std::string        m_logPathUtf8;
        WXL_HostApi        m_api{};

        std::unique_ptr<plugins::PluginSlots>       m_slots;
        std::unique_ptr<plugins::SettingsStage>     m_stage;
        std::unique_ptr<plugins::FilesService>      m_files;
        std::unique_ptr<plugins::SchedulerService>  m_scheduler;

        mutable std::mutex         m_lock;
        std::mutex                 m_loadLock;          ///< one load or stop at a time
        std::mutex                 m_settingsCallLock;  ///< OnSettings never runs twice at once, nor during a stop
        std::vector<LoadedPlugin>  m_plugins;
        std::vector<PeriodicEntry> m_periodics;
        std::unordered_map<std::string, std::vector<ServiceEntry>> m_services;
        bool                       m_started = false;
        bool                       m_stopped = false;
    };
}
