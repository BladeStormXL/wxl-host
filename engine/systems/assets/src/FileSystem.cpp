// The mounted game files (FileSystem.hpp): the public calls, each a lookup in the chain that
// Internal/ChainMount.cpp prepared once at mount.

#include "wxl/host/assets/FileSystem.hpp"

#include "Internal/Limits.hpp"
#include "Internal/MountedChain.hpp"
#include "wxl/host/assets/Path.hpp"

#include <format>

namespace wxl::host::assets {

    struct FileSystem::State : internal::MountedChain {};

    namespace {

        // The normalised path of a lookup, in a buffer each thread reuses: a lookup allocates nothing.
        // Null for a path longer than any archive name: it is absent, and is not even copied.
        const std::string* ScratchPath(std::string_view path, const internal::Limits& limits) {
            if (path.size() > limits.maxPathBytes) {
                return nullptr;
            }
            thread_local std::string buffer;
            NormalizePath(path, buffer);
            return &buffer;
        }

        core::Error NotFound(std::string_view path, const internal::Limits& limits) {
            return core::Error{std::format("file not found: {}", path.substr(0, limits.maxPathBytes)), internal::kNotFound};
        }

        core::Error TooLarge(std::string_view path, uint64_t size, const internal::Limits& limits) {
            return core::Error{std::format("{}: {} bytes, above the limit of {}", path, size, limits.maxFileBytes),
                               internal::kTooLarge};
        }

        core::Error OutOfRange(std::string_view path, uint64_t offset, uint64_t count, uint64_t size) {
            return core::Error{std::format("{}: the range {} + {} is outside its {} bytes", path, offset, count, size),
                               internal::kOutOfRange};
        }

        /// A new block of @p size bytes filled by @p read(buffer). The size comes from an archive's
        /// tables or from the disk: it is checked against the limit before the block is allocated.
        template <class Read>
        core::Result<FileData> ReadNewBlock(std::string_view path, uint64_t size, const internal::Limits& limits, Read&& read) {
            if (size > limits.maxFileBytes) {
                return TooLarge(path, size, limits);
            }
            FileData data = FileData::Allocate(static_cast<size_t>(size));
            core::Result<size_t> done = read(std::span<std::byte>(data.data(), data.size()));
            if (!done) {
                return done.error();
            }
            data.Shrink(done.value());
            return data;
        }

    } // namespace

    core::Result<std::unique_ptr<FileSystem>> FileSystem::Mount(const MountOptions& options, uint32_t threads,
                                                                core::Logger log) {
        auto state = std::make_unique<State>();
        if (core::Result<void> mounted = internal::MountChain(options, threads, log, *state); !mounted) {
            return mounted.error();
        }
        return std::unique_ptr<FileSystem>(new FileSystem(std::move(state)));
    }

    FileSystem::FileSystem(std::unique_ptr<State> state) noexcept : m_state(std::move(state)) {
    }

    FileSystem::~FileSystem() = default;

    const std::string& FileSystem::Locale() const noexcept {
        return m_state->locale;
    }

    std::span<const SourceInfo> FileSystem::Sources() const noexcept {
        return m_state->infos;
    }

    size_t FileSystem::FileCount() const noexcept {
        return m_state->index.VisibleCount();
    }

    const MountLimits& FileSystem::Limits() const noexcept {
        return m_state->limits;
    }

    bool FileSystem::Exists(std::string_view path) const {
        const std::string* normalised = ScratchPath(path, m_state->limits);
        internal::IndexEntry entry;
        return normalised != nullptr && m_state->Resolve(*normalised, entry);
    }

    core::Result<FileInfo> FileSystem::Info(std::string_view path) const {
        const std::string* normalised = ScratchPath(path, m_state->limits);
        internal::IndexEntry entry;
        if (normalised == nullptr || !m_state->Resolve(*normalised, entry)) {
            return NotFound(path, m_state->limits);
        }
        return m_state->InfoOf(entry);
    }

    core::Result<FileData> FileSystem::Read(std::string_view path) const {
        const std::string* normalised = ScratchPath(path, m_state->limits);
        internal::IndexEntry entry;
        if (normalised == nullptr || !m_state->Resolve(*normalised, entry)) {
            return NotFound(path, m_state->limits);
        }
        return ReadNewBlock(path, entry.size, m_state->limits,
                            [&](std::span<std::byte> buffer) { return m_state->ReadEntry(*normalised, entry, 0, buffer); });
    }

