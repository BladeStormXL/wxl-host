// Text helpers for log lines, header-only, shared by the terminal (x86) and the engine (x64).
//
// Why they exist: wxl-core caps a line at 1024 bytes (wxl::Log::kLineSize, then its own buffer once the extension's
// name is added), and a printf into a fixed buffer cut the same way. The periodic measurement lines are longer
// (one such line, "texels read through the callbacks", came after byte 1035 and never reached the log). Nothing here
// drops text: VFormat sizes its buffer to the line, and SplitLogLine cuts a long line into pieces that each fit,
// every piece but the last ending with kMoreMark and every piece but the first starting with kContMark.

#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace wxl::host::protocol {

    /// What the log carries of a line at most, name tag of the extension and "[HH:MM:SS] " excluded (1023 bytes from
    /// wxl-core, less the tag, "wxl-host: ", and room). Estimated: 960 leaves 40 bytes of margin.
    inline constexpr size_t kLogPieceChars = 960;

    inline constexpr std::string_view kMoreMark = " (cont.)";  ///< ends a piece that goes on in the next line
    inline constexpr std::string_view kContMark = "(cont.) ";  ///< starts a piece that goes on from the line before

    /// printf into a string of the size the text needs.
    inline std::string VFormat(const char* format, va_list args) {
        char    stack[512];
        va_list again;
        va_copy(again, args);
        const int needed = std::vsnprintf(stack, sizeof stack, format, args);
        std::string out;
        if (needed < 0) {
            va_end(again);
            return out;
        }
        if (static_cast<size_t>(needed) < sizeof stack) {
            out.assign(stack, static_cast<size_t>(needed));
        } else {
            out.resize(static_cast<size_t>(needed) + 1);
            std::vsnprintf(out.data(), out.size(), format, again);
            out.resize(static_cast<size_t>(needed));
        }
        va_end(again);
        return out;
    }

    /// printf into a string of the size the text needs.
    inline std::string FormatText(const char* format, ...) {
        va_list args;
        va_start(args, format);
        std::string out = VFormat(format, args);
        va_end(args);
        return out;
    }

    /// Calls @p emit(std::string_view) once for a line that fits @p maxChars, else for the pieces it is cut into. A cut
    /// falls after the last ", ", "; " or ": " in the second half of the room left, else after the last space, else
    /// where the room ends (never inside a UTF-8 sequence).
    template <class Emit>
    void SplitLogLine(std::string_view line, Emit&& emit, size_t maxChars = kLogPieceChars) {
        if (line.size() <= maxChars) {
            emit(line);
            return;
        }
        std::string piece;
        bool        first = true;
        while (!line.empty()) {
            piece.clear();
            if (!first) piece.append(kContMark);
            const size_t room = maxChars - piece.size() - kMoreMark.size();
            if (line.size() + piece.size() <= maxChars) {
                piece.append(line);
                emit(std::string_view(piece));
                return;
            }
            size_t cut = 0;
            for (size_t i = room; i > room / 2; --i) {  // the last separator in the second half of the room
                const char c = line[i - 1];
                if ((c == ' ' && i >= 2 && (line[i - 2] == ',' || line[i - 2] == ';' || line[i - 2] == ':'))) {
                    cut = i;
                    break;
                }
            }
            if (!cut) {
                for (size_t i = room; i > room / 2; --i)
                    if (line[i - 1] == ' ') {
                        cut = i;
                        break;
                    }
            }
            if (!cut) {
                cut = room;
                while (cut > 1 && (static_cast<unsigned char>(line[cut]) & 0xC0u) == 0x80u) --cut;  // not inside a UTF-8 sequence
            }
            piece.append(line.substr(0, cut));
            piece.append(kMoreMark);
            emit(std::string_view(piece));
            line.remove_prefix(cut);
            first = false;
        }
    }

}  // namespace wxl::host::protocol
