// A mounted chain: its sources, opened, and the merged index. Built once by MountChain (ChainMount.cpp),
// in named steps; read afterwards by any thread through Resolve and ReadEntry, which never change it.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/FileSystem.hpp"
#include "Internal/FileIndex.hpp"
#include "Internal/Limits.hpp"
#include "Internal/LooseFolder.hpp"
#include "Internal/MpqArchive.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::internal {

    /// One source of the chain, as mounted.
    struct MountedSource {
        SourceKind kind = SourceKind::Archive;
        std::unique_ptr<MpqArchive> ownedArchive;
        const MpqArchive* archive = nullptr; ///< ownedArchive, or for a view the archive it looks into
        std::string prefix;                  ///< for a view: "alternate\"
        std::unique_ptr<LooseFolder> folder;
    };

    struct MountedChain {
        std::string locale;
        Limits limits; ///< the mount's, brought inside what the code can honour
        std::vector<SourceInfo> infos;
        std::vector<MountedSource> sources;
        std::vector<SourceId> unlistedSources; ///< sources holding unnamed files, highest first
        FileIndex index;

        /// The winning entry of @p path (normalised). Sources that hold unnamed files are probed by hash
        /// when they rank above the index's answer: the index cannot know those files.
        [[nodiscard]] bool Resolve(std::string_view path, IndexEntry& out) const;

        /// What Info and Enumerate say of the file @p entry describes.
        [[nodiscard]] FileInfo InfoOf(const IndexEntry& entry) const noexcept;

        /// Reads the bytes [offset, offset + buffer.size()) of the file @p entry describes into
        /// @p buffer; the caller has held the range against entry.size. Returns the bytes read: all of
        /// them from an archive, fewer from a loose file that the disk no longer holds whole.
        [[nodiscard]] core::Result<size_t> ReadEntry(std::string_view path, const IndexEntry& entry, uint64_t offset,
                                                     std::span<std::byte> buffer) const;

        /// The name a source's archive knows @p path under: the path itself, or the view's prefix and it.
        [[nodiscard]] static std::string ArchivePath(const MountedSource& source, std::string_view path);
    };

    /// The bytes a file's sectors hold, as FileInfo::sectorBytes gives them: the archive's sector for
    /// a file stored in sectors, 0 for one stored as one unit.
    [[nodiscard]] inline uint32_t SectorBytesOf(const MpqArchive& archive, bool oneUnit) noexcept {
        return oneUnit ? 0 : archive.SectorBytes();
    }

    /// A loose file is not compressed: any byte of it is as good a place to cut as any other.
    inline constexpr uint32_t kLooseSectorBytes = 1;

    /// Mounts @p options into @p chain and writes the mount line to @p log. The sources are opened on
    /// up to @p threads threads (0: one per hardware thread; 1: the calling thread alone).
    [[nodiscard]] core::Result<void> MountChain(const MountOptions& options, uint32_t threads, core::Logger log,
                                                MountedChain& chain);

} // namespace wxl::host::assets::internal
