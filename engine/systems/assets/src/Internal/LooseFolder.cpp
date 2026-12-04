// A loose folder read as an archive (LooseFolder.hpp).

#include "Internal/LooseFolder.hpp"

#include "Internal/Win32Files.hpp"
#include "wxl/host/assets/Path.hpp"

namespace wxl::host::assets::internal {

    core::Result<std::unique_ptr<LooseFolder>> LooseFolder::Scan(const std::filesystem::path& root) {
        core::Result<ScannedTree> scanned = ScanTree(root);
        if (!scanned) {
            return scanned.error();
        }
        auto folder = std::make_unique<LooseFolder>();
        folder->m_root = root;
        folder->m_skippedLinks = scanned.value().skippedLinks;
        folder->m_files.reserve(scanned.value().files.size());
        for (ScannedFile& file : scanned.value().files) {
            if (file.size >= (uint64_t{1} << 32)) {
                continue;
            }
            std::string path = NormalizePath(file.relativePath);
            folder->m_files.push_back({std::move(path), std::move(file.relativePath), file.size});
        }
        // The keys point into m_files, which no longer moves.
        folder->m_byPath.reserve(folder->m_files.size());
        for (uint32_t i = 0; i < folder->m_files.size(); ++i) {
            folder->m_byPath.emplace(std::string_view(folder->m_files[i].path), i);
        }
        return folder;
    }

    const LooseFolder::File* LooseFolder::Find(std::string_view path) const {
        const auto it = m_byPath.find(path);
        return it == m_byPath.end() ? nullptr : &m_files[it->second];
    }

    std::filesystem::path LooseFolder::DiskPath(const File& file) const {
        return m_root / Widen(file.onDisk);
    }

    core::Result<size_t> LooseFolder::ReadInto(const File& file, uint64_t offset, std::span<std::byte> buffer) const {
        return ReadFileAt(m_root / Widen(file.onDisk), offset, buffer);
    }

} // namespace wxl::host::assets::internal
