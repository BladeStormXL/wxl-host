// SPDX-License-Identifier: GPL-3.0-or-later
// The files service of the plugin host (PluginFiles.hpp): reads, ranges, loose file identity, chain-ready callbacks and
// listings over the client's file chain.

#include "PluginFiles.hpp"

#include "PluginText.hpp"
#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/assets/Path.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace wxl::host::gateway::plugins
{
    namespace
    {
        /// The service behind the C table (one host per process).
        std::atomic<FilesService*> g_active{ nullptr };

        /// Where a file is and what it measures now: a loose file is measured on disk, since a patch folder's index
        /// holds the sizes of its scan; a file inside an archive by its layout.
        struct Located
        {
            bool                  loose     = false;
            std::filesystem::path path;
            uint64_t              size      = 0;
            uint64_t              writeTime = 0;
        };

        bool Locate(assets::ClientFiles& chain, const char* wowPath, Located& out)
        {
            out.path = chain.LoosePath(wowPath);
            if (!out.path.empty())
            {
                WIN32_FILE_ATTRIBUTE_DATA data{};
                if (!GetFileAttributesExW(out.path.c_str(), GetFileExInfoStandard, &data)) return false;
                out.loose     = true;
                out.size      = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                out.writeTime = (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
                return true;
            }
            auto layout = chain.Layout(wowPath);
            if (!layout) return false;
            out.size = layout.value().size;
            return true;
        }

        /// Reads exactly `count` bytes at `offset` (the caller checked the range against the file's size).
        bool ReadAt(assets::ClientFiles& chain, const char* wowPath, const Located& file, uint64_t offset, void* dst, size_t count)
        {
            if (file.loose)
            {
                FILE* handle = nullptr;
                if (_wfopen_s(&handle, file.path.c_str(), L"rb") != 0 || !handle) return false;
                const bool seeked = offset == 0 || _fseeki64(handle, static_cast<__int64>(offset), SEEK_SET) == 0;
                const size_t got  = seeked ? std::fread(dst, 1, count, handle) : 0;
                std::fclose(handle);
                return seeked && got == count;
            }
            const assets::FileRange range{ offset, std::span<std::byte>(static_cast<std::byte*>(dst), count) };
            auto                    read = chain.ReadRanges(wowPath, std::span(&range, 1));
            return read && read.value() == count;
        }
    }

    FilesService::FilesService(std::shared_ptr<std::atomic<assets::ClientFiles*>> files) : m_files(std::move(files))
    {
        m_table.structSize   = sizeof(m_table);
        m_table.apiVersion   = WXL_HOST_FILES_API_VERSION;
        m_table.IsChainReady = &FilesService::IsChainReady;
        m_table.ReadFile     = &FilesService::ReadFile;
        m_table.ReadRange    = &FilesService::ReadRange;
        m_table.GetFileSize  = &FilesService::GetFileSize;
        m_table.GetLoose     = &FilesService::GetLoose;
        m_table.OnChainReady = &FilesService::OnChainReady;
        m_table.List         = &FilesService::List;
        g_active.store(this, std::memory_order_release);
    }

    FilesService::~FilesService()
    {
        FilesService* self = this;
        g_active.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
    }

    assets::ClientFiles* FilesService::Chain() const
    {
        return m_files ? m_files->load(std::memory_order_acquire) : nullptr;
    }

    void FilesService::NotifyChainReady()
    {
        std::vector<ChainCallback> pending;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_ready || m_shutdown) return;
            m_ready = true;
            pending.swap(m_callbacks);
        }
        for (const ChainCallback& callback : pending) callback.fn(callback.user);
    }

    void FilesService::Shutdown()
    {
        std::lock_guard<std::mutex> guard(m_lock);
        m_shutdown = true;
        m_callbacks.clear();
    }

    int __cdecl FilesService::IsChainReady()
    {
        const FilesService* self = g_active.load(std::memory_order_acquire);
        return self && self->Chain() ? 1 : 0;
    }

    int __cdecl FilesService::GetFileSize(const char* wowPath, uint64_t* outBytes)
    {
        const FilesService*  self  = g_active.load(std::memory_order_acquire);
        assets::ClientFiles* chain = self ? self->Chain() : nullptr;
        if (!chain || !wowPath || !wowPath[0]) return 0;
        Located file;
        if (!Locate(*chain, wowPath, file)) return 0;
        if (outBytes) *outBytes = file.size;
        return 1;
    }

    int __cdecl FilesService::ReadFile(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes)
    {
        const FilesService*  self  = g_active.load(std::memory_order_acquire);
        assets::ClientFiles* chain = self ? self->Chain() : nullptr;
        if (!chain || !wowPath || !wowPath[0]) return 0;
        Located file;
        if (!Locate(*chain, wowPath, file)) return 0;
        if (outBytes) *outBytes = static_cast<uint32_t>(std::min<uint64_t>(file.size, UINT32_MAX));
        if (file.size > dstCap) return 0;
        if (file.size == 0) return 1;
        if (!dst) return 0;
        return ReadAt(*chain, wowPath, file, 0, dst, static_cast<size_t>(file.size)) ? 1 : 0;
    }

    int __cdecl FilesService::ReadRange(const char* wowPath, uint64_t offset, void* dst, uint32_t size, uint32_t* outBytes)
    {
        if (outBytes) *outBytes = 0;
        const FilesService*  self  = g_active.load(std::memory_order_acquire);
        assets::ClientFiles* chain = self ? self->Chain() : nullptr;
        if (!chain || !wowPath || !wowPath[0] || (size && !dst)) return 0;
        Located file;
        if (!Locate(*chain, wowPath, file) || offset > file.size) return 0;
        const uint64_t count = std::min<uint64_t>(size, file.size - offset);
        if (count && !ReadAt(*chain, wowPath, file, offset, dst, static_cast<size_t>(count))) return 0;
        if (outBytes) *outBytes = static_cast<uint32_t>(count);
        return 1;
    }

    int __cdecl FilesService::GetLoose(const char* wowPath, char* pathOut, uint32_t pathCap, WXL_HostFileStamp* stampOut)
    {
        const FilesService*  self  = g_active.load(std::memory_order_acquire);
        assets::ClientFiles* chain = self ? self->Chain() : nullptr;
        if (!chain || !wowPath || !wowPath[0]) return 0;
        Located file;
        if (!Locate(*chain, wowPath, file) || !file.loose) return 0;
        if (pathOut)
        {
            const std::string utf8 = PathToUtf8(file.path);
            if (utf8.size() + 1 > pathCap) return 0;
            std::memcpy(pathOut, utf8.c_str(), utf8.size() + 1);
        }
        if (stampOut)
        {
            stampOut->size      = file.size;
            stampOut->writeTime = file.writeTime;
        }
        return 1;
    }

    int __cdecl FilesService::OnChainReady(WXL_HostChainReadyFn fn, void* user)
    {
        FilesService* self = g_active.load(std::memory_order_acquire);
        if (!self || !fn) return 0;
        {
            std::lock_guard<std::mutex> guard(self->m_lock);
            if (self->m_shutdown) return 0;
            if (!self->m_ready)
            {
                self->m_callbacks.push_back(ChainCallback{ fn, user });
                return 1;
            }
        }
        fn(user);
        return 1;
    }

    uint32_t __cdecl FilesService::List(const char* prefix, const char* extension, WXL_HostFileListFn fn, void* user)
    {
        const FilesService*  self  = g_active.load(std::memory_order_acquire);
        assets::ClientFiles* chain = self ? self->Chain() : nullptr;
        if (!chain || !fn) return WXL_HOST_FILES_LIST_FAILED;

        std::string suffix = extension ? assets::NormalizePath(extension) : std::string();
        if (!suffix.empty() && suffix.front() != '.') suffix.insert(suffix.begin(), '.');

        std::vector<std::string> paths = chain->List(prefix ? prefix : "");
        if (!suffix.empty())
            std::erase_if(paths, [&suffix](const std::string& path) { return !path.ends_with(suffix); });
        std::sort(paths.begin(), paths.end());

        uint32_t delivered = 0;
        for (const std::string& path : paths)
        {
            ++delivered;
            if (fn(user, path.c_str()) != 0) break;
        }
        return delivered;
    }
}
