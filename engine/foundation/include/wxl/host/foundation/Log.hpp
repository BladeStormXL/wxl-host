// The engine's log: Logs\wxl-host.log, the previous run kept as .previous.log, lines in the format
// of wxl-core.log ("[HH:MM:SS] text") so the same tools and agents read both
// (wxl_docs: host/architecture/lifecycle.md#log).
//
// One lock and one WriteFile per line. The libraries table
// (wxl_docs: host/architecture/dependencies.md#table-of-libraries) plans a ring per thread and a writer thread; the
// engine logs a few lines per second so the lock is enough until a profile says otherwise.
// This is an assumption, not a measurement.

#pragma once

#include <format>
#include <string_view>
#include <utility>

namespace wxl::host::foundation
{
    class Log
    {
    public:
        /// Opens (and rotates) the log file. Without it, lines go to stderr.
        static bool Open(const wchar_t* path);
        static void Close();

        static void Line(std::string_view text);

        template <class... A>
        static void Info(std::format_string<A...> format, A&&... args)
        {
            Line(std::format(format, std::forward<A>(args)...));
        }
    };
}
