// SPDX-License-Identifier: GPL-3.0-or-later
// The files service of the plugin host (WXL_HOST_SVC_FILES, version 2): the client's file chain for x64 plugins, over
// the chain the files gateway publishes once the client's archives are open.

#pragma once

#include "wxl/HostPluginApi.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace wxl::host::assets
{
    class ClientFiles;
}

namespace wxl::host::gateway::plugins
{
    class FilesService
    {
    public:
        /// `files` holds the chain once the files gateway published it (null until then).
        explicit FilesService(std::shared_ptr<std::atomic<assets::ClientFiles*>> files);
        ~FilesService();
        FilesService(const FilesService&)            = delete;
        FilesService& operator=(const FilesService&) = delete;

        /// The table published under WXL_HOST_SVC_FILES.
        const WXL_HostFilesApi* Table() const { return &m_table; }

        /// Calls the callbacks registered by plugins, once, and makes later registrations run at once. Called on the
        /// requests thread when the files gateway says the chain is ready.
        void NotifyChainReady();

        /// Drops the callbacks not called yet and refuses new ones.
        void Shutdown();

    private:
        struct ChainCallback
        {
            WXL_HostChainReadyFn fn   = nullptr;
            void*                user = nullptr;
        };

        static int __cdecl      IsChainReady();
        static int __cdecl      ReadFile(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes);
        static int __cdecl      ReadRange(const char* wowPath, uint64_t offset, void* dst, uint32_t size, uint32_t* outBytes);
        static int __cdecl      GetFileSize(const char* wowPath, uint64_t* outBytes);
        static int __cdecl      GetLoose(const char* wowPath, char* pathOut, uint32_t pathCap, WXL_HostFileStamp* stampOut);
        static int __cdecl      OnChainReady(WXL_HostChainReadyFn fn, void* user);
        static uint32_t __cdecl List(const char* prefix, const char* extension, WXL_HostFileListFn fn, void* user);

        assets::ClientFiles* Chain() const;

        std::shared_ptr<std::atomic<assets::ClientFiles*>> m_files;
        WXL_HostFilesApi                                   m_table{};
        std::mutex                                         m_lock;
        std::vector<ChainCallback>                         m_callbacks;
        bool                                               m_ready    = false;
        bool                                               m_shutdown = false;
    };
}
