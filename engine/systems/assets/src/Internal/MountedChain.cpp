// Lookups and reads on a mounted chain (MountedChain.hpp).

#include "Internal/MountedChain.hpp"

namespace wxl::host::assets::internal {

    std::string MountedChain::ArchivePath(const MountedSource& source, std::string_view path) {
        // A view is rare (alternate folders); building its name per lookup costs less than keeping a
        // second index for it.
        std::string name;
        name.reserve(source.prefix.size() + path.size());
        name.append(source.prefix).append(path);
        return name;
    }

    bool MountedChain::Resolve(std::string_view path, IndexEntry& out) const {
        const IndexEntry* entry = index.Find(path);
        const SourceId limit = entry != nullptr ? entry->source : static_cast<SourceId>(sources.size());
        for (SourceId id : unlistedSources) {
            if (id >= limit) {
                break;
            }
            const MountedSource& source = sources[id];
            const MpqArchive::Probe probe = source.prefix.empty() ? source.archive->Find(path) : source.archive->Find(ArchivePath(source, path));
            if (probe.found || probe.deleted) {
                const uint16_t flags = (probe.deleted ? IndexEntry::kDeleted : uint16_t{0}) |
                                       (probe.oneUnit ? IndexEntry::kOneUnit : uint16_t{0});
                out = {probe.size, id, flags, 0};
                return probe.found;
            }
        }
        if (entry == nullptr || entry->IsDeleted()) {
            return false;
        }
        out = *entry;
        return true;
    }

    FileInfo MountedChain::InfoOf(const IndexEntry& entry) const noexcept {
        const MountedSource& source = sources[entry.source];
        const uint32_t sectorBytes =
            source.kind == SourceKind::LooseFolder ? kLooseSectorBytes : SectorBytesOf(*source.archive, entry.IsOneUnit());
        return FileInfo{entry.size, entry.source, sectorBytes};
    }

    core::Result<size_t> MountedChain::ReadEntry(std::string_view path, const IndexEntry& entry, uint64_t offset,
                                                 std::span<std::byte> buffer) const {
        const MountedSource& source = sources[entry.source];
        if (source.kind == SourceKind::LooseFolder) {
            return source.folder->ReadInto(source.folder->Files()[entry.local], offset, buffer);
        }
        if (source.prefix.empty()) {
            return source.archive->ReadInto(path, entry.size, offset, buffer);
        }
        return source.archive->ReadInto(ArchivePath(source, path), entry.size, offset, buffer);
    }

} // namespace wxl::host::assets::internal
