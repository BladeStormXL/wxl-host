// The engine's side of the client's file layer: Wow.exe keeps deciding which archives to open, in
// which order and which are required (InitializeWowConfig 0x00405DD0), but it does not open one
// itself. It asks; this class opens, resolves every file name as the client's SFile layer would, and reads.
//
// What it reproduces of Wow.exe 12340 (wow_x86 / wow_x64, same addresses):
// - SFile::OpenArchive 0x00421950, SFile::OpenPathAsArchive 0x00421A10, SFileOpenArchive 0x00422040: an
//   archive or a folder named like one, at a priority; SFile::CloseArchive 0x00421720.
// - System_SFile2::FindFile 0x00424780, the lookup behind OpenEx 0x00424B50, FileExists 0x00424E50 and
//   FileExistsEx 0x00424B10: an absolute name or the old lookup (OldFindFile 0x00421CC0) on disk; with
//   flags & 3, the table of loose files of the game folder (BuildFileSystemHash 0x00424690, DiskHash); else
//   the archive chain, highest priority first, a deletion marker ending the search (ResolveInChain
//   0x0045FA10).
// - OpenEx on an explicit archive: that archive only.
//
// Every method may be called from any thread. Lookups share a lock; opening or closing an archive takes it
// alone, and the merged index is rebuilt at the next lookup after a change.

#pragma once

