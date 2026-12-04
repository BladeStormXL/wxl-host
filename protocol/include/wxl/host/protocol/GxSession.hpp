// The GX stream in a shared SPSC section: the terminal writes, the engine replays.
//
// Layout of the stream section ("GXST"):
//   [0, kHeaderBytes)                     Control (separate cache lines for writePos and readPos)
//   [kHeaderBytes, kHeaderBytes + Data)   ring of MSCP v2 chunk bytes (32 MiB, a power of two)
//
// Each chunk of the stream is framed by ChunkHeader { id, size } + body + 4-byte padding. A frame's end is marked in
// the stream itself by a kChunkEnd, so the engine replays strictly in stream order, with no race against EngineLink's
// control rings. The engine sets completedFrame (and the "-done" event) once a frame is drawn; the terminal waits for it
// (same-frame sync).

#pragma once

#include "wxl/host/transport/Atomic.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

namespace wxl::host::protocol::gxsession
{
    inline constexpr uint32_t kStreamMagic     = 0x54535847u; // "GXST"
    /// The layout version: it covers the writerWaiting, framesInFlight, shadowAnisotropy, nativePasses and nativePassAbi
    /// fields and the kChunkNativePass chunk. The engine refuses another version: the terminal and the engine are
    /// installed together.
    inline constexpr uint32_t kStreamVersion   = 5;
    inline constexpr uint32_t kHeaderBytes     = 4096;
    inline constexpr uint32_t kStreamDataBytes = 32u << 20;   ///< a power of two: holds any TEX/DATA chunk (16 MiB at most)
    inline constexpr uint64_t kStreamBytes     = kHeaderBytes + kStreamDataBytes;

#pragma warning(push)
#pragma warning(disable : 4324)
    struct StreamControl
    {
        uint32_t magic;
        uint32_t version;
        uint32_t capacity;       ///< kStreamDataBytes
        uint32_t closed;         ///< set to 1 by either side at the end: wakes every wait

        alignas(64) uint32_t writePos;       ///< producer (the terminal) is the only writer (mod 2^32, cap = 32 MiB)
        alignas(64) uint32_t readPos;        ///< consumer (the engine) is the only writer (mod 2^32, cap = 32 MiB)
        alignas(64) uint32_t completedFrame; ///< consumer is the only writer: the last frame the engine drew
        uint64_t droppedFrames;
        /// The writer waits for room (the ring full): the reader wakes it (spaceEvent) only then. Setting the event
        /// after each read would cost two kernel calls per chunk, about 14 900 a frame in a busy scene.
        alignas(64) uint32_t writerWaiting;
        /// The switch's options, written by the terminal: the frames in flight, read when the session
        /// starts (Render.SwitchFramesInFlight); the anisotropy at most of the textures read in passes whose depth
        /// target is a texture, read at each frame (Render.SwitchShadowAnisotropy, 0 none).
        alignas(64) uint32_t framesInFlight;
        uint32_t shadowAnisotropy;
        /// The last sessions' pipelines are built again at the start, on a thread of the engine's own, read when
        /// the session starts (Render.SwitchPipelineWarm, 1 on).
        uint32_t pipelineWarm;
        /// 1 gives every draw its pixel program with the alpha test, also when the test is off
        /// (Render.SwitchAlphaTestVariants off); 0, the default, a draw whose test is off takes the program without it.
        /// Read at each frame.
        uint32_t alphaTestVariantsOff;
        /// 1 when the terminal offers the native passes (wxl.gxnative, Render.SwitchNativePasses),
        /// which it then writes as kChunkNativePass chunks; read at each frame for the engine's line. The terminal alone
        /// decides: with 0 it writes none.
        uint32_t nativePasses;
        /// The NativePassRecord layout the terminal writes (wxl::host::capture::kNativePassAbi), read when the
        /// session starts.
        uint32_t nativePassAbi;
    };
#pragma warning(pop)
    static_assert(sizeof(StreamControl) <= kHeaderBytes);

    inline void InitStream(StreamControl& c)
    {
        std::memset(&c, 0, sizeof c);
        c.magic    = kStreamMagic;
        c.version  = kStreamVersion;
        c.capacity = kStreamDataBytes;
    }

    inline std::wstring DataEventName(const std::wstring& streamName) { return streamName + L"-data"; }
    inline std::wstring SpaceEventName(const std::wstring& streamName) { return streamName + L"-space"; }
    inline std::wstring DoneEventName(const std::wstring& streamName) { return streamName + L"-done"; }

