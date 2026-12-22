// The file bridge (FilesBridge.hpp): the client's archive and file calls served by the engine. Here the detours on the
// client's file layer, their installation and the periodic line; the requests to the engine are in FilesBridgeCalls.cpp,
// the tunables, the handles' layout and the shared state in FilesBridgeInternal.hpp.

#include "bridges/FilesBridge.hpp"
#include "bridges/FilesBridgeInternal.hpp"

#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/offsets/SFile.hpp>
#include <wxl/offsets/free/S.hpp>
#include <wxl/wxl.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using namespace wxl;

namespace wxl::host::terminal::files
{
    using namespace detail;

    namespace
    {
        bool IsOurs(const void* handle)
        {
            const auto* file = static_cast<const BridgeFile*>(handle);
            return file && file->type == kFileMagic && file->magic2 == kFileMagic;
        }

        BridgeArchive* OurArchive(void* handle)
        {
            auto* archive = static_cast<BridgeArchive*>(handle);
            return archive && archive->magic == kArchiveMagic ? archive : nullptr;
        }

        /// Files.ExistsInArchives: SFile::FileExistsInArchives through the engine.
        std::atomic<bool> g_existsInArchives{ true };

        // ---- Detours -----------------------------------------------------------------------------------------
        Hook<offsets::SFile::OpenExFn>          g_openEx;
        Hook<offsets::SFileGetFileSizeFn>       g_size;
        Hook<offsets::SFileReadFileFn>          g_read;
        Hook<offsets::SFile::SetFilePointerFn>  g_seek;
        Hook<offsets::SFileCloseFileFn>         g_close;
        Hook<int32_t(__stdcall*)(const char*)>                      g_exists;
        Hook<int32_t(__stdcall*)(const char*, uint32_t)>            g_existsEx;
        Hook<int32_t(__stdcall*)(void*, int32_t)>                   g_isLocal;
        Hook<int32_t(__stdcall*)(const char*, int64_t*, int64_t*)>  g_localAmount;
        Hook<offsets::SFile::OpenArchiveFn>                         g_openArchive;
        Hook<offsets::SFile::OpenArchiveFn>                         g_openArchive2;
        Hook<int32_t(__stdcall*)(void*, const char*, int32_t, uint32_t, void**)> g_openPath;
        Hook<offsets::SFile::CloseArchiveFn>                        g_closeArchive;
        Hook<offsets::SFile::CloseArchiveFn>                        g_closeArchive2;
        Hook<int32_t(__stdcall*)(void*, const char*, void**, uint32_t*, uint32_t, uint32_t, void*)> g_loadFileEx;
        Hook<int32_t(__cdecl*)(const char*, int32_t, uint32_t, void**)> g_mopaqOpenArchive;
        Hook<void(__cdecl*)()>                                      g_openArchives;

        int32_t __stdcall OpenExDetour(void* archive, const char* name, uint32_t flags, void** result)
        {
            if (result) *result = nullptr;
            uint32_t token = 0;
            if (archive)
            {
                BridgeArchive* ours = OurArchive(archive);
                if (!ours) g_fatal("OpenEx on an archive handle the engine did not give");
                token = ours->token;
            }
            if (!name) return 0;
            uint32_t    origin = 0;
            BridgeFile* file   = OpenThroughEngine(token, name, flags, origin, kEntryOpenEx);
            if (!file) return 0;
            if (result) *result = file;
            else FreeFile(file);
            return origin == 2 ? 2 : 1; // OpenEx: 2 for a loose file of the disk (SFILE_PLAIN), 1 for an archive's
        }

        uint32_t __stdcall SizeDetour(void* handle, uint32_t* high)
        {
            if (!IsOurs(handle)) return g_size(handle, high);
            const auto* file = static_cast<const BridgeFile*>(handle);
            if (high) *high = static_cast<uint32_t>(file->fullSize >> 32);
            return static_cast<uint32_t>(file->fullSize);
        }

