// SPDX-License-Identifier: GPL-3.0-or-later
// Publishes the "wxl.host" WarcraftXL service so sibling x86 extensions can load x64 plugins and exchange IPC.

#pragma once

#include <string>

namespace wxl::host::terminal
{
    class TerminalLink;
}

namespace wxl::host::terminal::hostbridge
{
    /// Publishes the "wxl.host" v1 WarcraftXL service backed by the active TerminalLink.
    bool Publish(TerminalLink& link, const std::wstring& hostFolder);
}