    inline bool WriteRing(StreamControl& c, uint8_t* ring, HANDLE dataEvent, HANDLE spaceEvent, const void* src, uint32_t bytes,
                          uint32_t timeoutMs = 5000)
    {
        if (!bytes) return true;
        const uint8_t* p        = static_cast<const uint8_t*>(src);
        uint32_t       left     = bytes;
        const uint32_t cap      = c.capacity;
        const uint32_t mask     = cap - 1;
        const uint64_t deadline = GetTickCount64() + timeoutMs;

        while (left > 0)
        {
            if (transport::LoadAcquire(c.closed) != 0) return false;
            const uint32_t w    = c.writePos;
            const uint32_t r    = transport::LoadAcquire(c.readPos);
            const uint32_t used = w - r;
            if (used >= cap)
            {
                if (GetTickCount64() >= deadline) return false;
                // Said before the room is looked at again, with a full fence (the reader frees room, then reads the
                // flag): either the reader sees the flag and sets the event, or this look sees the room.
                transport::StoreRelease(c.writerWaiting, 1u);
                MemoryBarrier();
                if (c.writePos - transport::LoadAcquire(c.readPos) >= cap && transport::LoadAcquire(c.closed) == 0)
                    WaitForSingleObject(spaceEvent, 20);
                transport::StoreRelease(c.writerWaiting, 0u);
                continue;
            }
            const uint32_t avail  = (std::min)(cap - used, left);
            const uint32_t idx    = w & mask;
            const uint32_t first  = (std::min)(avail, cap - idx);
            std::memcpy(ring + idx, p, first);
            if (avail > first) std::memcpy(ring, p + first, avail - first);
            transport::StoreRelease(c.writePos, w + avail);
            SetEvent(dataEvent);
            p += avail;
            left -= avail;
        }
        return true;
    }

    /// After the reader freed room: the writer woken only when it waits for it (StreamControl::writerWaiting). The
    /// full fence orders the freed room before the flag's read (WriteRing does the reverse).
    inline void WakeWriter(StreamControl& c, HANDLE spaceEvent, uint32_t* signals)
    {
        MemoryBarrier();
        if (transport::LoadAcquire(c.writerWaiting) == 0) return;
        SetEvent(spaceEvent);
        if (signals) ++*signals;
    }

    /// Waits until @p bytes are readable. @p out: where they are in the ring when they lie in one piece, else null (they
    /// wrap: read them with ReadRing). Nothing is consumed: SkipRing does, once the bytes were used. False when closed.
    inline bool PeekRing(StreamControl& c, const uint8_t* ring, HANDLE dataEvent, uint32_t bytes, const uint8_t*& out)
    {
        out = nullptr;
        const uint32_t cap  = c.capacity;
        const uint32_t mask = cap - 1;
        for (;;)
        {
            const uint32_t r = c.readPos;
            if (transport::LoadAcquire(c.writePos) - r >= bytes)
            {
                const uint32_t idx = r & mask;
                if (cap - idx >= bytes) out = ring + idx;
                return true;
            }
            if (transport::LoadAcquire(c.closed) != 0) return false;
            WaitForSingleObject(dataEvent, 50);
        }
    }

    /// Consumes @p bytes PeekRing found readable.
    inline void SkipRing(StreamControl& c, HANDLE spaceEvent, uint32_t bytes, uint32_t* signals = nullptr)
    {
        transport::StoreRelease(c.readPos, c.readPos + bytes);
        WakeWriter(c, spaceEvent, signals);
    }

    /// @p signals: counts the writer's wake-ups sent (SetEvent on spaceEvent).
    inline bool ReadRing(StreamControl& c, const uint8_t* ring, HANDLE dataEvent, HANDLE spaceEvent, void* dst, uint32_t bytes,
                         uint32_t* signals = nullptr)
    {
        if (!bytes) return true;
        uint8_t*       p    = static_cast<uint8_t*>(dst);
        uint32_t       left = bytes;
        const uint32_t cap  = c.capacity;
        const uint32_t mask = cap - 1;

        while (left > 0)
        {
            const uint32_t r    = c.readPos;
            const uint32_t w    = transport::LoadAcquire(c.writePos);
            const uint32_t have = w - r;
            if (have == 0)
            {
                if (transport::LoadAcquire(c.closed) != 0) return false;
                WaitForSingleObject(dataEvent, 50);
                continue;
            }
            const uint32_t take  = (std::min)(have, left);
            const uint32_t idx   = r & mask;
            const uint32_t first = (std::min)(take, cap - idx);
            std::memcpy(p, ring + idx, first);
            if (take > first) std::memcpy(p + first, ring, take - first);
            transport::StoreRelease(c.readPos, r + take);
            WakeWriter(c, spaceEvent, signals);
            p += take;
            left -= take;
        }
        return true;
    }
} // namespace wxl::host::protocol::gxsession