        int32_t __stdcall ReadDetour(void* handle, void* buffer, uint32_t count, uint32_t* read, void* overlapped, uint32_t flags)
        {
            if (!IsOurs(handle)) return g_read(handle, buffer, count, read, overlapped, flags);
            if (overlapped) return 0; // SFileReadFile 0x00422530 refuses overlapped reads
            if (count == 0)
            {
                if (read) *read = 0;
                return 1;
            }
            auto& file = *static_cast<BridgeFile*>(handle);
            AcquireSRWLockExclusive(&file.guard);
            const uint64_t left = file.position >= file.fullSize ? 0 : file.fullSize - file.position;
            const uint32_t want = static_cast<uint32_t>(std::min<uint64_t>(count, left));
            const uint32_t n    = want ? ReadAt(file, static_cast<uint8_t*>(buffer), want) : 0;
            ReleaseSRWLockExclusive(&file.guard);
            g_reads.fetch_add(1, std::memory_order_relaxed);
            g_bytes.fetch_add(n, std::memory_order_relaxed);
            if (read) *read = n;
            if (n != count)
            {
                SetLastError(kErrorHandleEof);
                return 0;
            }
            return 1;
        }

        uint32_t __stdcall SeekDetour(void* handle, int32_t distance, uint32_t* high, uint32_t method)
        {
            if (!IsOurs(handle)) return g_seek(handle, distance, high, method);
            auto& file = *static_cast<BridgeFile*>(handle);
            AcquireSRWLockExclusive(&file.guard);
            // SFile::SetFilePointer 0x00421BB0: SFILE_MEMORY counts from the end backwards; Mopaq's
            // SFileSetFilePointer 0x00426EB0 forwards, clamped at 0.
            const int64_t size = static_cast<int64_t>(file.fullSize);
            int64_t       to   = file.position;
            if (method == 0) to = static_cast<uint32_t>(distance);
            else if (method == 1) to = (distance >= 0 || file.position >= static_cast<uint32_t>(-distance)) ? int64_t(file.position) + distance : 0;
            else if (method == 2) to = file.memorySeek ? size - distance : ((distance >= 0 || size >= -int64_t(distance)) ? size + distance : 0);
            file.position = static_cast<uint32_t>(to);
            const uint32_t at = file.position;
            ReleaseSRWLockExclusive(&file.guard);
            return at;
        }

        int32_t __stdcall CloseDetour(void* handle)
        {
            if (!IsOurs(handle)) return g_close(handle);
            FreeFile(static_cast<BridgeFile*>(handle));
            return 1;
        }

        int32_t __stdcall ExistsDetour(const char* name) { return Exists(name, 0, kEntryExists).found ? 1 : 0; }
        int32_t __stdcall ExistsExDetour(const char* name, uint32_t flags) { return Exists(name, flags, kEntryExistsEx).found ? 1 : 0; }

        Hook<int32_t(__stdcall*)(const char*)> g_inArchives;

        /// SFile::FileExistsInArchives 0x00421FC0 (wow_x64 SFile2-Core.cpp:619): Mopaq::SFileFileExists 0x00460EA0 on the
        /// whole chain, flags 0, and the last error set to 2 when the file is there (sic). Its one caller is
        /// LoadSimpleBackgroundTexture 0x00409ED0, the loading screen of a map (Map.LoadingScreenID ->
        /// LoadingScreens.FileName, its "Wide" form first): Wow.exe's own Mopaq holds no archive, so its answer is
        /// always "absent" and the client falls back to Interface\Glues\loading.
        int32_t __stdcall InArchivesDetour(const char* name)
        {
            const bool engine = g_existsInArchives.load(std::memory_order_relaxed);
            const int32_t found = engine ? (Exists(name, 0, kEntryInArchives).found ? 1 : 0) : g_inArchives(name);
            if (found && engine) SetLastError(2);
            Log::Info("files: SFile::FileExistsInArchives('{}') -> {} ({})", name ? name : "", found ? "found" : "absent",
                      engine ? "the engine's chain" : "Wow.exe's own Mopaq, empty (Files.ExistsInArchives off)");
            return found;
        }

        using ListCallbackFn = int32_t(__cdecl*)(const char* name, void* param);
        Hook<int32_t(__stdcall*)(void*, ListCallbackFn, void*)> g_list;

