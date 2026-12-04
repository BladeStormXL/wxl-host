// The host model of the capture bench (CaptureBench.cpp): the client's texture format tables, the fake device objects a keyframe
// is turned into, and the model of what the host receives of a frame (its digests).

#pragma once

#include "bridges/gx/GxCapture.hpp"
#include "bridges/gx/switch/SwitchDisplay.hpp"
#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/Png.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cap   = wxl::host::capture;
namespace gxcap = wxl::host::terminal::gx::capture;
namespace sw    = wxl::host::terminal::gx::sw;

namespace capturebench
{
    // The client's texture format tables (Wow.exe 0x00A2DAF8, 0x00A2DB2C, 0x00A2DB60, read with wow_x86 bytes).
    const uint32_t kBitDepth[13]      = { 0, 32, 32, 16, 16, 16, 4, 8, 8, 16, 32, 32, 32 };
    const uint32_t kBlockSize[13]     = { 1, 1, 1, 1, 1, 1, 4, 4, 4, 1, 1, 1, 1 };
    const uint32_t kBytesPerBlock[13] = { 0, 4, 4, 2, 2, 2, 8, 16, 16, 2, 4, 4, 4 };

    template <class T> void Put(uint8_t* base, uint32_t off, const T& v) { std::memcpy(base + off, &v, sizeof(T)); }
    template <class T> T    Get(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }

    struct FakeTex
    {
        uint8_t mem[0x60] = {};
        struct Level { cap::TextureLevel h; const uint8_t* bytes; };
        std::vector<Level> levels;
    };
    struct FakeShader
    {
        uint8_t mem[0x60] = {};
        std::string          name;
        std::vector<uint8_t> code;
    };
    struct FakePool
    {
        uint8_t  mem[0x40] = {};
        std::vector<uint8_t> backing;
        uint8_t  writer[0x20] = {};  ///< a CGxBuf over the bytes the frame writes
    };
    struct FakeBuf
    {
        uint8_t mem[0x20] = {};
        cap::BufferRecord   first = {};
    };

    /// The texture's callback, as the client's (cmd 0 lock, 1 latch a level, 2 unlock).
    inline void __cdecl TexCallback(uint32_t cmd, uint32_t, uint32_t, uint32_t face, uint32_t mip, void* arg, uint32_t* pitch, const void** texels)
    {
        if (cmd != 1) return;
        auto* t = static_cast<FakeTex*>(arg);
        for (const auto& l : t->levels)
            if (l.h.face == face && l.h.mip == mip)
            {
                *pitch  = l.h.pitch;
                *texels = l.bytes;
                return;
            }
    }

    inline void MipRange(const void* texture, uint32_t* w, uint32_t* h, uint32_t* baseMip, uint32_t* mipEnd)
    {
        // The FakeTex is the texture: its levels follow its CGxTex image.
        const auto* t = reinterpret_cast<const FakeTex*>(texture);
        *baseMip = 0;
        *mipEnd  = 0;
        for (const auto& l : t->levels)
            if (l.h.face == 0) ++*mipEnd;
        if (!*mipEnd) *mipEnd = 1;
        if (!t->levels.empty())
        {
            *w = t->levels[0].h.width;
            *h = t->levels[0].h.height;
        }
    }

    inline void __fastcall NoMark(void*, void*, void*) {}

    struct Event
    {
        uint32_t       id;
        const uint8_t* body;
        uint32_t       size;
    };

    /// FNV-1a over 32-bit words then bytes (digests only).
    struct Hash
    {
        uint64_t h = 1469598103934665603ull;
        void Add(const void* p, size_t n)
        {
            const auto* b = static_cast<const uint8_t*>(p);
            size_t      i = 0;
            for (; i + 4 <= n; i += 4)
            {
                uint32_t w;
                std::memcpy(&w, b + i, 4);
                h = (h ^ w) * 1099511628211ull;
            }
            for (; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
        }
        template <class T> void AddV(const T& v) { Add(&v, sizeof v); }
    };

    /// What the host holds, from the stream alone, and a digest of each draw's inputs (ids by order of appearance).
    struct HostModel final : cap::StreamSink
    {
        cap::StreamState                                st;
        cap::DeviceState                                state{};
        cap::RenderState                                rs[cap::kRenderStates]{};
        float                                           regs[2][cap::kRegisterRows][4]{};
        std::unordered_map<uint64_t, std::vector<uint8_t>> pools;
        std::unordered_map<uint64_t, cap::BufferRecord> bufs;
        std::unordered_map<uint64_t, uint64_t>          texHash, shaderHash;
        std::unordered_map<uint64_t, uint64_t>          ordinal;
        Hash                                            frame;
        uint32_t                                        draws = 0;
        std::vector<uint64_t>                           drawDigests;

