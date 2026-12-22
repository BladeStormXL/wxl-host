// The file bridge: Wow.exe opens no archive itself. Its archive requests and every file it opens
// go to the engine; what the engine answers is served to the client's code through handles laid out like its own.
//
// Replaced (detours innermost on the chain, so the outer parties, wxl-core's wxl.storage providers and the profiler,
// still run first; addresses are those of the 3.3.5 Wow.exe):
//   archives  SFile::OpenArchive 0x00421950, SFileOpenArchive 0x00422040, SFile::OpenPathAsArchive 0x00421A10,
//             SFile::CloseArchive 0x00421720, SFileCloseArchive 0x00421FA0, SFile::List 0x00424FA0 (it refuses a
//             handle that is not Mopaq's or zip's before it reads the archive's name list through OpenEx);
//   files     SFile::OpenEx 0x00424B50 (SFileOpenFile 0x00424F80, SFile::ReadFile/LoadFile go through it),
//             SFileGetFileSize 0x004218C0, SFileReadFile 0x00422530, SFile::SetFilePointer 0x00421BB0,
//             SFileCloseFile 0x00422910, SFile::FileExists 0x00424E50, SFile::FileExistsEx 0x00424B10,
//             SFile::FileExistsInArchives 0x00421FC0, SFile::FileIsLocal 0x004217C0, SFile::FileGetIsLocalAmount 0x004217E0, SFileLoadFileEx 0x00421FF0
//             (which reads through Mopaq directly in the client).
//   guard     Blizzard::Mopaq::SFileOpenArchive 0x0045C480, the one function every archive open of the client
//             reaches: a call there means a path the bridge missed, and stops the game with a report.
//
// Log lines (wxl-core.log, under the extension's name):
//   files: archive '<path>' priority <p> -> engine token <t> | refused (error <e>)
//   files: OpenArchives done: <n> archives asked through the engine, <r> refused, Wow.exe opened 0 itself
//   files (periodic, 10 s): opens <n> (missing <m>), reads <n> (<w> from the window, <d> direct) <MiB>, calls <c> in <ms> ms; names not found
//     posted <p> (dropped <d>)
//   files: names the engine does not find posted to its journal with their callers | only counted

#pragma once

#include <cstdint>

namespace wxl::host::terminal
{
    class TerminalLink;
}

namespace wxl::host::terminal::files
{
    using FatalFn = void (*)(const char* reason);

    /// Files.MissingNames: post each name the engine does not find to its journal (default on).
    void SetReportMissing(bool on);

    /// Files.ExistsInArchives: SFile::FileExistsInArchives 0x00421FC0 answered by the engine (default on).
    void SetExistsInArchives(bool on);

    /// Attaches every detour; false (with the reason logged) when one did not attach.
    bool Install(TerminalLink& link, FatalFn fatal);

    /// The link is about to stop (the extension's OnStop): later calls are answered empty, never sent.
    void Stopping();

    /// The periodic line (called by the extension every frame; writes once every 10 s).
    void Tick();
}
