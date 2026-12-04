// The mounted game files: a data folder, its archive chain and one index of every path it holds.
//
// Mount opens the chain (ArchiveChain.hpp), on several threads at once, and
// merges the content of every source into one index, built once: a path is then found by one hash
// lookup, whatever the number of archives. The index is immutable
// after Mount, so every method below may be called from any thread at once. Reading an archive goes
// through StormLib handles that are never shared between two threads (MountOptions::handlesPerArchive).
//
// Paths are game paths ("Interface\Glues\Models\UI_MainMenu\UI_MainMenu.m2"): case and separator style do
// not matter (Path.hpp).
//
// An archive is a file anyone can edit, so what it announces is bounded (MountOptions::limits, with
// these defaults): a path longer than 512 bytes is absent, and a file announced larger than 256 MiB is
// seen (Exists, Info) but never read: its reads fail with code 223, before any memory is allocated for
// it.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/FileData.hpp"
#include "wxl/host/assets/MountOptions.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets {

    /// The index of a source in the chain: 0 is the highest priority.
    using SourceId = uint16_t;

    enum class SourceKind {
        Archive,      ///< an MPQ archive
        ArchiveView,  ///< the part of an archive under a prefix ("alternate\")
        LooseFolder,  ///< a folder named like an archive, read file by file
    };

    struct SourceInfo {
        std::string relativePath; ///< from the data folder: "patch-3.MPQ", "frFR\locale-frFR.MPQ"
        SourceKind kind = SourceKind::Archive;
        SourceTier tier = SourceTier::Base;
        uint32_t fileCount = 0;      ///< paths this source holds (deletion markers included)
        uint32_t deletedCount = 0;   ///< deletion markers: paths this source hides from those below it
        uint32_t unlistedCount = 0;  ///< files without a name in the archive's own list (not indexed)
    };

    struct FileInfo {
        uint64_t size = 0;
        SourceId source = 0; ///< where the file is read from

        /// How the file is cut for ReadRangeInto. An archive stores a file in sectors of this many
        /// bytes, compressed one by one: a range costs the sectors it touches, so ranges that start on
        /// a multiple of it share no work. 0 for a file stored as one unit, compressed whole: any
        /// range of it costs the whole file, so it is better read whole. 1 for a loose file, which is
        /// not compressed.
        uint32_t sectorBytes = 0;
    };

    class FileSystem {
        public:
        /// Mounts @p options.dataFolder. The sources are opened and listed on up to @p threads threads
        /// at once, the calling thread helping (0: one per hardware thread; 1: one after the other on
        /// the calling thread). Writes one line to @p log: the locale, the sources in
        /// order, the file count and the time taken. Fails when the folder or a required archive is
        /// missing, or when an archive is refused.
        [[nodiscard]] static core::Result<std::unique_ptr<FileSystem>> Mount(const MountOptions& options,
                                                                             uint32_t threads,
                                                                             core::Logger log);

        ~FileSystem();
        FileSystem(const FileSystem&) = delete;
        FileSystem& operator=(const FileSystem&) = delete;

        /// The locale mounted (after the fallback, if any).
        [[nodiscard]] const std::string& Locale() const noexcept;

        /// The chain, highest priority first; a SourceId indexes this list.
        [[nodiscard]] std::span<const SourceInfo> Sources() const noexcept;

        /// Number of distinct paths visible through the chain (deleted ones excluded).
        [[nodiscard]] size_t FileCount() const noexcept;

        /// The limits this mount holds archives and callers to: MountOptions::limits, each brought
        /// inside what the code can honour. A caller that allocates for a file before it reads it
        /// (ReadInto, ReadRangeInto) holds Info(path).size against maxFileBytes first.
        [[nodiscard]] const MountLimits& Limits() const noexcept;

        [[nodiscard]] bool Exists(std::string_view path) const;

        /// The size of @p path and the source it is read from; no read.
        [[nodiscard]] core::Result<FileInfo> Info(std::string_view path) const;

        /// Reads @p path whole into a new block. Fails with code 2 for an absent file, 223 for one above
        /// the read limit.
        [[nodiscard]] core::Result<FileData> Read(std::string_view path) const;

        /// Reads @p path whole into @p buffer, which must hold Info(path).size bytes; returns the size.
        [[nodiscard]] core::Result<size_t> ReadInto(std::string_view path, std::span<std::byte> buffer) const;

        /// Reads the bytes [offset, offset + buffer.size()) of @p path into @p buffer, all of them or
        /// none; returns buffer.size(). Made for one large file read by several threads at once, each
        /// into its own part of one buffer: every call borrows its own archive handle, and
        /// FileInfo::sectorBytes says where to cut. Fails with code 2 for an absent file, 223 for one
        /// above the read limit, 38 for a range that does not lie inside the file.
        [[nodiscard]] core::Result<size_t> ReadRangeInto(std::string_view path, uint64_t offset,
                                                         std::span<std::byte> buffer) const;

        /// Reads @p path from one source only, even when a higher one hides it (tools, checks).
        [[nodiscard]] core::Result<FileData> ReadFromSource(SourceId source, std::string_view path) const;

        /// Calls @p visit(path, info) for every visible path matching @p pattern (Path.hpp, MatchPattern),
        /// with the normalised path. The order is unspecified. A pattern without wildcard before its end
        /// ("shaders\pixel\ps_3_0\*") is served by a prefix test first.
        template <class Visit>
        void Enumerate(std::string_view pattern, Visit&& visit) const {
            EnumerateImpl(pattern, &visit, [](void* user, std::string_view path, const FileInfo& info) {
                (*static_cast<Visit*>(user))(path, info);
            });
        }

        /// The paths of one source, the ones a higher source hides included, deletion markers left out
        /// (tools, checks). Lists the archive again: not for a hot path.
        template <class Visit>
        void EnumerateSource(SourceId source, Visit&& visit) const {
            EnumerateSourceImpl(source, &visit, [](void* user, std::string_view path, const FileInfo& info) {
                (*static_cast<Visit*>(user))(path, info);
            });
        }

        private:
        struct State;
        using VisitFunction = void (*)(void* user, std::string_view path, const FileInfo& info);

        explicit FileSystem(std::unique_ptr<State> state) noexcept;
        void EnumerateImpl(std::string_view pattern, void* user, VisitFunction visit) const;
        void EnumerateSourceImpl(SourceId source, void* user, VisitFunction visit) const;

        std::unique_ptr<State> m_state;
    };

} // namespace wxl::host::assets