        /// SFile::List 0x00424FA0 (SFile2-Core.cpp:1184): reads the archive's "(listfile)" and hands each name, the .md5
        /// ones left out, to the callback until it answers 0. The client's function first checks the type at +0x00 of
        /// the handle (0 Mopaq, 1 zip), where our handles hold their magic: it listed nothing. InitializeAddOns
        /// 0x005F8F50 then found no addon in the archives (ListInterfaceArchive 0x00404A80, the patch archives and the
        /// locale one, where the Blizzard_*.toc are), only the folders of Interface\AddOns on disk; without that folder
        /// the client had no addon at all, GetAddOnInfoRequest 0x005F5440 wrote no addon block in CMSG_AUTH_SESSION and
        /// the server refused it as malformed. The same loop here, the name list opened and read through the client's
        /// own entry points (so through this bridge and the engine, scoped to that archive).
        int32_t __stdcall ListDetour(void* archive, ListCallbackFn callback, void* param)
        {
            if (!OurArchive(archive)) return g_list(archive, callback, param);
            if (!callback) return 0;
            void* file = nullptr;
            if (!reinterpret_cast<offsets::SFile::OpenExFn>(offsets::SFile::OpenEx)(archive, "(listfile)", 0, &file) || !file) return 0;
            const uint32_t size = reinterpret_cast<offsets::SFileGetFileSizeFn>(offsets::SFileGetFileSize)(file, nullptr);
            std::string    text(size, '\0');
            uint32_t       read = 0;
            const bool     ok   = size == 0 ||
                            reinterpret_cast<offsets::SFileReadFileFn>(offsets::SFileReadFile)(file, text.data(), size, &read, nullptr, 0);
            reinterpret_cast<offsets::SFileCloseFileFn>(offsets::SFileCloseFile)(file);
            if (!ok) return 0;
            text.resize(read);

            char   name[512];
            size_t length = 0;
            // A name ends at a line break; the last one also at the end of the list. False when the callback stops.
            const auto hand = [&]() {
                if (length == 0) return true;
                name[length] = '\0';
                length       = 0;
                const char* dot = std::strrchr(name, '.');
                if (dot && _stricmp(dot, ".md5") == 0) return true;
                return callback(name, param) != 0;
            };
            for (const char c : text)
            {
                if (c == '\r' || c == '\n')
                {
                    if (!hand()) return 1;
                }
                else if (length < sizeof name - 1)
                {
                    name[length++] = c;
                }
            }
            hand();
            return 1;
        }

        int32_t __stdcall IsLocalDetour(void* handle, int32_t flags)
        {
            if (!IsOurs(handle)) return g_isLocal(handle, flags);
            return 1; // every byte is on this machine
        }

        int32_t __stdcall LocalAmountDetour(const char* name, int64_t* local, int64_t* total)
        {
            const protocol::FileExistsReply answer = Exists(name, 0, kEntryLocalAmount);
            if (!answer.found || !answer.opens) return 0;
            if (local) *local = static_cast<int64_t>(answer.size);
            if (total) *total = static_cast<int64_t>(answer.size);
            return 1;
        }

        int32_t __stdcall OpenArchiveDetour(const char* path, int32_t priority, uint32_t flags, void** result)
        {
            return OpenArchiveThroughEngine(0, path, priority, flags, result);
        }

        int32_t __stdcall OpenPathDetour(void* parent, const char* path, int32_t priority, uint32_t flags, void** result)
        {
            BridgeArchive* ours = OurArchive(parent);
            if (!ours) g_fatal("OpenPathAsArchive on an archive handle the engine did not give");
            return OpenArchiveThroughEngine(ours->token, path, priority, flags, result);
        }

        int32_t __stdcall CloseArchiveDetour(void* archive)
        {
            BridgeArchive* ours = OurArchive(archive);
            if (!ours) return archive ? 0 : 1;
            protocol::ArchiveClose close{ ours->token, 0 };
            Call(MessageId::ArchiveClose, close, {}, [](const CallReply&) {});
            ours->magic = 0;
            delete ours;
            return 1;
        }

