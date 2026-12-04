// The merged index (FileIndex.hpp).

#include "Internal/FileIndex.hpp"

#include <cstring>

namespace wxl::host::assets::internal {

    bool FileIndex::AddIfAbsent(std::string_view path, const IndexEntry& entry) {
        // One probe for both answers. The key first views the caller's bytes, then, once the path is
        // known to be new, its copy in the arena: the same text, so the map's order does not change.
        const auto [slot, added] = m_map.try_emplace(path, entry);
        if (!added) {
            return false;
        }
        char* copy = static_cast<char*>(m_names.Allocate(path.size(), 1));
        std::memcpy(copy, path.data(), path.size());
        slot->first = std::string_view(copy, path.size());
        if (entry.IsDeleted()) {
            ++m_deleted;
        }
        return true;
    }

    size_t FileIndex::MemoryBytes() const noexcept {
        // The dense value array plus the bucket array (unordered_dense keeps both, per its README).
        const size_t values = m_map.values().capacity() * sizeof(std::pair<std::string_view, IndexEntry>);
        const size_t buckets = m_map.bucket_count() * 8;
        return m_names.BytesReserved() + values + buckets;
    }

} // namespace wxl::host::assets::internal