        uint64_t Ord(uint64_t id)
        {
            if (!id) return 0;
            auto it = ordinal.find(id);
            if (it != ordinal.end()) return it->second;
            const uint64_t n = ordinal.size() + 1;
            ordinal.emplace(id, n);
            return n;
        }
        void Feed(const uint8_t* data, size_t size)
        {
            size_t at = 0;
            while (size - at >= sizeof(cap::ChunkHeader))
            {
                cap::ChunkHeader h;
                std::memcpy(&h, data + at, sizeof h);
                bool        ended = false;
                std::string error;
                if (!cap::ReadChunk(h, data + at + sizeof h, st, *this, ended, &error))
                    std::printf("  host model: chunk %.4s: %s\n", reinterpret_cast<const char*>(&h.id), error.c_str());
                at += sizeof h + ((static_cast<size_t>(h.size) + 3u) & ~size_t(3));
            }
        }
        bool OnState(const cap::DeviceState& s) override { state = s; return true; }
        bool OnRenderStates(const cap::RenderState (&r)[cap::kRenderStates]) override { std::memcpy(rs, r, sizeof rs); return true; }
        bool OnRegisters(const cap::RegisterFile (&f)[2]) override
        {
            for (int s = 0; s < 2; ++s) std::memcpy(regs[s], f[s].rows, sizeof regs[s]);
            return true;
        }
        bool OnConstants(uint32_t t, uint32_t first, uint32_t rows, const float* d) override
        {
            std::memcpy(&regs[t][first][0], d, rows * 16u);
            return true;
        }
        bool OnShader(const cap::ShaderRecord& r, std::string_view, const uint8_t* code) override
        {
            Hash x;
            x.AddV(r.target);
            x.AddV(r.header);
            x.Add(code, r.codeSize);
            shaderHash[r.id] = x.h;
            return true;
        }
        bool OnTexture(const cap::TextureRecord& r, const std::vector<cap::TextureLevelView>& levels) override
        {
            Hash x;
            x.AddV(r.target); x.AddV(r.width); x.AddV(r.height); x.AddV(r.format); x.AddV(r.flags); x.AddV(r.unreadable);
            for (const auto& l : levels)
            {
                x.AddV(l.header);
                x.Add(l.bytes, l.header.size);
            }
            texHash[r.id] = x.h;
            return true;
        }
        bool OnPool(const cap::PoolRecord& r) override
        {
            auto& p = pools[r.id];
            if (p.size() != (std::max)(r.size, 64u)) p.assign((std::max)(r.size, 64u), 0);
            return true;
        }
        bool OnDestroyPool(uint64_t id) override { pools.erase(id); return true; }
        bool OnBuffer(const cap::BufferRecord& r) override { bufs[r.id] = r; return true; }
        bool OnData(const cap::DataRecord& r, const uint8_t* bytes) override
        {
            if (!r.known || !bytes) return true;
            auto it = pools.find(r.pool);
            if (it == pools.end() || r.offset + r.size > it->second.size()) return true;
            std::memcpy(it->second.data() + r.offset, bytes, r.size);
            return true;
        }
        bool OnDataPatch(const cap::DataRecord& r, uint32_t runs, const uint8_t* bytes, size_t size) override
        {
            auto it = pools.find(r.pool);
            if (it == pools.end() || r.offset + static_cast<size_t>(r.size) > it->second.size()) return true;
            return cap::ApplyDataPatch(r, runs, bytes, size, it->second.data() + r.offset);
        }
        void AddBuffer(Hash& x, uint64_t id)
        {
            x.AddV(Ord(id));
            auto it = bufs.find(id);
            if (it == bufs.end()) return;
            const cap::BufferRecord& b = it->second;
            x.AddV(Ord(b.pool)); x.AddV(b.itemSize); x.AddV(b.itemCount); x.AddV(b.size); x.AddV(b.index);
            auto p = pools.find(b.pool);
            if (p != pools.end() && b.index + static_cast<uint64_t>(b.size) <= p->second.size()) x.Add(p->second.data() + b.index, b.size);
        }
        void DrawLike(uint32_t kind, const void* rec, size_t recSize)
        {
            cap::DeviceState s = state;
            for (auto& a : s.attribs) a.buffer = Ord(a.buffer);
            s.primVertexBuf    = Ord(s.primVertexBuf);
            s.primIndexBuf     = Ord(s.primIndexBuf);
            s.targetTexture[0] = Ord(s.targetTexture[0]);
            s.targetTexture[1] = Ord(s.targetTexture[1]);
            Hash x;
            x.AddV(kind);
            x.Add(rec, recSize);
            x.AddV(s);
            for (uint32_t i = 0; i < cap::kRenderStates; ++i)
            {
                cap::RenderState r = rs[i];
                if (cap::IsObjectState(i))
                {
                    auto t = (i == cap::kVertexShaderState || i == cap::kPixelShaderState) ? shaderHash.find(r.object) : texHash.find(r.object);
                    const bool known = t != ((i == cap::kVertexShaderState || i == cap::kPixelShaderState) ? shaderHash.end() : texHash.end());
                    x.AddV(known ? t->second : 0ull);
                    r.object = Ord(r.object);
                }
                x.AddV(r);
            }
            x.AddV(regs);
            if (kind == cap::kChunkDraw)
            {
                for (uint32_t i = 0; i < cap::kVertexAttribs; ++i)
                    if (state.primVertexMask & (1u << i)) AddBuffer(x, state.attribs[i].buffer);
                AddBuffer(x, state.primVertexBuf);
                AddBuffer(x, state.primIndexBuf);
            }
            drawDigests.push_back(x.h);
            frame.AddV(x.h);
        }
        bool OnDraw(const cap::DrawRecord& r) override { ++draws; DrawLike(cap::kChunkDraw, &r, sizeof r); return true; }
        bool OnClear(uint32_t m, uint32_t c) override { const uint32_t v[2] = { m, c }; DrawLike(cap::kChunkClear, v, sizeof v); return true; }
        bool OnTarget(uint32_t b, uint32_t p, uint64_t t) override
        {
            const uint64_t v[3] = { b, p, Ord(t) };
            DrawLike(cap::kChunkTarget, v, sizeof v);
            return true;
        }
        bool OnCopy(uint64_t d, const int32_t (&p)[8]) override
        {
            uint64_t o = Ord(d);
            frame.AddV(o);
            frame.AddV(p);
            return true;
        }
    };
}