        /// SFileLoadFileEx 0x00421FF0: the client reads through Mopaq directly; here through the engine, in a block
        /// of SMemAlloc that SFileUnloadFile 0x00422090 frees (SMemFree, Mopaq SFileUnloadFile 0x0042BF00).
        int32_t __stdcall LoadFileExDetour(void* archive, const char* name, void** data, uint32_t* size, uint32_t extra, uint32_t flags,
                                           void*)
        {
            uint32_t token = 0;
            if (archive)
            {
                BridgeArchive* ours = OurArchive(archive);
                if (!ours) g_fatal("SFileLoadFileEx on an archive handle the engine did not give");
                token = ours->token;
            }
            uint32_t    origin = 0;
            BridgeFile* file   = name ? OpenThroughEngine(token, name, flags | kOpenWhole, origin, kEntryLoadFileEx) : nullptr;
            if (!file) return 0;
            const auto alloc = reinterpret_cast<offsets::SMemAllocFn>(offsets::SMemAlloc);
            auto*      block = static_cast<uint8_t*>(alloc(file->size + extra, __FILE__, __LINE__, 0));
            std::memcpy(block, file->data, file->windowBytes);
            if (extra) std::memset(block + file->size, 0, extra);
            if (data) *data = block;
            if (size) *size = file->size;
            FreeFile(file);
            return 1;
        }

        /// Blizzard::Mopaq::SFileOpenArchive 0x0045C480: every archive open of the client ends here. Reached, a path
        /// was missed by the bridge: the game stops with a report rather than let Wow.exe open an archive itself.
        int32_t __cdecl MopaqOpenArchiveGuard(const char* path, int32_t, uint32_t, void** result)
        {
            if (result) *result = nullptr;
            char reason[400];
            std::snprintf(reason, sizeof reason, "Wow.exe tried to open an archive itself (%s): a path the file bridge does not cover",
                          path ? path : "?");
            g_fatal(reason);
            return 0;
        }

        /// InitializeWowConfig 0x00405DD0 (hook point "OpenArchives"): the locale CVar exists now; the engine opens the
        /// planned chain ahead, the client asks for its archives, then the report.
        void __cdecl OpenArchivesDetour()
        {
            EnsureStarted();
            SendStart(LocaleCVar());
            g_openArchives();
            const uint32_t asked = g_archivesAsked.load(), refused = g_archivesRefused.load();
            protocol::FilesReport report{ asked, refused, 0, 0 };
            Call(MessageId::FilesReport, report, {}, [](const CallReply&) {});
            Log::Info("files: OpenArchives done: {} archives asked through the engine, {} refused; {}", asked, refused,
                      kAttachedAtStartup ? "Wow.exe opened no archive itself since the start (the bridge attached at the startup "
                                           "stage, the guard on 0x0045C480 never fired)"
                                         : "since the bridge attached, Wow.exe opened none itself; LoadCDKey ran before it "
                                           "(load stage before-archives)");
        }

        Hook<void(__cdecl*)()> g_rebuildHash;

        /// SFile::RebuildHash 0x00423D70: the client empties its table of loose files, built again at its next lookup
        /// with flags & 3. It calls it after it made or removed such a file itself: InitializeGlobal 0x004067F0 (the
        /// second data path), CGGameUI::SaveSavedVariables 0x00527130 and UnloadAddOns 0x005F5620 (a saved variables
        /// file made or deleted, at a logout or an interface reload), SaveAddOnEnableState 0x005F76A0 (a new AddOns.txt),
        /// DeleteInterfaceFiles 0x005F4D90. The lookups are answered by the engine from a table of its own: it is told,
        /// in a call, so that the client's next lookup finds the table already replaced. A few times per session, on
        /// the client's main thread; the engine lists the folders at that next lookup, not here.
        void __cdecl RebuildHashDetour()
        {
            g_rebuildHash();
            RefreshLooseFiles();
        }

        template <class H, class D>
        bool AttachAt(H& hook, const char* label, uintptr_t address, D detour)
        {
            if (hook.Attach(label, address, detour, kInnermost)) return true;
            Log::Error("files: the detour of {} (0x{:08X}) did not attach", label, address);
            return false;
        }
    }

    void SetReportMissing(bool on) { g_reportMissing.store(on, std::memory_order_relaxed); }

    void SetExistsInArchives(bool on) { g_existsInArchives.store(on, std::memory_order_relaxed); }

