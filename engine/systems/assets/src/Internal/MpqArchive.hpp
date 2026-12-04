// One MPQ archive, read through StormLib (MIT). Nothing of StormLib leaves this file and its .cpp.
//
// StormLib is not made for several threads on one archive handle: opening a file may write into the
// archive's tables (the name of a file the list did not name is stored on first open), and a handle's
// stream keeps a position. So a handle is used by one thread at a time: the archive keeps a small pool
// (HandlePool.hpp) and opens more handles on demand, up to a limit, when threads read it at once. Every
// handle is opened without StormLib's name list and attributes: List() reads the name list itself, much
// faster.
//
// An archive is a file anyone can edit. What it announces is bounded here before it is used
// (Limits.hpp): a name longer than maxPathBytes is not a name, a name list larger than maxFileBytes
// is no list, and a file is only ever looked up by the hash of its name.
//
// A file is stored in sectors compressed one by one, or as one unit compressed whole. The sectors are
// what makes a range read worth its name: StormLib keeps a table of where each sector starts, so the
// bytes [offset, offset + size) cost the sectors they touch and nothing of what precedes them. A file
// stored as one unit has no such table: any range of it costs the whole file.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "Internal/HandlePool.hpp"
#include "Internal/Limits.hpp"
#include "wxl/host/assets/FileRange.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::internal {

    /// A file the archive's name list knows, as the index stores it.
    struct ArchiveEntry {
        uint32_t pathOffset = 0; ///< where its path starts in ArchiveListing::paths
        uint32_t pathSize = 0;
        uint32_t size = 0;
        bool deleted = false; ///< a deletion marker: the path is gone from every source below
        bool oneUnit = false; ///< stored as one unit, not in sectors
    };

    /// The named files of an archive. Their paths sit one after the other in one block: one allocation
    /// for the largest archive's 118,769 names instead of one each.
    struct ArchiveListing {
        std::string paths; ///< every entry's path, normalised (Path.hpp)
        std::vector<ArchiveEntry> entries;
        uint32_t unlisted = 0; ///< files the archive holds under no known name

        [[nodiscard]] std::string_view PathOf(const ArchiveEntry& entry) const noexcept {
            return std::string_view(paths).substr(entry.pathOffset, entry.pathSize);
        }
    };

    class MpqArchive {
        public:
        /// Opens @p path read only. @p maxHandles bounds the pool (at least 1); @p limits are the
        /// mount's, already brought inside what the code can honour (Honoured).
        [[nodiscard]] static core::Result<std::unique_ptr<MpqArchive>> Open(const std::filesystem::path& path,
                                                                            uint32_t maxHandles, const Limits& limits);
        MpqArchive(const MpqArchive&) = delete;
        MpqArchive& operator=(const MpqArchive&) = delete;

        /// Every file the archive's name list "(listfile)" names (and its internal files), each looked up
        /// once. With @p prefix, only the files under it, the prefix taken off ("alternate\").
        [[nodiscard]] ArchiveListing List(std::string_view prefix = {}) const;

        /// Whether the archive holds @p path (normalised), and its size; a deletion marker reads as
        /// absent with @p deleted set.
        struct Probe {
            bool found = false;
            bool deleted = false;
            bool oneUnit = false;
            uint32_t size = 0;
        };
        [[nodiscard]] Probe Find(std::string_view path) const;

        /// Reads the bytes [offset, offset + buffer.size()) of @p path into @p buffer, all of them or
        /// none. @p fileSize is the size the caller knows the file by: a file of another size, and a
        /// range that does not lie inside it, are refused.
        [[nodiscard]] core::Result<size_t> ReadInto(std::string_view path, uint64_t fileSize, uint64_t offset,
                                                    std::span<std::byte> buffer) const;

        /// Reads each range of @p path with one open of the file, all of them or none; returns the bytes read. StormLib
        /// keeps a file stored as one unit inflated for the handle, and the last sector it read: ranges in one call share
        /// that work (a texture's header, then its mip levels). Ranges must lie inside the file (fileSize).
        [[nodiscard]] core::Result<size_t> ReadRangesInto(std::string_view path, uint64_t fileSize,
                                                          std::span<const FileRange> ranges) const;

        /// The bytes of a sector: every file stored in sectors is cut at the multiples of it.
        [[nodiscard]] uint32_t SectorBytes() const noexcept {
            return m_sectorBytes;
        }

        private:
        MpqArchive(std::filesystem::path path, void* first, uint32_t maxHandles, const Limits& limits);

        std::filesystem::path m_path;
        Limits m_limits;
        size_t m_maxNameBytes; ///< a path of m_limits.maxPathBytes behind a view's prefix
        uint32_t m_sectorBytes = 0;
        mutable HandlePool m_handles;
    };

} // namespace wxl::host::assets::internal
