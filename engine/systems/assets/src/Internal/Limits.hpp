// The bounds FileSystem puts on what an archive or a caller may ask of it (MountLimits, in
// MountOptions.hpp), as the mount keeps them, and the error codes of a refusal.

#pragma once

#include "wxl/host/assets/MountOptions.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace wxl::host::assets::internal {

    using Limits = MountLimits;

    /// @p asked with each bound brought inside what the code can honour: a file size the format can
    /// announce, a path that fits the stack buffer a name is copied to.
    [[nodiscard]] constexpr Limits Honoured(Limits asked) noexcept {
        asked.maxFileBytes = std::min(asked.maxFileBytes, Limits::kFileBytesCeiling);
        asked.maxPathBytes = std::clamp<uint32_t>(asked.maxPathBytes, 1, Limits::kPathBytesCeiling);
        return asked;
    }

    /// A name as an archive knows it is a path behind the prefix of a view ("alternate\"): this much
    /// longer than a path at most.
    inline constexpr size_t kViewPrefixRoom = 16;

    /// ERROR_FILE_NOT_FOUND: the code Windows gives a missing file, used for the same case here.
    inline constexpr int64_t kNotFound = 2;

    /// ERROR_HANDLE_EOF: the code Windows gives a read past the end of a file; here, a range that does
    /// not lie inside its file.
    inline constexpr int64_t kOutOfRange = 38;

    /// ERROR_FILE_TOO_LARGE: the code Windows gives a file above a size limit; here, maxFileBytes.
    inline constexpr int64_t kTooLarge = 223;

} // namespace wxl::host::assets::internal
