// The internals of the file bridge (FilesBridge.hpp), shared by its two parts: the detours on the client's file layer
// (FilesBridge.cpp) and the requests to the engine's file service (FilesBridgeCalls.cpp). The tunables, the layout of
// the handles given to the client, the state both parts use (defined once, in FilesBridgeCalls.cpp) and the call to
// the engine.

#pragma once

#include "bridges/FilesBridge.hpp"

#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/wxl.hpp>

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace wxl::host::terminal::files::detail
{
    using protocol::MessageId;
    using transport::CallReply;
    using transport::CallStatus;

    // ---- Tunables (estimated, to be measured with the periodic line) ----------------------------------------
    /// Bytes asked with every open: what fits in the slot's inline reply, so a tiny file comes whole in one
    /// round trip at no arena cost.
    inline constexpr uint32_t kOpenPrefetch = transport::kSlotPayload - sizeof(protocol::FileOpenReply);
    /// With OpenEx's "read it whole" flag (0x20000), the bytes asked at the open: most such files in one call.
    inline constexpr uint32_t kWholePrefetch = 16u << 20;
    /// The read-ahead window of a handle: a client that reads a table field by field (WowClientDB_*::Load,
    /// one SFileReadFile per field) makes one call per window, not one per field.
    inline constexpr uint32_t kWindowBytes = 256u << 10;
    /// A read at least this large goes straight into the caller's buffer (no window).
    inline constexpr uint32_t kDirectBytes = 64u << 10;
    /// The most one FileRead call asks: a 32 MiB arena must keep room for the other threads' calls.
    inline constexpr uint32_t kChunkBytes = 4u << 20;
    /// Call timeouts: a dead or stuck engine stops the game (no fallback).
    inline constexpr uint32_t kCallMs  = 30000;
    inline constexpr uint32_t kStartMs = 120000; ///< FilesStart opens the planned chain ahead (cold disk)

    /// wxl.json loads the terminal at the "startup" stage (entry of InitializeGlobal 0x004067F0): the
    /// bridge is attached before ClientServices::LoadCDKey 0x006B0190 (0x00406846), the client's first archive.
    inline constexpr bool     kAttachedAtStartup = true;
    inline constexpr uint32_t kOpenWhole       = 0x20000;                 ///< OpenEx: read the whole file at the open
    inline constexpr uint32_t kFileMagic       = 0x4648534D;              ///< 'MSHF' at +0x00 of our file handles
    inline constexpr uint32_t kArchiveMagic    = 0x4148534D;              ///< 'MSHA' at +0x00 of our archive handles
    inline constexpr int      kInnermost       = 0x40000000;              ///< hook priority: closest to the engine function
    inline constexpr uint32_t kErrorFileNotFound = 2;
    inline constexpr uint32_t kErrorHandleEof    = 38;

    extern TerminalLink*     g_link;
    extern FatalFn           g_fatal;
    extern std::atomic<bool> g_stopped; ///< the link is stopping: the client is tearing down (Stop)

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

    // ---- Counters ----------------------------------------------------------------------------------------
    extern std::atomic<uint64_t> g_opens, g_missing, g_reads, g_windowReads, g_directReads, g_bytes;
    extern std::atomic<uint64_t> g_calls, g_callMicros;
    extern std::atomic<uint32_t> g_archivesAsked, g_archivesRefused;

    // ---- Names not found -------------------------------------------------------------------
    /// Files.MissingNames: each name the engine did not find is posted to it (FileMissing), with the client's
    /// function asked and the first return addresses of the stack outside this module and WarcraftXL.dll.
    extern std::atomic<bool>     g_reportMissing;
    extern std::atomic<uint64_t> g_missingPosted, g_missingDropped;
    extern HMODULE               g_self, g_core;

    enum Entry : uint32_t
    {
        kEntryOpenEx      = 1,  ///< SFile::OpenEx 0x00424B50
        kEntryLoadFileEx  = 2,  ///< SFileLoadFileEx 0x00421FF0
        kEntryExists      = 3,  ///< SFile::FileExists 0x00424E50
        kEntryExistsEx    = 4,  ///< SFile::FileExistsEx 0x00424B10
        kEntryLocalAmount = 5,  ///< SFile::FileGetIsLocalAmount 0x004217E0
        kEntryInArchives  = 6,  ///< SFile::FileExistsInArchives 0x00421FC0
    };

    // ---- Requests to the engine (FilesBridgeCalls.cpp) -------------------------------------------------------
    void SetLastError(uint32_t code);
    uint64_t NowMicros();
    void ReportMissing(uint32_t entry, uint32_t flags, uint32_t archive, const char* name);
    std::string LocaleCVar();
    void SendStart(const std::string& locale);
    void EnsureStarted();
    uint32_t ReadAt(BridgeFile& file, uint8_t* destination, uint32_t count);
    void FreeFile(BridgeFile* file);
    BridgeFile* OpenThroughEngine(uint32_t archive, const char* name, uint32_t flags, uint32_t& origin, uint32_t entry);
    protocol::FileExistsReply Exists(const char* name, uint32_t flags, uint32_t entry);
    void RefreshLooseFiles();
    int32_t OpenArchiveThroughEngine(uint32_t parent, const char* path, int32_t priority, uint32_t flags, void** result);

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
}
