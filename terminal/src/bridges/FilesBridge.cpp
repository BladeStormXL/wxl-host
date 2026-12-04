// The file bridge (FilesBridge.hpp): the client's archive and file calls served by the engine.

#include "bridges/FilesBridge.hpp"

#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/offsets/CVar.hpp>
#include <wxl/offsets/SFile.hpp>
#include <wxl/offsets/free/S.hpp>
#include <wxl/wxl.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

using namespace wxl;

namespace wxl::host::terminal::files
{
    namespace
    {
        using protocol::MessageId;
        using transport::CallReply;
        using transport::CallStatus;

        // ---- Tunables (estimated, to be measured with the periodic line) ----------------------------------------
        /// Bytes asked with every open: what fits in the slot's inline reply, so a tiny file comes whole in one
        /// round trip at no arena cost.
        constexpr uint32_t kOpenPrefetch = transport::kSlotPayload - sizeof(protocol::FileOpenReply);
        /// With OpenEx's "read it whole" flag (0x20000), the bytes asked at the open: most such files in one call.
        constexpr uint32_t kWholePrefetch = 16u << 20;
        /// The read-ahead window of a handle: a client that reads a table field by field (WowClientDB_*::Load,
        /// one SFileReadFile per field) makes one call per window, not one per field.
        constexpr uint32_t kWindowBytes = 256u << 10;
        /// A read at least this large goes straight into the caller's buffer (no window).
        constexpr uint32_t kDirectBytes = 64u << 10;
        /// The most one FileRead call asks: a 32 MiB arena must keep room for the other threads' calls.
        constexpr uint32_t kChunkBytes = 4u << 20;
        /// Call timeouts: a dead or stuck engine stops the game (no fallback).
        constexpr uint32_t kCallMs  = 30000;
        constexpr uint32_t kStartMs = 120000; ///< FilesStart opens the planned chain ahead (cold disk)

        /// wxl.json loads the terminal at the "startup" stage (entry of InitializeGlobal 0x004067F0): the
        /// bridge is attached before ClientServices::LoadCDKey 0x006B0190 (0x00406846), the client's first archive.
        constexpr bool     kAttachedAtStartup = true;
        constexpr uint32_t kOpenWhole       = 0x20000;                 ///< OpenEx: read the whole file at the open
        constexpr uint32_t kFileMagic       = 0x4648534D;              ///< 'MSHF' at +0x00 of our file handles
        constexpr uint32_t kArchiveMagic    = 0x4148534D;              ///< 'MSHA' at +0x00 of our archive handles
        constexpr int      kInnermost       = 0x40000000;              ///< hook priority: closest to the engine function
        constexpr uint32_t kErrorFileNotFound = 2;
        constexpr uint32_t kErrorHandleEof    = 38;

        TerminalLink*     g_link  = nullptr;
        FatalFn           g_fatal = nullptr;
        std::atomic<bool> g_stopped{ false }; ///< the link is stopping: the client is tearing down (Stop)

        /// Our file handle: the client's SFileImpl layout for its first 0x30 bytes (SFile2-Core.h:65 in wow_x64),
        /// as wxl-core's SyntheticFile keeps it, then ours.
#pragma pack(push, 4)
        struct BridgeFile
        {
            uint32_t type;        // +0x00 kFileMagic
            void*    stream;      // +0x04
            void*    archive;     // +0x08
            char*    name;        // +0x0C
            void*    actualName;  // +0x10
            uint32_t size;        // +0x14 (low 32 bits)
            uint8_t* data;        // +0x18 the window (or the whole file)
            uint32_t position;    // +0x1C
            void*    mpqFile;     // +0x20
            uint32_t unused24;
            uint32_t unused28;
            void*    lock28;      // +0x2C
            // ours
            uint32_t magic2;
            uint32_t token;       ///< the engine's open file; 0 when the whole file is in `data`
            uint64_t fullSize;
            uint64_t windowStart;
            uint32_t windowBytes;
            uint32_t windowCap;
            uint32_t memorySeek;  ///< opened whole: SetFilePointer from the end as SFILE_MEMORY does
            SRWLOCK  guard;
        };
#pragma pack(pop)
        static_assert(offsetof(BridgeFile, size) == 0x14 && offsetof(BridgeFile, data) == 0x18 && offsetof(BridgeFile, position) == 0x1C);
        static_assert(offsetof(BridgeFile, magic2) == 0x30);

