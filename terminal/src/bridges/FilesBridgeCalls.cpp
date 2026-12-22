// The requests of the file bridge (FilesBridge.hpp) to the engine's file service: its start, the opens, reads and closes
// of files, the existence tests, the archives, and the names the engine does not find. Also the one definition of the
// state the detours share (FilesBridgeInternal.hpp). The detours themselves are in FilesBridge.cpp.

#include "bridges/FilesBridgeInternal.hpp"

#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/offsets/CVar.hpp>
#include <wxl/offsets/SFile.hpp>
#include <wxl/offsets/free/S.hpp>
#include <wxl/wxl.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

using namespace wxl;

namespace wxl::host::terminal::files::detail
{
    TerminalLink*     g_link  = nullptr;
    FatalFn           g_fatal = nullptr;
    std::atomic<bool> g_stopped{ false }; ///< the link is stopping: the client is tearing down (Stop)

    // ---- Counters ----------------------------------------------------------------------------------------
    std::atomic<uint64_t> g_opens{ 0 }, g_missing{ 0 }, g_reads{ 0 }, g_windowReads{ 0 }, g_directReads{ 0 }, g_bytes{ 0 };
    std::atomic<uint64_t> g_calls{ 0 }, g_callMicros{ 0 };
    std::atomic<uint32_t> g_archivesAsked{ 0 }, g_archivesRefused{ 0 };

    // ---- Names not found -------------------------------------------------------------------
    std::atomic<bool>     g_reportMissing{ true };
    std::atomic<uint64_t> g_missingPosted{ 0 }, g_missingDropped{ 0 };
    HMODULE               g_self = nullptr, g_core = nullptr;

    void SetLastError(uint32_t code)
    {
        reinterpret_cast<offsets::SErrSetLastErrorFn>(offsets::SErrSetLastError)(code);
    }

    uint64_t NowMicros()
    {
        LARGE_INTEGER counter, frequency;
        QueryPerformanceCounter(&counter);
        QueryPerformanceFrequency(&frequency);
        return static_cast<uint64_t>(counter.QuadPart * 1000000 / frequency.QuadPart);
    }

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
    namespace
    {
        std::once_flag g_startOnce;

        std::string_view ClientString(uintptr_t address) { return std::string_view(reinterpret_cast<const char*>(address)); }
    }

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
    namespace
    {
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

    namespace
    {
        void CloseEngineFile(uint32_t token)
        {
            if (!token) return;
            protocol::FileClose close{ token, 0 };
            Call(MessageId::FileClose, close, {}, [](const CallReply&) {});
        }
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

    namespace
    {
        constexpr uint32_t kChainOnly = 0x40000000u; ///< ClientFiles lookup::kChainOnly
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

    /// The engine's table of loose files is listed again at its next use. Nothing is started for it: an engine whose
    /// file service has not started has no table yet, and answers without doing anything.
    void RefreshLooseFiles()
    {
        protocol::FilesRefresh ask{ 0, 0 };
        Call(MessageId::FilesRefresh, ask, {}, [](const CallReply&) {});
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
}
