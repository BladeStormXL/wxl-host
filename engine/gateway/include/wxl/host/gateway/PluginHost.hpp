// SPDX-License-Identifier: GPL-3.0-or-later
// Dynamic x64 plugin loader, inter-plugin service registry, and IPC bridge for wxl-host.

#pragma once

#include "wxl/HostPluginApi.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace enki
{
    class TaskScheduler;
}

namespace wxl::host::assets
{
    class ClientFiles;
}

namespace wxl::host::link
{
    class EngineLink;
}

namespace wxl::host::transport
{
    struct SlotRequest;
}

namespace wxl::host::gateway
{
    /// Configuration supplied by the host composition root when creating PluginHost.
    struct PluginHostOptions
    {
        std::filesystem::path                            extensionsDir;
        std::filesystem::path                            gameDir;
        std::filesystem::path                            logPath;
        uint32_t                                         terminalPid = 0;
        std::unordered_map<std::string, std::string>     commandArgs;
        enki::TaskScheduler*                             taskScheduler = nullptr;
        std::shared_ptr<std::atomic<assets::ClientFiles*>> clientFiles;
    };

    /// Owns loaded x64 host plugins, the inter-plugin service registry, and the kCallPluginLoad IPC endpoint.
    class PluginHost
    {
    public:
        PluginHost(link::EngineLink& link, PluginHostOptions options);
        ~PluginHost();
        PluginHost(const PluginHost&)            = delete;
        PluginHost& operator=(const PluginHost&) = delete;

        /// Publishes built-in host services and registers the kCallPluginLoad synchronous IPC handler.
        void Register();

        /// Loads an x64 plugin DLL by UTF-8 path; starts it immediately if StartAll has already run.
        bool LoadPlugin(const char* dllPathUtf8, std::string& error, bool* alreadyLoaded = nullptr);

        /// Starts all pre-loaded plugins in ascending priority order.
        void StartAll();

        /// Invokes OnFrameEnd on plugins that registered a frame-end hook (called on ingest thread).
        void OnFrameEnd(uint32_t frame);

        /// Invokes periodic profiling callbacks registered by plugins.
        void LogPeriodic();

        /// Stops all started plugins in reverse start order and unloads their DLL handles.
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
            uint32_t           order   = 500;
            void*              module  = nullptr;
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
        void PublishBuiltinServices();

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
        static const char* __cdecl ApiGetCommandArg(const char* flagName);

        static int __cdecl FilesIsChainReady();
        static int __cdecl FilesReadFile(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes);
        static int __cdecl FilesGetFileSize(const char* wowPath, uint64_t* outBytes);

        static void __cdecl HandlePluginLoadCall(void* user, const transport::SlotRequest& request);

        link::EngineLink&               m_link;
        PluginHostOptions               m_options;
        std::string                     m_extensionsDirUtf8;
        std::string                     m_gameDirUtf8;
        std::string                     m_logPathUtf8;
        WXL_HostApi                     m_api{};
        WXL_HostFilesApi                m_filesApi{};

        mutable std::mutex              m_lock;
        std::vector<LoadedPlugin>       m_plugins;
        std::vector<PeriodicEntry>      m_periodics;
        std::unordered_map<std::string, std::vector<ServiceEntry>> m_services;
        bool                            m_started = false;
        bool                            m_stopped = false;
    };
}
