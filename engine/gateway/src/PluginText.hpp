// SPDX-License-Identifier: GPL-3.0-or-later
// Text conversions the plugin host shares: file system paths to UTF-8 and back.

#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace wxl::host::gateway::plugins
{
    /// The UTF-8 form of a path (empty for an empty path).
    inline std::string PathToUtf8(const std::filesystem::path& path)
    {
        if (path.empty()) return {};
        const std::u8string text = path.u8string();
        return std::string(reinterpret_cast<const char*>(text.data()), text.size());
    }

    /// The UTF-16 form of a NUL-terminated UTF-8 string (empty when it is null, empty or invalid).
    inline std::wstring Utf8ToWide(const char* utf8)
    {
        if (!utf8 || !utf8[0]) return {};
        const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
        if (length <= 1) return {};
        std::wstring out(static_cast<size_t>(length - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), length);
        return out;
    }
}
