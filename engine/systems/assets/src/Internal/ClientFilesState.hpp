// The state of ClientFiles (ClientFiles.hpp), shared by the files that make the service:
// - ClientFiles.cpp: the service, its start and its open files (open, read, touch, close);
// - ClientFilesChain.cpp: the archive chain the client asks for (open, view, close, the merged index, the archives
//   opened ahead of the requests);
// - ClientFilesLookup.cpp: the client's lookup of a name (System_SFile2::FindFile 0x00424780, OldFindFile 0x00421CC0);
// - ClientFilesDiagnosis.cpp: what a name the client did not find is (the journal of missing names).

#pragma once

#include "Internal/DiskHash.hpp"
#include "Internal/DiskReads.hpp"
#include "Internal/FileIndex.hpp"
#include "Internal/Limits.hpp"
#include "Internal/LooseFolder.hpp"
#include "Internal/MpqArchive.hpp"
#include "wxl/host/assets/ClientFiles.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::internal::client {

    /// An archive or a folder named like one, opened once and shared by the chain entries and the open
    /// files that use it.
    struct Source {
        std::wstring disk;                     ///< where it is
        std::unique_ptr<MpqArchive> ownArchive;
        const MpqArchive* archive = nullptr;   ///< ownArchive, or the parent's for a view
        std::shared_ptr<Source> parent;        ///< a view keeps its archive alive
        std::string prefix;                    ///< a view of an archive: "alternate\"
        std::unique_ptr<LooseFolder> folder;
        ArchiveListing listing;                ///< the named files of an archive (or of a view)
        bool prefetched = false;

        [[nodiscard]] bool IsFolder() const noexcept {
            return folder != nullptr;
        }

        [[nodiscard]] uint32_t FileCount() const noexcept {
            return folder ? static_cast<uint32_t>(folder->Files().size()) : static_cast<uint32_t>(listing.entries.size());
        }

        [[nodiscard]] std::string ArchiveName(std::string_view path) const {
            std::string name;
            name.reserve(prefix.size() + path.size());
            name.append(prefix).append(path);
            return name;
        }
    };

    struct ChainEntry {
        std::string requested;
        int32_t priority = 0;
        uint64_t sequence = 0;
        std::shared_ptr<Source> source;
        bool open = false;
    };

    struct OpenFile {
        std::shared_ptr<DiskHandle> handle; ///< a loose file of a patch folder, with keepHandles
        std::shared_ptr<Source> source; ///< null for a disk file
        std::string name;               ///< the name inside the source (prefix included) or of the loose file
        const LooseFolder::File* loose = nullptr;
        std::wstring disk;              ///< a disk file
        uint64_t size = 0;
        FileOrigin origin = FileOrigin::Chain;
        bool oneUnit = false;           ///< inside an archive, stored as one unit (inflated whole)
        uint16_t generation = 1;
        bool used = false;
    };

    /// What FindFile found.
    struct Found {
        enum class Kind { None, Chain, Disk, Unopenable } kind = Kind::None;
        uint32_t archive = 0; ///< chain entry index, for Chain
        IndexEntry entry;     ///< for Chain
        std::wstring disk;    ///< for Disk
    };

    /// @p text in the client's ANSI code page, as UTF-16.
    [[nodiscard]] std::wstring WidenAnsi(std::string_view text);

    /// @p path made absolute and lower case: the key of an archive opened ahead of the requests.
    [[nodiscard]] std::wstring DiskKey(const std::filesystem::path& path);

    /// Blizzard::File::GetFileInfo as OldFindFile uses it: 0 nothing, 1 a file, 2 something else.
    [[nodiscard]] int Probe(const std::wstring& path);

    /// What follows the last separator of @p name.
    [[nodiscard]] std::string_view FileNameOf(std::string_view name);

    /// The error of a name or a path that is not there (error::kFileNotFound).
    [[nodiscard]] core::Error NotFound(std::string_view what);

} // namespace wxl::host::assets::internal::client

namespace wxl::host::assets {

    struct ClientFiles::State {
        using Source = internal::client::Source;
        using ChainEntry = internal::client::ChainEntry;
        using OpenFile = internal::client::OpenFile;
        using Found = internal::client::Found;
        using IndexEntry = internal::IndexEntry;
        using MpqArchive = internal::MpqArchive;
        using LooseFolder = internal::LooseFolder;

        ClientFilesOptions options;
        core::Logger log;
        internal::Limits limits;
        uint32_t handlesPerArchive = 1;
        std::vector<std::string> planned;

        // The chain. Tokens are entry index + 1 and are never reused (a session opens a few dozen).
        std::shared_mutex chainMutex;
        std::vector<ChainEntry> entries;
        uint64_t nextSequence = 1;
        bool dirty = true;
        std::unique_ptr<internal::FileIndex> index;
        std::vector<uint32_t> order;              ///< open entries, highest priority first
        std::vector<uint32_t> rank;               ///< entry index -> position in order
        std::vector<uint32_t> unlisted;           ///< open archives holding unnamed files, highest first