        struct BridgeArchive
        {
            uint32_t magic;  ///< kArchiveMagic
            uint32_t token;
        };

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

        void SetLastError(uint32_t code)
        {
            reinterpret_cast<offsets::SErrSetLastErrorFn>(offsets::SErrSetLastError)(code);
        }

        // ---- Counters ----------------------------------------------------------------------------------------
        std::atomic<uint64_t> g_opens{ 0 }, g_missing{ 0 }, g_reads{ 0 }, g_windowReads{ 0 }, g_directReads{ 0 }, g_bytes{ 0 };
        std::atomic<uint64_t> g_calls{ 0 }, g_callMicros{ 0 };
        std::atomic<uint32_t> g_archivesAsked{ 0 }, g_archivesRefused{ 0 };

        uint64_t NowMicros()
        {
            LARGE_INTEGER counter, frequency;
            QueryPerformanceCounter(&counter);
            QueryPerformanceFrequency(&frequency);
            return static_cast<uint64_t>(counter.QuadPart * 1000000 / frequency.QuadPart);
        }

        /// A call with a fixed request and a variable tail; a failed transport stops the game.
        template <class Fixed, class OnReply>
        bool Call(MessageId kind, const Fixed& fixed, std::string_view tail, OnReply&& onReply, uint32_t timeoutMs = kCallMs)
        {
            uint8_t request[transport::kSlotPayload];
            if (sizeof(Fixed) + tail.size() > sizeof(request)) return false;
            if (g_stopped.load(std::memory_order_acquire))
            {
                // After the engine's normal stop, the client's teardown still closes its archives and files
                // (SFile__CloseAllArchives 0x00404AD0): nothing to ask; an open finds nothing.
                // Assumed: no read comes after it.
                static std::atomic<bool> once{ false };
                if (!once.exchange(true)) Log::Info("files: a file call after the engine stopped (message {}): answered empty", static_cast<unsigned>(kind));
                return false;
            }
            std::memcpy(request, &fixed, sizeof(Fixed));
            if (!tail.empty()) std::memcpy(request + sizeof(Fixed), tail.data(), tail.size());
            const uint64_t     started = NowMicros();
            const CallStatus   status  = g_link->Call(static_cast<uint32_t>(kind), request, static_cast<uint32_t>(sizeof(Fixed) + tail.size()),
                                                      static_cast<OnReply&&>(onReply), timeoutMs);
            g_calls.fetch_add(1, std::memory_order_relaxed);
            g_callMicros.fetch_add(NowMicros() - started, std::memory_order_relaxed);
            if (status != CallStatus::Ok)
            {
                char reason[160];
                std::snprintf(reason, sizeof reason, "the engine did not answer a file call (message %u, status %u)", static_cast<unsigned>(kind),
                              static_cast<unsigned>(status));
                g_fatal(reason);
            }
            return true;
        }

        /// The reply header, then its data (inline after the header, or in the arena).
        template <class Header>
        bool ReadReply(const CallReply& reply, Header& header, const uint8_t*& data)
        {
            if (reply.inlineSize < sizeof(Header)) return false;
            std::memcpy(&header, reply.inlineData, sizeof(Header));
            data = reply.data ? reply.data : reply.inlineData + sizeof(Header);
            return true;
        }

        // ---- Names not found -------------------------------------------------------------------
        /// Files.MissingNames: each name the engine did not find is posted to it (FileMissing), with the client's
        /// function asked and the first return addresses of the stack outside this module and WarcraftXL.dll.
        std::atomic<bool>     g_reportMissing{ true };
        std::atomic<uint64_t> g_missingPosted{ 0 }, g_missingDropped{ 0 };
        HMODULE               g_self = nullptr, g_core = nullptr;

        enum Entry : uint32_t
        {
            kEntryOpenEx      = 1,  ///< SFile::OpenEx 0x00424B50
            kEntryLoadFileEx  = 2,  ///< SFileLoadFileEx 0x00421FF0
            kEntryExists      = 3,  ///< SFile::FileExists 0x00424E50
            kEntryExistsEx    = 4,  ///< SFile::FileExistsEx 0x00424B10
            kEntryLocalAmount = 5,  ///< SFile::FileGetIsLocalAmount 0x004217E0
            kEntryInArchives  = 6,  ///< SFile::FileExistsInArchives 0x00421FC0
        };

