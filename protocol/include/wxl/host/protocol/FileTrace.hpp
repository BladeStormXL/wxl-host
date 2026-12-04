// The file trace: every file call of the terminal as the engine served it, written by the engine to
// Logs\wxl-host.files.trace, read by the replay bench (bench/FilesReplay.cpp) to play the same calls again
// against the game folder, outside the game. One header, then records of variable length (a name follows the fixed
// part). Little endian, packed; the same layout in x86 and x64.

#pragma once

#include <cstdint>

namespace wxl::host::protocol::filetrace
{
    inline constexpr uint32_t kMagic   = 0x5446534D;  // 'MSFT'
    inline constexpr uint32_t kVersion = 1;

    enum class Kind : uint8_t
    {
        FilesStart   = 1,  ///< name: base path; a = data path bytes, b = data path 2 bytes, c = locale bytes (all in the name)
        ArchiveOpen  = 2,  ///< name: the path; a = parent token, b = flags, c = priority; result = token
        ArchiveClose = 3,  ///< a = token
        FileOpen     = 4,  ///< name; a = archive token, b = lookup flags, c = prefetch asked; result = file token, size, dataBytes
        FileRead     = 5,  ///< a = file token, b = bytes asked, c = offset; result = bytes read
        FileClose    = 6,  ///< a = file token
        FileExists   = 7,  ///< name; b = lookup flags; result = found, size
    };

    /// Where the engine served it.
    enum class Lane : uint8_t
    {
        Requests = 0,  ///< on the requests thread, at once
        Latency  = 1,
        Bulk     = 2,
    };

#pragma pack(push, 1)
    struct Header
    {
        uint32_t magic;
        uint32_t version;
        int64_t  qpcFrequency;  ///< QueryPerformanceFrequency: every time below is in its ticks
        int64_t  startQpc;
        uint32_t engineThreadsLatency;
        uint32_t engineThreadsBulk;
        uint32_t reserved[8];
    };

    struct Record
    {
        uint16_t bytes;       ///< this record, its name included
        uint8_t  kind;        ///< Kind
        uint8_t  lane;        ///< Lane
        uint32_t caller;      ///< the terminal thread (its id)
        int64_t  posted;      ///< QPC when the terminal posted the call (0: unknown)
        int64_t  drained;     ///< QPC when the requests thread took it
        int64_t  started;     ///< QPC when its service began (after its lane's queue)
        int64_t  done;        ///< QPC when the reply was published
        uint32_t a;
        uint32_t b;
        uint64_t c;
        uint32_t result;      ///< FileOpen: the file token; FileRead: bytes read; FileExists: found; ArchiveOpen: token
        uint32_t error;
        uint64_t size;        ///< FileOpen / FileExists: the file's size
        uint32_t dataBytes;   ///< FileOpen: bytes sent with the reply
        uint32_t aheadKiB;    ///< KiB queued ahead in its lane when it was queued
        uint32_t touchMicros; ///< time spent opening the file on disk during this call (first touch), 0 when none
        uint16_t nameBytes;   ///< the name after the record
        uint16_t pad;
    };
#pragma pack(pop)
    static_assert(sizeof(Header) == 64);
    static_assert(sizeof(Record) == 88);
}
