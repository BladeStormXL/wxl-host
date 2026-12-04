// How the engine serves the client's files. Read once at start and passed to the engine on its command
// line: a change takes effect on the next launch. The engine's log says what it took and why
// ("host: storage ... -> io threads ...", "files: opens send ...").

#pragma once

#include <wxl/Annotate.hpp>

struct WXL_SETTINGS("Files") FilesSettings
{
    /// What an open of an untouched loose file sends back with its answer: 0 its first 1 960 bytes, read on the
    /// engine's requests thread (so the client's main thread does not wait for the file's first touch on disk, about
    /// 0.45 ms when the file was never read); 1 the same bytes, read on an I/O thread; 2 nothing, the file opened on
    /// disk ahead of its reads meanwhile.
    WXL_SETTING(range(0, 2)) int OpenData = 2;

    /// The engine's I/O threads for opens, headers and small reads (0: from the drive and the processor, see the
    /// engine's log line "host: storage").
    WXL_SETTING(range(0, 64)) int LatencyThreads = 0;

    /// The engine's I/O threads for reads of 1 MiB and more (0: from the drive).
    WXL_SETTING(range(0, 16)) int BulkThreads = 0;

    /// Every file call with its times in Logs\wxl-host.files.trace (64 MiB at most), for the replay bench.
    WXL_SETTING() bool FileTrace = true;

    /// Each name the engine does not find posted to it with the client function asked and its callers (one walk of
    /// the stack and one message per name not found): the engine keeps them, counted, in
    /// Logs\wxl-host.missing.tsv with what each is. Off: only counted.
    WXL_SETTING() bool MissingNames = true;

    /// The loading screen of a map: SFile::FileExistsInArchives, which the client asks before it loads the screen of
    /// Map.LoadingScreenID, answered by the engine's chain. Off: Wow.exe's own lookup, which finds nothing (no archive
    /// is open in it: the engine serves every file), so every map shows the default screen. Each call is logged.
    WXL_SETTING() bool ExistsInArchives = true;

    /// What inflates the zlib sectors of the archives in the engine: 1 libdeflate, 0 the zlib 1.2.5 that
    /// StormLib bundles (the same bytes, decoded slower). Read when the engine starts. Line:
    /// "assets: zlib sectors of the archives inflated by ..." in wxl-host.log.
    WXL_SETTING(range(0, 1)) int Inflate = 1;
};