        /// Files.ExistsInArchives: SFile::FileExistsInArchives through the engine.
        std::atomic<bool> g_existsInArchives{ true };
        constexpr uint32_t kChainOnly = 0x40000000u; ///< ClientFiles lookup::kChainOnly

        /// Off the client's path, for a name not found only: a walk of the frame chain (RtlCaptureStackBackTrace) and
        /// a fire-and-forget message, no round trip.
        __declspec(noinline) void ReportMissing(uint32_t entry, uint32_t flags, uint32_t archive, const char* name)
        {
            if (!g_reportMissing.load(std::memory_order_relaxed) || !name || g_stopped.load(std::memory_order_acquire)) return;
            void*        frames[32];
            const USHORT count      = RtlCaptureStackBackTrace(1, 32, frames, nullptr);
            uint32_t     callers[2] = { 0, 0 };
            int          found      = 0;
            for (USHORT i = 0; i < count && found < 2; ++i)
            {
                MEMORY_BASIC_INFORMATION info{};
                if (!VirtualQuery(frames[i], &info, sizeof(info))) continue;
                const auto module = static_cast<HMODULE>(info.AllocationBase);
                if (module == g_self || (g_core && module == g_core)) continue;
                callers[found++] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(frames[i]));
            }
            const std::string_view text = std::string_view(name).substr(0, 1024);
            uint8_t                buffer[sizeof(protocol::FileMissing) + 1024];
            protocol::FileMissing  missing{ entry, flags, archive, callers[0], callers[1], static_cast<uint32_t>(text.size()) };
            std::memcpy(buffer, &missing, sizeof(missing));
            std::memcpy(buffer + sizeof(missing), text.data(), text.size());
            if (g_link->Post(static_cast<uint16_t>(MessageId::FileMissing), buffer, static_cast<uint32_t>(sizeof(missing) + text.size())))
                g_missingPosted.fetch_add(1, std::memory_order_relaxed);
            else
                g_missingDropped.fetch_add(1, std::memory_order_relaxed);
        }

        // ---- Start -------------------------------------------------------------------------------------------
        std::once_flag g_startOnce;

        std::string_view ClientString(uintptr_t address) { return std::string_view(reinterpret_cast<const char*>(address)); }

        std::string LocaleCVar()
        {
            const auto lookup = reinterpret_cast<offsets::CVar::LookupFn>(offsets::CVar::Lookup);
            const auto* cvar  = static_cast<const uint8_t*>(lookup("locale"));
            if (!cvar) return {};
            const char* value = *reinterpret_cast<const char* const*>(cvar + 0x28); // m_stringValue (InitializeGlobal 0x004068D5)
            return value ? std::string(value) : std::string();
        }

        /// FilesStart: the client's base path (SFile::m_basePath 0x00B32360), data paths (s_dataPath 0x00B32258,
        /// s_dataPath2 0x00B32150) and, once it exists, its locale.
        void SendStart(const std::string& locale)
        {
            const std::string_view base = ClientString(offsets::SFile::m_basePath), data = ClientString(0x00B32258),
                                   data2 = ClientString(0x00B32150);
            protocol::FilesStart start{ static_cast<uint32_t>(base.size()), static_cast<uint32_t>(data.size()),
                                        static_cast<uint32_t>(data2.size()), static_cast<uint32_t>(locale.size()) };
            std::string tail;
            tail.append(base).append(data).append(data2).append(locale);
            protocol::FilesStartReply answer{};
            Call(MessageId::FilesStart, start, tail, [&](const CallReply& r) {
                if (r.inlineSize >= sizeof(answer)) std::memcpy(&answer, r.inlineData, sizeof(answer));
            }, kStartMs);
            if (answer.error) g_fatal("the engine's file service did not start (see Logs\\wxl-host.log)");
            if (locale.empty())
                Log::Info("files: engine file service started at the client's first file call (base path '{}', data path '{}'); the "
                          "locale and the second data path follow at OpenArchives",
                          base, data);
            else
                Log::Info("files: locale '{}', data path 2 '{}': {} archives planned and opened ahead by the engine", locale, data2,
                          answer.archives);
        }

        void EnsureStarted()
        {
            std::call_once(g_startOnce, [] { SendStart({}); });
        }

