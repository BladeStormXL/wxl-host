// The few Win32 file calls FileSystem makes itself: folder listings, a recursive scan for the loose
// folders, and file reads. Paths cross this boundary as UTF-8 (ours) and UTF-16 (Windows).

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/ArchiveChain.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets::internal {

    [[nodiscard]] std::wstring Widen(std::string_view utf8);
    [[nodiscard]] std::string Narrow(std::wstring_view utf16);

    /// The entries of @p folder (not recursive, "." and ".." left out). An absent folder is an empty
    /// listing, not an error.
    [[nodiscard]] std::vector<ListedEntry> ListFolder(const std::filesystem::path& folder);

    struct ScannedFile {
        std::string relativePath; ///< UTF-8, backslashes, as the disk spells it
        uint64_t size = 0;
    };

    struct ScannedTree {
        std::vector<ScannedFile> files;
        uint32_t skippedLinks = 0; ///< symbolic links and junctions met, none followed
    };

    /// Every file under @p root, at any depth. Symbolic links and junctions inside the tree are not
    /// followed: a link can point back into the tree (a scan that never ends) or out of the data
    /// folder (files of the disk served as game files). @p root itself may be a link.
    [[nodiscard]] core::Result<ScannedTree> ScanTree(const std::filesystem::path& root);

    struct FileStart {
        size_t read = 0;       ///< bytes put into the buffer: all it holds, fewer for a shorter file
        uint64_t fileSize = 0;
    };

    /// The first bytes of @p path into @p buffer, and the size of the file.
    [[nodiscard]] core::Result<FileStart> ReadFileStart(const std::filesystem::path& path, std::span<std::byte> buffer);

    /// Reads the bytes of @p path from @p offset on into @p buffer; returns the bytes read, fewer than
    /// the buffer holds when the file ends first.
    [[nodiscard]] core::Result<size_t> ReadFileAt(const std::filesystem::path& path, uint64_t offset,
                                                  std::span<std::byte> buffer);

} // namespace wxl::host::assets::internal
