// A part of a file to read: where it starts and the buffer it goes to, as many bytes as the buffer holds.
// Made for a reader that wants a few parts of a large file and not the rest, such as the engine's texture reader
// (docs/vulkan-design.md: a BLP's header, then the mip levels it keeps).

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace wxl::host::assets {

    struct FileRange {
        uint64_t offset = 0;
        std::span<std::byte> bytes; ///< [offset, offset + bytes.size()) of the file go here
    };

} // namespace wxl::host::assets
