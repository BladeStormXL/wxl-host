// The merged index of a mounted chain: for every path, the source that wins and what is known of the
// file without reading it. Built once, from the highest source down: the first source to name a path
// takes it, and a deletion marker takes it too, as "deleted", so that the sources below it never show
// it. Immutable afterwards, hence read by any thread without a lock.
//
// The path strings live in one block per few thousand names (a linear arena), and the map holds views of
// them: one allocation per block, not per path.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/Core.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wxl::host::assets::internal {

    struct IndexEntry {
        uint32_t size = 0;
        uint16_t source = 0;
        uint16_t flags = 0;
        uint32_t local = 0; ///< the file's number in its source, for the sources that need one

        static constexpr uint16_t kDeleted = 1;
        static constexpr uint16_t kOneUnit = 2; ///< stored as one unit in its archive, not in sectors

        [[nodiscard]] bool IsDeleted() const noexcept {
            return (flags & kDeleted) != 0;
        }

        [[nodiscard]] bool IsOneUnit() const noexcept {
            return (flags & kOneUnit) != 0;
        }
    };

    class FileIndex {
        public:
        FileIndex() : m_names(256 * 1024) {
        }

        void Reserve(size_t count) {
            m_map.reserve(count);
        }

        /// Adds @p path (normalised) unless a higher source already holds it; true when added.
        bool AddIfAbsent(std::string_view path, const IndexEntry& entry);

        /// The entry of @p path (normalised), or null.
        [[nodiscard]] const IndexEntry* Find(std::string_view path) const {
            const auto it = m_map.find(path);
            return it == m_map.end() ? nullptr : &it->second;
        }

        [[nodiscard]] size_t Size() const noexcept {
            return m_map.size();
        }

        /// Visible paths (deletion markers left out).
        [[nodiscard]] size_t VisibleCount() const noexcept {
            return m_map.size() - m_deleted;
        }

        /// Bytes used by the names and the map.
        [[nodiscard]] size_t MemoryBytes() const noexcept;

        template <class Visit>
        void ForEach(Visit&& visit) const {
            for (const auto& [path, entry] : m_map) {
                visit(path, entry);
            }
        }

        private:
        core::LinearArena m_names;
        core::HashMap<std::string_view, IndexEntry, core::StringHash, core::StringEqual> m_map;
        size_t m_deleted = 0;
    };

} // namespace wxl::host::assets::internal
