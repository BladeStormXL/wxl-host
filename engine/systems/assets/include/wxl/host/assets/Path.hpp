// Game paths, as the archives name their files: case does not matter and '/' reads as '\'. The engine keeps
// one spelling of every path, the normalised one: ASCII lower case, backslashes, no leading separator.
// The archive hash of the MPQ format folds case and separators the same way (wowdev wiki, page MPQ,
// "Hash table"), so a normalised path finds the same file as its original spelling.

#pragma once

#include <string>
#include <string_view>

namespace wxl::host::assets {

    /// ASCII lower case of one byte; other bytes are kept (the archive hash folds ASCII only).
    [[nodiscard]] constexpr char FoldPathChar(char c) noexcept {
        if (c >= 'A' && c <= 'Z') {
            return static_cast<char>(c + ('a' - 'A'));
        }
        return c == '/' ? '\\' : c;
    }

    /// Writes the normalised form of @p path into @p out (cleared first): ASCII lower case, '/' turned to
    /// '\', leading separators dropped. Repeated separators are kept, as the archive hash keeps them.
    void NormalizePath(std::string_view path, std::string& out);

    [[nodiscard]] std::string NormalizePath(std::string_view path);

    /// True when the normalised @p path matches @p pattern: '*' matches any run of characters (the
    /// separator included, so "Shaders\*.bls" also reaches sub-folders), '?' exactly one. The pattern
    /// is folded like a path, so case and separator style do not matter.
    [[nodiscard]] bool MatchPattern(std::string_view path, std::string_view pattern) noexcept;

} // namespace wxl::host::assets