#include "wxl/host/assets/Core.hpp"
#include "wxl/host/assets/FileRange.hpp"
#include "wxl/host/assets/MountOptions.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wxl::host::assets {

    /// An archive the client opened through the engine: what it holds in place of an SArchive*. 0 is none.
    using ArchiveToken = uint32_t;

    /// A file the client opened through the engine: what its file handle refers to. 0 is none.
    using FileToken = uint32_t;

    /// Bits of the lookup flags that are the engine's, above the client's own (the client's are below 0x10000;
    /// 0x20000 is OpenEx's "read it whole", which the terminal handles).
    namespace lookup {
        /// System_SFile2::s_useOldFindFile 0x00B32040 was set: every lookup goes through OldFindFile.
        inline constexpr uint32_t kOldFindFile = 0x80000000u;
        /// SFile::FileExistsInArchives 0x00421FC0: Mopaq::SFileFileExists 0x00460EA0 with no archive and flags 0, the
        /// chain alone (no disk table, no old lookup, whatever the name).
        inline constexpr uint32_t kChainOnly = 0x40000000u;
    }

    /// A path as the client holds it, as the path of the disk its file layer reaches with it. The client's paths
    /// are UTF-8 (its base path comes from GetModuleFileNameUTF8 through OsGetExePath 0x0086BEA0) and its file
    /// layer turns them into the ANSI code page before each call to Windows (ToNative 0x00433650).
    [[nodiscard]] std::filesystem::path ClientPath(std::string_view path);

    /// A path of the disk as UTF-8 text, for a log line or an answer: the client's names beside it are UTF-8, and
    /// path::string() gives the ANSI code page instead (and, in some standard libraries, throws for a path that
    /// code page does not hold).
    [[nodiscard]] std::string PathText(const std::filesystem::path& path);

    struct ClientFilesOptions {
        /// The client's base path (SFile::m_basePath 0x00B32360), the folder relative names start from, and
        /// its current directory when it is empty. From the client's bytes: ClientPath.
        std::filesystem::path basePath;
        /// s_dataPath 0x00B32258 ("Data\") and s_dataPath2 0x00B32150 (usually empty).
        std::string dataPath = "Data\\";
        std::string dataPath2;
        /// The locale the client mounts ("frFR"): used to open the chain ahead of the client's requests.
        std::string locale;
        /// Threads that open the planned archives ahead of the requests (0: one per hardware thread).
        uint32_t prefetchThreads = 0;
        /// Archive handles per archive (MountOptions::handlesPerArchive).
        uint32_t handlesPerArchive = 0;
        MountLimits limits;
        /// A loose file of a patch folder keeps its disk handle from its first read to its close: the
        /// first open of a file on disk costs about 0.25 ms on a machine with an antivirus on access, every
        /// later one about 10 us; reopening it for each read of a window or a 4 MiB piece pays that again.
        bool keepHandles = true;
        /// Tests and the replay bench only: loose files read without the system cache (FILE_FLAG_NO_BUFFERING), so
        /// every read reaches the drive as on a cold start.
        bool coldReads = false;
    };

    /// What a read or a touch cost on disk, for the engine's measures.
    struct ReadInfo {
        uint32_t touchMicros = 0; ///< the file's open on disk, when this call made it (its first touch)
    };

    /// Windows error codes the client's SErrSetLastError receives for a failure.
    namespace error {
        inline constexpr int64_t kFileNotFound = 2;   ///< ERROR_FILE_NOT_FOUND
        inline constexpr int64_t kInvalidHandle = 6;  ///< ERROR_INVALID_HANDLE
        inline constexpr int64_t kHandleEof = 38;     ///< ERROR_HANDLE_EOF: a range outside the file
        inline constexpr int64_t kNotSupported = 50;  ///< ERROR_NOT_SUPPORTED: a ".bz" or ".MPQ" disk entry
    } // namespace error

    /// Where a found file lives.
    enum class FileOrigin : uint8_t {
        Chain,    ///< an archive or a patch folder of the chain
        Archive,  ///< an archive the client named (OpenEx on an explicit archive)
        Disk,     ///< a loose file of the game folder (flags & 3, absolute names, OldFindFile)
    };

    struct OpenedFile {
        FileToken token = 0;
        uint64_t size = 0;
        FileOrigin origin = FileOrigin::Chain;
    };

    /// How a file is stored, for a reader of its parts (ClientFiles::ReadRanges).
    struct FileLayout {
        uint64_t size = 0;
        FileOrigin origin = FileOrigin::Chain;
        /// As FileInfo::sectorBytes (FileSystem.hpp): inside an archive, a file is cut in sectors of this many bytes,
        /// inflated one by one, and a range costs the sectors it touches; 0 for a file stored as one unit, inflated whole
        /// once per ReadRanges call whatever its ranges; 1 for a loose file, read as asked.
        uint32_t sectorBytes = 0;
    };

    /// One archive of the chain, as the client asked for it, for the log and the checks.
    struct ChainArchive {
        ArchiveToken token = 0;
        std::string requested; ///< the path the client passed
        int32_t priority = 0;
        bool folder = false;
        bool prefetched = false; ///< opened ahead of the request
        uint32_t files = 0;
    };

    /// What a name the client did not find is (the journal of missing names). Built off the client's
    /// path (a few index lookups and disk probes), for the journal and the checks only.
    struct MissingDiagnosis {
        /// The lookup replayed the way Wow.exe's own Storm made it, without the merged index: every open source of
        /// the chain from the highest, an archive by the hash of the name as given (FindFileInOneArchive 0x0045F7D0,
        /// SearchHashTable 0x0042C7E0), a patch folder by a probe of the disk on "<folder>\<name>"
        /// (CheckFileExistsOnDisk 0x00454120); a deletion marker ends it. Absolute names and flags & 3 are left to
        /// FindFile (the same code serves both).
        bool stormFound = false;
        bool stormDeleted = false;
        std::string stormSource; ///< the source that answered, as the client asked for it
        /// FindFile finds the name now (it may have come since: an archive opened later).
        bool foundNow = false;
        /// Another form of the name that the chain or the disk holds, "<rule>: <path>", or empty. The rules, in order:
        /// trimmed, prefix, extension, companion (an optional file of a file that exists: "_s.blp" of a texture,
        /// ".anim" or ".skin" of a model, a split ADT, a WMO group...), same file name elsewhere, disk.
        std::string variant;
        /// "form" when the variant is the same file under another spelling (trimmed, prefix, extension, disk),
        /// "companion" when it is the file the name belongs to, "elsewhere" for the same file name in another folder
        /// (a hint only: often a probe whose fallback exists), "" for none.
        std::string variantKind;
    };

    class ClientFiles {
        public:
        /// Starts the service; with @p options.locale set, PrefetchChain(locale) at once.
        [[nodiscard]] static core::Result<std::unique_ptr<ClientFiles>> Start(const ClientFilesOptions& options, core::Logger log);

        /// Plans the chain of @p locale (ArchiveChain.hpp) and opens every planned archive on several threads,
        /// so that the client's requests find them open. Nothing is put in the chain: only the client's requests
        /// do. Once per service (later calls do nothing); returns the sources opened. Writes one line to the log.
        size_t PrefetchChain(std::string_view locale);

        /// SFile::SetDataPathAlternate 0x00421B50 then SFile::RebuildHash 0x00423D70: the client's second data path
        /// ("Data\frFR\", set in InitializeGlobal at 0x00406983, after the startup stage) changed; the loose files
        /// table is listed again at its next use, with it.
        void SetDataPath2(std::string_view dataPath2);

        /// SFile::RebuildHash 0x00423D70: the client made or removed a loose file (a saved variables file at a logout
        /// or an interface reload, AddOns.txt, the interface folders) and cleared its table; ours is listed again at
        /// its next use, so that the next lookup with flags & 3 sees the disk as it is now. Nothing is listed here: the
        /// listing is paid by that next lookup, once. The old table is freed by this call (some tens of milliseconds for
        /// a hundred thousand names), outside the lock. A lookup already running keeps the table it took.
        void RefreshLooseFiles();

        ~ClientFiles();
        ClientFiles(const ClientFiles&) = delete;
        ClientFiles& operator=(const ClientFiles&) = delete;

        // ---- Archives ------------------------------------------------------------------------------------

        /// SFile::OpenArchive: @p path as the client passes it (relative to its current directory, or
        /// absolute), a file archive or a folder named like one, put in the chain at @p priority. Fails with
        /// error::kFileNotFound when there is nothing there.
        [[nodiscard]] core::Result<ArchiveToken> OpenArchive(std::string_view path, int32_t priority, uint32_t flags);

        /// SFile::OpenPathAsArchive: the part of @p parent under @p prefix ("alternate"), at @p priority.
        [[nodiscard]] core::Result<ArchiveToken> OpenPathAsArchive(ArchiveToken parent, std::string_view prefix, int32_t priority,
                                                                   uint32_t flags);

        /// SFile::CloseArchive: out of the chain. Files open on it stay readable until closed.
        bool CloseArchive(ArchiveToken token);

        // ---- Files ---------------------------------------------------------------------------------------

        /// FindFile then open: @p archive 0 searches as the client does, otherwise that archive only.
        [[nodiscard]] core::Result<OpenedFile> Open(ArchiveToken archive, std::string_view name, uint32_t flags);

        /// FileExists / FileExistsEx: FindFile alone (a ".MPQ" or ".bz" disk entry counts as found).
        [[nodiscard]] bool Exists(std::string_view name, uint32_t flags);

        /// The paths of the chain under @p folder (any spelling: it is normalised), as the merged index names them:
        /// normalised, the highest source's, deletion markers left out. An archive's files without a name in its
        /// list are not there. For the engine's own reads (the game's shader files); any thread.
        [[nodiscard]] std::vector<std::string> List(std::string_view folder);

        // ---- The engine's own reads (the textures the host reads) ------------------------------------------

        /// How @p name is stored, found as Open(0, name, flags) finds it; nothing is read or kept open.
        [[nodiscard]] core::Result<FileLayout> Layout(std::string_view name, uint32_t flags = 0);

        /// Reads each range of @p name (found as Open(0, name, flags) finds it, with one lookup) into its buffer, all of
        /// them or none; returns the bytes read. Inside an archive the ranges share one open of the file: a texture's
        /// header then the mip levels a reader keeps cost the sectors they touch, and a file stored as one unit is
        /// inflated once. Every range must lie inside the file: error::kHandleEof otherwise, before anything is read;
        /// error::kFileNotFound for an absent name, 223 above the read limit. @p layout, when given, gets the file's
        /// layout. Any thread; nothing stays open.
        [[nodiscard]] core::Result<size_t> ReadRanges(std::string_view name, std::span<const FileRange> ranges, uint32_t flags = 0,
                                                      FileLayout* layout = nullptr);

        /// Where @p name is on disk when the chain finds it as a loose file (a file of a patch folder, or of the game
        /// folder), found as Open(0, name, flags) finds it; empty inside an archive or when absent. The
        /// engine's native programs read such a file from disk again when it changes (its size and time), since a
        /// patch folder's sizes are those of its scan. Any thread; nothing stays open.
        [[nodiscard]] std::filesystem::path LoosePath(std::string_view name, uint32_t flags = 0);

        // ---- The client's open files --------------------------------------------------------------------

        /// Reads [offset, offset + buffer.size()) of an open file; returns the bytes read (fewer at its end).
        [[nodiscard]] core::Result<size_t> Read(FileToken file, uint64_t offset, std::span<std::byte> buffer, ReadInfo* info = nullptr);

        /// Opens a loose file on disk ahead of its reads and reads its first @p bytes into the system cache: the
        /// first touch (antivirus, cold metadata, the drive) is paid here, on the caller's thread, instead of by the
        /// first read. Nothing for a file inside an archive (its archive is open already). Any thread.
        void Touch(FileToken file, uint32_t bytes, ReadInfo* info = nullptr);

        /// True when @p file has nothing left to open on disk (inside an archive, or its handle is open).
        [[nodiscard]] bool Touched(FileToken file);

        bool Close(FileToken file);

        /// Where a closed file's disk handle is let go: closing a handle costs too (the antivirus scans at close,
        /// about 0.14 ms the first time), so the caller may send it to another thread. The default releases at once.
        void SetReleaser(std::function<void(std::shared_ptr<void>)> releaser);

        /// What @p name, which the client did not find with @p flags, is (MissingDiagnosis). Any thread; the
        /// first call lists every file name of the chain once (for the "same file name elsewhere" rule).
        [[nodiscard]] MissingDiagnosis Diagnose(std::string_view name, uint32_t flags, bool variants = true);

        // ---- What the log and the checks need -----------------------------------------------------------

        /// The chain as the client built it, highest priority first.
        [[nodiscard]] std::vector<ChainArchive> Chain();

        /// The planned order (relative paths, highest first), to compare with Chain().
        [[nodiscard]] std::vector<std::string> PlannedChain() const;

        /// Archives and folders open now, files open now.
        [[nodiscard]] size_t OpenArchiveCount();
        [[nodiscard]] size_t OpenFileCount();

        private:
        struct State;
        explicit ClientFiles(std::unique_ptr<State> state) noexcept;
        std::unique_ptr<State> m_state;
    };

} // namespace wxl::host::assets
