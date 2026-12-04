// Path normalisation and pattern matching (Path.hpp).

#include "wxl/host/assets/Path.hpp"

#include <cstddef>

namespace wxl::host::assets {

    void NormalizePath(std::string_view path, std::string& out) {
        out.clear();
        size_t start = 0;
        while (start < path.size() && (path[start] == '\\' || path[start] == '/')) {
            ++start;
        }
        out.resize(path.size() - start);
        for (size_t i = start; i < path.size(); ++i) {
            out[i - start] = FoldPathChar(path[i]);
        }
    }

    std::string NormalizePath(std::string_view path) {
        std::string out;
        NormalizePath(path, out);
        return out;
    }

    bool MatchPattern(std::string_view path, std::string_view pattern) noexcept {
        // Iterative glob with one backtrack point: the last '*' seen and where it started matching.
        size_t p = 0;
        size_t t = 0;
        size_t starAt = std::string_view::npos;
        size_t starText = 0;
        while (t < path.size()) {
            if (p < pattern.size()) {
                const char wanted = FoldPathChar(pattern[p]);
                if (wanted == '*') {
                    starAt = p++;
                    starText = t;
                    continue;
                }
                if (wanted == '?' || wanted == path[t]) {
                    ++p;
                    ++t;
                    continue;
                }
            }
            if (starAt == std::string_view::npos) {
                return false;
            }
            p = starAt + 1;
            t = ++starText;
        }
        while (p < pattern.size() && pattern[p] == '*') {
            ++p;
        }
        return p == pattern.size();
    }

} // namespace wxl::host::assets