        // ---- Reads -------------------------------------------------------------------------------------------
        /// Reads [offset, offset + count) of an open engine file into `destination`; returns the bytes read.
        uint32_t Fetch(uint32_t token, uint64_t offset, uint8_t* destination, uint32_t count)
        {
            uint32_t done = 0;
            while (done < count)
            {
                const uint32_t        ask = std::min(count - done, kChunkBytes);
                protocol::FileRead    read{ token, ask, offset + done };
                protocol::FileReadReply header{};
                Call(MessageId::FileRead, read, {}, [&](const CallReply& r) {
                    const uint8_t* data = nullptr;
                    if (!ReadReply(r, header, data)) return;
                    const uint32_t n = std::min(header.bytes, ask);
                    if (n) std::memcpy(destination + done, data, n);
                    header.bytes = n;
                });
                if (header.error || header.bytes == 0) break;
                done += header.bytes;
                if (header.bytes < ask) break;
            }
            return done;
        }

        /// Copies what the window holds at the position; refills it or reads straight for the rest.
        uint32_t ReadAt(BridgeFile& file, uint8_t* destination, uint32_t count)
        {
            uint32_t done = 0;
            while (done < count)
            {
                const uint64_t position = file.position;
                if (position >= file.windowStart && position < file.windowStart + file.windowBytes)
                {
                    const uint32_t at = static_cast<uint32_t>(position - file.windowStart);
                    const uint32_t n  = std::min(count - done, file.windowBytes - at);
                    std::memcpy(destination + done, file.data + at, n);
                    file.position += n;
                    done += n;
                    g_windowReads.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                if (file.token == 0 || position >= file.fullSize) break; // whole file in memory, or the end
                const uint32_t left = count - done;
                if (left >= kDirectBytes)
                {
                    const uint32_t n = Fetch(file.token, position, destination + done, left);
                    file.position += n;
                    done += n;
                    g_directReads.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                if (file.windowCap < kWindowBytes)
                {
                    std::free(file.data);
                    file.data      = static_cast<uint8_t*>(std::malloc(kWindowBytes));
                    file.windowCap = file.data ? kWindowBytes : 0;
                    if (!file.data) g_fatal("out of memory for a file window");
                }
                const uint32_t want = static_cast<uint32_t>(std::min<uint64_t>(kWindowBytes, file.fullSize - position));
                file.windowStart    = position;
                file.windowBytes    = Fetch(file.token, position, file.data, want);
                if (file.windowBytes == 0) break;
            }
            return done;
        }

        void CloseEngineFile(uint32_t token)
        {
            if (!token) return;
            protocol::FileClose close{ token, 0 };
            Call(MessageId::FileClose, close, {}, [](const CallReply&) {});
        }

        void FreeFile(BridgeFile* file)
        {
            CloseEngineFile(file->token);
            std::free(file->data);
            std::free(file->name);
            file->type = file->magic2 = 0;
            delete file;
        }

        /// OpenEx through the engine: `archive` is an engine token or 0. Null when the file is absent (the error is set).
        BridgeFile* OpenThroughEngine(uint32_t archive, const char* name, uint32_t flags, uint32_t& origin, uint32_t entry)
        {
            EnsureStarted();
            g_opens.fetch_add(1, std::memory_order_relaxed);
            // The client adds s_directAccess (0x00AB7B80) to the flags in FindFile; s_useOldFindFile (0x00B32040) sends
            // every lookup through OldFindFile.
            uint32_t lookup = flags | *reinterpret_cast<const uint32_t*>(0x00AB7B80);
            if (*reinterpret_cast<const uint32_t*>(0x00B32040)) lookup |= 0x80000000u;
            const std::string_view text(name);
            const uint32_t         prefetch = (flags & kOpenWhole) ? kWholePrefetch : kOpenPrefetch;
            protocol::FileOpen     open{ archive, lookup, static_cast<uint32_t>(text.size()), prefetch };
            protocol::FileOpenReply header{};
            BridgeFile*            file = nullptr;
            const bool sent = Call(MessageId::FileOpen, open, text, [&](const CallReply& r) {
                const uint8_t* data = nullptr;
                if (!ReadReply(r, header, data) || header.error) return;
                file           = new BridgeFile{};
                file->type     = kFileMagic;
                file->magic2   = kFileMagic;
                file->token    = header.file;
                file->fullSize = header.size;
                file->size     = static_cast<uint32_t>(header.size);
                file->name     = _strdup(name);
                InitializeSRWLock(&file->guard);
                const uint32_t n   = static_cast<uint32_t>(std::min<uint64_t>(header.dataBytes, header.size));
                const uint32_t cap = header.file == 0 ? static_cast<uint32_t>(header.size) : n;
                if (cap)
                {
                    file->data      = static_cast<uint8_t*>(std::malloc(cap));
                    file->windowCap = file->data ? cap : 0;
                    if (file->data && n) std::memcpy(file->data, data, n);
                    file->windowBytes = file->data ? n : 0;
                }
            });
            if (!sent || !file)
            {
                g_missing.fetch_add(1, std::memory_order_relaxed);
                if (sent) ReportMissing(entry, lookup, archive, name);
                SetLastError(header.error ? header.error : kErrorFileNotFound);
                return nullptr;
            }
            origin = header.origin;
            if ((flags & kOpenWhole) && file->token != 0)
            {
                // OpenEx 0x20000: the client reads the file whole at the open and serves it from memory.
                uint8_t* whole = static_cast<uint8_t*>(std::malloc(file->size ? file->size : 1));
                if (!whole) g_fatal("out of memory for a whole file");
                if (file->windowBytes) std::memcpy(whole, file->data, file->windowBytes);
                const uint32_t rest = Fetch(file->token, file->windowBytes, whole + file->windowBytes, file->size - file->windowBytes);
                std::free(file->data);
                file->data        = whole;
                file->windowCap   = file->size;
                file->windowBytes = file->windowBytes + rest;
                CloseEngineFile(file->token);
                file->token = 0;
            }
            file->memorySeek = (flags & kOpenWhole) ? 1 : 0;
            return file;
        }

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

        protocol::FileExistsReply Exists(const char* name, uint32_t flags, uint32_t entry)
        {
            EnsureStarted();
            protocol::FileExistsReply answer{};
            if (!name) return answer;
            uint32_t lookup = flags | *reinterpret_cast<const uint32_t*>(0x00AB7B80);
            if (*reinterpret_cast<const uint32_t*>(0x00B32040)) lookup |= 0x80000000u;
            if (entry == kEntryInArchives) lookup = kChainOnly; // Mopaq::SFileFileExists(0, name, 0): no s_directAccess
            const std::string_view text(name);
            protocol::FileExists ask{ lookup, static_cast<uint32_t>(text.size()) };
            const bool sent = Call(MessageId::FileExists, ask, text, [&](const CallReply& r) {
                if (r.inlineSize >= sizeof(answer)) std::memcpy(&answer, r.inlineData, sizeof(answer));
            });
            if (sent && !answer.found) ReportMissing(entry, lookup, 0, name);
            return answer;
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

        int32_t OpenArchiveThroughEngine(uint32_t parent, const char* path, int32_t priority, uint32_t flags, void** result)
        {
            EnsureStarted();
            if (result) *result = nullptr;
            if (!path) return 0;
            const std::string_view text(path);
            protocol::ArchiveOpen      open{ priority, flags, parent, static_cast<uint32_t>(text.size()) };
            protocol::ArchiveOpenReply answer{};
            Call(MessageId::ArchiveOpen, open, text, [&](const CallReply& r) {
                if (r.inlineSize >= sizeof(answer)) std::memcpy(&answer, r.inlineData, sizeof(answer));
            });
            g_archivesAsked.fetch_add(1, std::memory_order_relaxed);
            if (!answer.token)
            {
                g_archivesRefused.fetch_add(1, std::memory_order_relaxed);
                Log::Info("files: archive '{}' priority {} -> refused (error {})", text, priority, answer.error);
                SetLastError(answer.error ? answer.error : kErrorFileNotFound);
                return 0;
            }
            Log::Info("files: archive '{}' priority {} -> engine token {}", text, priority, answer.token);
            if (result) *result = new BridgeArchive{ kArchiveMagic, answer.token };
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
        Log::Info("files: {} detours on the client's file layer{}; SFile::FileExistsInArchives 0x00421FC0 (loading screens) answered by "
                  "{} (Files.ExistsInArchives)",
                  18, ok ? "" : " (some did not attach)",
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
