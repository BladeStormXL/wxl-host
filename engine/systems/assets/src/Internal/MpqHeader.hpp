// The header of an MPQ archive, checked before the archive is handed to StormLib.
//
// StormLib sizes its tables from the entry counts the header announces. One edited word (a hash table
// of four billion entries in a file of a few kilobytes) made it reserve 24.9 GiB and spend 4 to 5
// seconds at mount (measured on 2026-11-11 with Tests/MutatedArchiveTest.cpp). So the counts are held
// against the size of the file first, and an archive that announces more than it can hold is refused.
//
// The layout is the public one (wowdev wiki, page MPQ, "Header", SOURCED): signature "MPQ\x1A", header
// size, archive size, format version (16 bits), sector size shift (16 bits), hash table position,
// block table position, hash table entries, block table entries; each table entry is 16 bytes.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace wxl::host::assets::internal {

    /// The bytes of the file CheckMpqHeader needs: its first kMpqHeaderBytes.
    inline constexpr size_t kMpqHeaderBytes = 32;

    /// Checks the first bytes of an archive (@p start, at most kMpqHeaderBytes of them) against the
    /// size of its file, and against @p maxCompressedTableEntries where the format may compress its
    /// tables. The error says what the header announces and why it cannot be.
    [[nodiscard]] core::Result<void> CheckMpqHeader(std::span<const std::byte> start, uint64_t fileSize,
                                                    uint32_t maxCompressedTableEntries);

} // namespace wxl::host::assets::internal
