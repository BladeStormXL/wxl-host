// How the terminal starts the engine. Read once at start: a change takes effect on the next launch.

#pragma once

#include <wxl/Annotate.hpp>

#include <string>

struct WXL_SETTINGS("Terminal") TerminalSettings
{
    /// The engine is launched as soon as the terminal loads, and Wow.exe waits for its handshake only at its first
    /// file call (ClientServices::LoadCDKey), the launch itself running on a thread of its own: the client's work in
    /// between is done while the engine starts. Off: the terminal launches and waits for the engine before letting
    /// the client go on. Either way, an engine that is missing, refused, dead or late stops the game.
    WXL_SETTING() bool EarlyLaunch = true;

    /// The level of the kernels with one variant per instruction set, here and in the engine: auto takes
    /// the best the processor and the OS allow (AVX-512, then AVX2, SSE4.2, SSE2); sse2, sse42, avx2 or avx512 caps
    /// every kernel at that level, to compare. A level the machine refuses is never taken: the best allowed is, and the
    /// lines "terminal: kernels: ..." (wxl-core.log) and "host: kernels: ..." (wxl-host.log) say why.
    WXL_SETTING() std::string Kernels = "auto";
};
