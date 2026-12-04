// A folder named like an archive ("patch-M.MPQ\"), read as an archive whose files are loose on disk.
// Scanned once at mount: afterwards a lookup never touches the disk.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/Core.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::internal {

    class LooseFolder {
        public:
        struct File {
            std::string path;    ///< normalised (Path.hpp)
            std::string onDisk;  ///< relative to the folder, as the disk spells it
            uint64_t size = 0;
        };

        /// Scans @p root. A file of 4 GiB or more is left out (an archive file cannot be that large).
        [[nodiscard]] static core::Result<std::unique_ptr<LooseFolder>> Scan(const std::filesystem::path& root);

        [[nodiscard]] std::span<const File> Files() const noexcept {
            return m_files;
        }

        /// The file at @p path (normalised), or null.
        [[nodiscard]] const File* Find(std::string_view path) const;

        /// Reads the bytes of @p file from @p offset on into @p buffer; returns the bytes read, fewer
        /// than the buffer holds when the file on disk ends first (it may have changed since the scan).
        [[nodiscard]] core::Result<size_t> ReadInto(const File& file, uint64_t offset, std::span<std::byte> buffer) const;

        /// Where @p file is on disk.
        [[nodiscard]] std::filesystem::path DiskPath(const File& file) const;

        /// Symbolic links and junctions the scan met inside the folder and did not follow.
        [[nodiscard]] uint32_t SkippedLinks() const noexcept {
            return m_skippedLinks;
        }

        private:
        std::filesystem::path m_root;
        std::vector<File> m_files;
        uint32_t m_skippedLinks = 0;
        core::HashMap<std::string_view, uint32_t, core::StringHash, core::StringEqual> m_byPath;
    };

} // namespace wxl::host::assets::internal