        // Archives opened ahead of the requests, by disk path in lower case.
        std::mutex prefetchMutex;
        std::mutex prefetchOnce;
        bool prefetchDone = false;
        core::HashMap<std::wstring, std::shared_ptr<Source>> prefetched;

        std::mutex diskHashLock;                      ///< guards the pointer, swapped by SetDataPath2 and RefreshLooseFiles
        std::shared_ptr<internal::DiskHash> diskHash;
        std::atomic<bool> diskHashLogged{false};

        std::shared_ptr<internal::DiskHash> CurrentDiskHash() {
            std::lock_guard lock(diskHashLock);
            return diskHash;
        }

        std::function<void(std::shared_ptr<void>)> releaser;

        std::mutex filesMutex;
        std::vector<OpenFile> files;
        std::vector<uint32_t> freeFiles;
        size_t openFiles = 0;

        // Diagnose: every visible path of the chain by its file name, listed at the first diagnosis and
        // again after the chain changed.
        uint64_t rebuilds = 0; ///< under chainMutex
        std::mutex namesLock;
        uint64_t namesAt = UINT64_MAX;
        core::HashMap<std::string, std::string, core::StringHash, core::StringEqual> byFileName;

        // ---- The chain (ClientFilesChain.cpp) ---------------------------------------------------------------

        /// A path as the client passes it, absolute or from its base path.
        [[nodiscard]] std::filesystem::path Resolve(std::string_view clientPath) const;

        /// An archive or a folder named like one, taken from those opened ahead when it is one of them.
        core::Result<std::shared_ptr<Source>> OpenSource(const std::filesystem::path& disk);

        /// Opens an archive or a folder named like one, now, on the calling thread.
        core::Result<std::shared_ptr<Source>> OpenSourceNow(const std::filesystem::path& disk);

        /// Puts @p source in the chain at @p priority; returns its token.
        ArchiveToken AddToChain(std::string requested, int32_t priority, std::shared_ptr<Source> source);

        /// The merged index, from the highest open entry down (ChainMount.cpp MergeIndex, with the client's
        /// order: priority, then the later open first). Caller holds chainMutex alone.
        void RebuildLocked();

        /// The chain's answer for @p path (normalised). Caller holds chainMutex shared, index fresh.
        [[nodiscard]] bool ResolveInChain(std::string_view path, uint32_t& archive, IndexEntry& out) const;

        /// Runs @p use with the chain locked shared and its index fresh.
        template <class Use>
        auto WithChain(Use&& use) {
            {
                std::shared_lock lock(chainMutex);
                if (!dirty) {
                    return use();
                }
            }
            {
                std::unique_lock lock(chainMutex);
                if (dirty) {
                    const auto started = std::chrono::steady_clock::now();
                    RebuildLocked();
                    log.Info("assets: chain index rebuilt: {} archives, {} paths ({} visible), {:.1f} ms", order.size(), index->Size(),
                             index->VisibleCount(),
                             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                }
            }
            std::shared_lock lock(chainMutex);
            return use();
        }

        // ---- The client's lookup (ClientFilesLookup.cpp) ------------------------------------------------------

        /// OldFindFile 0x00421CC0, with the paths built as the client builds them (strings appended).
        Found OldFindFile(std::string_view name);

        /// The chain alone, for @p name as the client gives it.
        Found FindInChain(std::string_view name);

        /// System_SFile2::FindFile 0x00424780. The terminal has already added s_directAccess to @p flags.
        Found FindFile(std::string_view name, uint32_t flags);

        // ---- Open files (ClientFiles.cpp) ------------------------------------------------------------------

        /// The file @p name names: in @p archive only when it is not 0 (OpenEx on an explicit archive), else as FindFile
        /// finds it with @p flags. With @p attach, a loose file of a patch folder gets its disk handle box (a file the
        /// client opens); without, nothing is kept (the engine's own reads). Refuses a file above the read limit.
        core::Result<OpenFile> Locate(ArchiveToken archive, std::string_view name, uint32_t flags, bool attach);

        /// How @p file is stored (ClientFiles::Layout).
        [[nodiscard]] FileLayout LayoutOf(const OpenFile& file) const;

        /// A loose file of a patch folder gets its disk handle box (opened at its first read or touch).
        void AttachHandle(OpenFile& file) const;

        /// Keeps @p file in a free slot; returns its token (slot and generation).
        FileToken AddFile(OpenFile file);

        /// The open file of @p token, copied (sources are shared: a copy keeps them alive while reading).
        bool GetFile(FileToken token, OpenFile& out);
    };

} // namespace wxl::host::assets