    core::Result<size_t> FileSystem::ReadInto(std::string_view path, std::span<std::byte> buffer) const {
        const std::string* normalised = ScratchPath(path, m_state->limits);
        internal::IndexEntry entry;
        if (normalised == nullptr || !m_state->Resolve(*normalised, entry)) {
            return NotFound(path, m_state->limits);
        }
        if (entry.size > m_state->limits.maxFileBytes) {
            return TooLarge(path, entry.size, m_state->limits);
        }
        if (buffer.size() < entry.size) {
            return core::Error{std::format("{}: buffer of {} bytes for a file of {}", path, buffer.size(), entry.size),
                               static_cast<int64_t>(entry.size)};
        }
        return m_state->ReadEntry(*normalised, entry, 0, buffer.first(entry.size));
    }

    core::Result<size_t> FileSystem::ReadRangeInto(std::string_view path, uint64_t offset, std::span<std::byte> buffer) const {
        const std::string* normalised = ScratchPath(path, m_state->limits);
        internal::IndexEntry entry;
        if (normalised == nullptr || !m_state->Resolve(*normalised, entry)) {
            return NotFound(path, m_state->limits);
        }
        if (entry.size > m_state->limits.maxFileBytes) {
            return TooLarge(path, entry.size, m_state->limits);
        }
        // The offset and the count are the caller's, the size is the archive's: compared in 64 bits
        // and without a sum, so that no pair of them can wrap into the file.
        if (offset > entry.size || buffer.size() > entry.size - offset) {
            return OutOfRange(path, offset, buffer.size(), entry.size);
        }
        if (buffer.empty()) {
            return size_t{0};
        }
        core::Result<size_t> read = m_state->ReadEntry(*normalised, entry, offset, buffer);
        if (read && read.value() != buffer.size()) {
            // A loose file that the disk no longer holds as the mount saw it.
            return OutOfRange(path, offset, buffer.size(), offset + read.value());
        }
        return read;
    }

    core::Result<FileData> FileSystem::ReadFromSource(SourceId id, std::string_view path) const {
        if (id >= m_state->sources.size()) {
            return core::Error{std::format("no source {}", id)};
        }
        const std::string* normalised = ScratchPath(path, m_state->limits);
        if (normalised == nullptr) {
            return NotFound(path, m_state->limits);
        }
        const internal::MountedSource& source = m_state->sources[id];
        if (source.kind == SourceKind::LooseFolder) {
            const internal::LooseFolder::File* file = source.folder->Find(*normalised);
            if (file == nullptr) {
                return NotFound(path, m_state->limits);
            }
            return ReadNewBlock(path, file->size, m_state->limits,
                                [&](std::span<std::byte> buffer) { return source.folder->ReadInto(*file, 0, buffer); });
        }
        const std::string name = internal::MountedChain::ArchivePath(source, *normalised);
        const internal::MpqArchive::Probe probe = source.archive->Find(name);
        if (!probe.found) {
            return NotFound(path, m_state->limits);
        }
        return ReadNewBlock(path, probe.size, m_state->limits, [&](std::span<std::byte> buffer) {
            return source.archive->ReadInto(name, probe.size, 0, buffer);
        });
    }

    void FileSystem::EnumerateImpl(std::string_view pattern, void* user, VisitFunction visit) const {
        const std::string folded = NormalizePath(pattern);
        const size_t wildcard = folded.find_first_of("*?");
        if (wildcard == std::string::npos) {
            internal::IndexEntry entry;
            if (m_state->Resolve(folded, entry)) {
                visit(user, folded, m_state->InfoOf(entry));
            }
            return;
        }
        // The literal head of the pattern rejects most paths before the glob runs.
        const std::string_view head = std::string_view(folded).substr(0, wildcard);
        m_state->index.ForEach([&](std::string_view path, const internal::IndexEntry& entry) {
            if (!entry.IsDeleted() && path.starts_with(head) && MatchPattern(path, folded)) {
                visit(user, path, m_state->InfoOf(entry));
            }
        });
    }

    void FileSystem::EnumerateSourceImpl(SourceId id, void* user, VisitFunction visit) const {
        if (id >= m_state->sources.size()) {
            return;
        }
        const internal::MountedSource& source = m_state->sources[id];
        if (source.kind == SourceKind::LooseFolder) {
            for (const internal::LooseFolder::File& file : source.folder->Files()) {
                visit(user, file.path, FileInfo{file.size, id, internal::kLooseSectorBytes});
            }
            return;
        }
        const internal::ArchiveListing listing = source.archive->List(source.prefix);
        for (const internal::ArchiveEntry& entry : listing.entries) {
            if (!entry.deleted) {
                visit(user, listing.PathOf(entry), FileInfo{entry.size, id, internal::SectorBytesOf(*source.archive, entry.oneUnit)});
            }
        }
    }

} // namespace wxl::host::assets