    bool Install(TerminalLink& link, FatalFn fatal)
    {
        g_link  = &link;
        g_fatal = fatal;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ReportMissing), &g_self);
        g_core = GetModuleHandleW(L"WarcraftXL.dll");
        Log::Info("files: names the engine does not find {} (Files.MissingNames: Logs\\wxl-host.missing.tsv)",
                  g_reportMissing.load() ? "posted to its journal with their callers" : "only counted");
        bool ok = true;
        ok &= AttachAt(g_openEx, "SFile::OpenEx", offsets::SFile::OpenEx, &OpenExDetour);
        ok &= AttachAt(g_size, "SFileGetFileSize", offsets::SFileGetFileSize, &SizeDetour);
        ok &= AttachAt(g_read, "SFileReadFile", offsets::SFileReadFile, &ReadDetour);
        ok &= AttachAt(g_seek, "SFile::SetFilePointer", offsets::SFile::SetFilePointer, &SeekDetour);
        ok &= AttachAt(g_close, "SFileCloseFile", offsets::SFileCloseFile, &CloseDetour);
        ok &= AttachAt(g_exists, "SFile::FileExists", offsets::SFile::FileExists, &ExistsDetour);
        ok &= AttachAt(g_existsEx, "SFile::FileExistsEx", offsets::SFile::FileExistsEx, &ExistsExDetour);
        ok &= AttachAt(g_inArchives, "SFile::FileExistsInArchives", 0x00421FC0, &InArchivesDetour);
        ok &= AttachAt(g_list, "SFile::List", offsets::SFile::List, &ListDetour);
        ok &= AttachAt(g_isLocal, "SFile::FileIsLocal", offsets::SFile::FileIsLocal_4217C0, &IsLocalDetour);
        ok &= AttachAt(g_localAmount, "SFile::FileGetIsLocalAmount", offsets::SFile::FileGetIsLocalAmount, &LocalAmountDetour);
        ok &= AttachAt(g_openArchive, "SFile::OpenArchive", offsets::SFile::OpenArchive, &OpenArchiveDetour);
        ok &= AttachAt(g_openArchive2, "SFileOpenArchive", offsets::SFileOpenArchive, &OpenArchiveDetour);
        ok &= AttachAt(g_openPath, "SFile::OpenPathAsArchive", offsets::SFile::OpenPathAsArchive, &OpenPathDetour);
        ok &= AttachAt(g_closeArchive, "SFile::CloseArchive", offsets::SFile::CloseArchive, &CloseArchiveDetour);
        ok &= AttachAt(g_closeArchive2, "SFileCloseArchive", offsets::SFileCloseArchive, &CloseArchiveDetour);
        ok &= AttachAt(g_loadFileEx, "SFileLoadFileEx", offsets::SFileLoadFileEx, &LoadFileExDetour);
        ok &= AttachAt(g_mopaqOpenArchive, "Blizzard::Mopaq::SFileOpenArchive", 0x0045C480, &MopaqOpenArchiveGuard);
        ok &= AttachAt(g_openArchives, "OpenArchives", 0x00405DD0, &OpenArchivesDetour);
        ok &= AttachAt(g_rebuildHash, "SFile::RebuildHash", offsets::SFile::RebuildHash, &RebuildHashDetour);
        Log::Info("files: {} detours on the client's file layer{}; SFile::FileExistsInArchives 0x00421FC0 (loading screens) answered by "
                  "{} (Files.ExistsInArchives)",
                  20, ok ? "" : " (some did not attach)",
                  g_existsInArchives.load() ? "the engine's chain" : "Wow.exe's own Mopaq, empty: always absent, as before");
        return ok;
    }

    void Stopping() { g_stopped.store(true, std::memory_order_release); }

    void Tick()
    {
        static uint64_t last = 0;
        const uint64_t  now  = GetTickCount64();
        if (last == 0) last = now;
        if (now - last < 10000) return;
        last = now;
        const auto take = [](std::atomic<uint64_t>& a) { return a.exchange(0, std::memory_order_relaxed); };
        const uint64_t opens = take(g_opens), missing = take(g_missing), reads = take(g_reads), window = take(g_windowReads),
                       direct = take(g_directReads), bytes = take(g_bytes), calls = take(g_calls), micros = take(g_callMicros),
                       posted = take(g_missingPosted), dropped = take(g_missingDropped);
        if (opens + reads + calls == 0) return;
        Log::Info("files (periodic, 10 s): opens {} (missing {}), reads {} ({} from the window, {} direct) {:.1f} MiB, calls {} in {:.1f} ms; "
                  "names not found posted {} (dropped {})",
                  opens, missing, reads, window, direct, static_cast<double>(bytes) / (1024.0 * 1024.0), calls,
                  static_cast<double>(micros) / 1000.0, posted, dropped);
    }
}
