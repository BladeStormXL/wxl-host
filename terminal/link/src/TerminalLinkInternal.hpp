// SPDX-License-Identifier: GPL-3.0-or-later
// The internals of the terminal's end of the link (TerminalLink.hpp), shared by its three parts: the running link
// (TerminalLink.cpp), the engine's launch and handshake (TerminalLinkLaunch.cpp) and the plugin requests
// (TerminalLinkPlugins.cpp). The handler table's size and the text helpers, defined once in TerminalLink.cpp.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace wxl::host::terminal::detail
{
    inline constexpr uint32_t kHandlerTable = 1024;

    /// The text of @p text up to its first zero, at most @p max characters.
    std::string Narrow(const char* text, size_t max);

    /// printf-style text, sized to the text.
    std::string Format(const char* format, ...);
}
