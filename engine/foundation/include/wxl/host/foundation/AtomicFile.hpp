// A file written whole or not at all: the bytes go to a temporary file beside it, named for the writing
// thread, which is then moved over the file. A crash, a full drive or a second writer leaves the old file or the new
// one, never half of one, and never a temporary file behind a failure.
//
// Used by FilesGateway's journal of missing names.

#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string_view>

namespace wxl::host::foundation
{
    /// Writes @p bytes as the whole content of @p path; false when it could not (the old content then stays). The
    /// folder must exist. Any thread, several at once on one path (the last move wins).
    bool WriteFileAtomically(const std::filesystem::path& path, std::span<const std::byte> bytes);

    inline bool WriteFileAtomically(const std::filesystem::path& path, std::string_view text)
    {
        return WriteFileAtomically(path, std::as_bytes(std::span(text.data(), text.size())));
    }
}
