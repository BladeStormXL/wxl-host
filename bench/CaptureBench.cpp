// wxl-host-gx-capture-bench-x86: the terminal's GX capture of the Vulkan switch, timed outside Wow.exe.
//
// A keyframe of the switch (.gxcap written by Gx.Capture in game) is turned back into what the client's device held:
// a CGxDevice image (state, matrix stacks, lights, vertex attributes, render states), its CGxPool, CGxBuf, CGxTex and
// CGxShader, the pools' bytes. Its frame is then played again through the capture's real entry points (Registers,
// Locked/Unlocking, Draw, Clear, Target, Copy, Stretch, SceneBegin, Present), as the switch calls them, for N frames:
// the first sends everything, the next ones only what the capture finds changed, as in game after the first frame.
// Printed per steady frame: the capture's cost on the calling thread by kind, the draws' steps (--detail), the stream's
// bytes by chunk kind, and a digest of what each draw gives the host (state, render states, registers, buffers with
// their pools' bytes, textures' texels, shaders' code: ids replaced by their order of appearance), so two builds of the
// capture can be compared draw for draw. With --engine, the stream goes into the real engine through the switch's
// SwitchDisplay and the last frame's image is written (--png): the image of the same frame from two builds.
//
//   wxl-host-gx-capture-bench-x86 --capture <frame.gxcap> [--frames N] [--detail] [--engine <wxl-host64.exe>]
//                           [--png <out.png>] [--digests <out.txt>] [--no-deltas] [--uploads]
// --uploads: the first frame updates every texture through its callback first (the client's update at a world's
// entry), as TexUploadDirect; the frame then sends them at their binds. After the first frame and at the end, the
// texels' line of the switch's periodic log (TakeUploadsByCallback).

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

namespace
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
    void __cdecl TexCallback(uint32_t cmd, uint32_t, uint32_t, uint32_t face, uint32_t mip, void* arg, uint32_t* pitch, const void** texels)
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

    void MipRange(const void* texture, uint32_t* w, uint32_t* h, uint32_t* baseMip, uint32_t* mipEnd)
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

    void __fastcall NoMark(void*, void*, void*) {}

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

    struct Bench
    {
        std::vector<uint8_t>                                 file;
        cap::FileHeader                                      header{};
        std::vector<uint8_t>                                 gamma;
        const cap::RegisterFile*                             regs = nullptr;
        std::unordered_map<uint64_t, std::unique_ptr<FakeTex>>    textures;
        std::unordered_map<uint64_t, std::unique_ptr<FakeShader>> shaders;
        std::unordered_map<uint64_t, std::unique_ptr<FakePool>>   pools;
        std::unordered_map<uint64_t, std::unique_ptr<FakeBuf>>    bufs;
        std::vector<Event>                                   events;
        std::vector<uint8_t>                                 startState, startStates;  ///< after the frame's first sync
        std::vector<uint8_t>                                 curState, curStates;
        uint8_t                                  device[0x4000] = {};
        std::vector<uint8_t>                                 rsMem;
        void*                                                vtable[80] = {};
        FakeTex                                              dummyTex;
        FakeShader                                           dummyShader;
        uint32_t                                             unknownObjects = 0;

        bool Load(const std::wstring& path, std::string& error)
        {
            std::ifstream in(std::filesystem::path(path), std::ios::binary | std::ios::ate);
            if (!in) return error = "cannot open the capture", false;
            file.resize(static_cast<size_t>(in.tellg()));
            in.seekg(0);
            in.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size()));
            if (file.size() < sizeof header) return error = "too short", false;
            std::memcpy(&header, file.data(), sizeof header);
            if (header.magic != cap::kMagic) return error = "not a .gxcap", false;

            struct Initial { uint64_t pool; uint32_t offset, size; const uint8_t* bytes; };
            std::vector<Initial> initial;
            bool stateSeen = false, statesSeen = false;
            size_t at = header.headerSize;
            while (file.size() - at >= sizeof(cap::ChunkHeader))
            {
                cap::ChunkHeader h;
                std::memcpy(&h, file.data() + at, sizeof h);
                const uint8_t* b = file.data() + at + sizeof h;
                at += sizeof h + ((static_cast<size_t>(h.size) + 3u) & ~size_t(3));
                switch (h.id)
                {
                    case cap::kChunkGamma: gamma.assign(b, b + 3 * 256 * 2); break;
                    case cap::kChunkRegisters: regs = reinterpret_cast<const cap::RegisterFile*>(b); break;
                    case cap::kChunkShader:
                    {
                        auto           r  = Get<cap::ShaderRecord>(b);
                        auto           sh = std::make_unique<FakeShader>();
                        sh->name.assign(reinterpret_cast<const char*>(b + sizeof r), r.nameLength);
                        sh->code.assign(b + sizeof r + r.nameLength, b + sizeof r + r.nameLength + r.codeSize);
                        shaders[r.id] = std::move(sh);
                        break;
                    }
                    case cap::kChunkTexture:
                    {
                        auto   r = Get<cap::TextureRecord>(b);
                        auto   t = std::make_unique<FakeTex>();
                        size_t p = sizeof r;
                        for (uint32_t i = 0; i < r.levels; ++i)
                        {
                            auto l = Get<cap::TextureLevel>(b + p);
                            p += sizeof l;
                            t->levels.push_back({ l, b + p });
                            p += l.size;
                        }
                        Put(t->mem, 0x0, 0);  // m_updateRect: the whole texture (an atlas' tile is then the level)
                        Put(t->mem, 0x8, static_cast<int32_t>(r.height));
                        Put(t->mem, 0xC, static_cast<int32_t>(r.width));
                        Put(t->mem, 0x14, r.width);
                        Put(t->mem, 0x18, r.height);
                        Put(t->mem, 0x1C, r.depth);
                        Put(t->mem, 0x20, r.target);
                        Put(t->mem, 0x24, r.format);
                        Put(t->mem, 0x28, r.dataFormat);
                        Put(t->mem, 0x2C, r.flags);
                        if (r.levels || r.unreadable)
                        {
                            Put(t->mem, 0x30, reinterpret_cast<uintptr_t>(t.get()));
                            Put(t->mem, 0x34, reinterpret_cast<uintptr_t>(&TexCallback));
                        }
                        textures[r.id] = std::move(t);
                        break;
                    }
                    case cap::kChunkPool:
                    {
                        auto r = Get<cap::PoolRecord>(b);
                        auto p = std::make_unique<FakePool>();
                        Put(p->mem, 0x08, r.target);
                        Put(p->mem, 0x0C, r.usage);
                        Put(p->mem, 0x10, static_cast<int32_t>(r.size));
                        Put(p->mem, 0x2C, r.hint);
                        p->backing.assign(r.size, 0);
                        Put(p->writer, 0x08, reinterpret_cast<uintptr_t>(p->mem));
                        pools[r.id] = std::move(p);
                        break;
                    }
                    case cap::kChunkData:
                    {
                        auto r = Get<cap::DataRecord>(b);
                        if (r.source == cap::kDataWritten) events.push_back({ h.id, b, h.size });
                        else if (r.known) initial.push_back({ r.pool, r.offset, r.size, b + sizeof r });
                        break;
                    }
                    case cap::kChunkBuffer:
                    {
                        auto r = Get<cap::BufferRecord>(b);
                        if (!bufs.count(r.id))
                        {
                            auto f   = std::make_unique<FakeBuf>();
                            f->first = r;
                            bufs[r.id] = std::move(f);
                        }
                        events.push_back({ h.id, b, h.size });
                        break;
                    }
                    case cap::kChunkState:
                    case cap::kChunkRenderStates:
                    {
                        const bool state = h.id == cap::kChunkState;
                        if (state ? !stateSeen : !statesSeen)
                        {
                            std::vector<uint8_t>& start = state ? startState : startStates;
                            start.assign(state ? sizeof(cap::DeviceState) : sizeof(cap::RenderState) * cap::kRenderStates, 0);
                            cap::detail::SpanCursor c{ b, h.size, 0 };
                            if (!cap::detail::ApplyDelta(c, start, &error)) return false;
                            (state ? stateSeen : statesSeen) = true;
                        }
                        else
                            events.push_back({ h.id, b, h.size });
                        break;
                    }
                    case cap::kChunkConstants:
                    case cap::kChunkDraw:
                    case cap::kChunkClear:
                    case cap::kChunkTarget:
                    case cap::kChunkCopy:
                    case cap::kChunkStretch: events.push_back({ h.id, b, h.size }); break;
                    default: break;
                }
            }
            if (!stateSeen || !statesSeen) return error = "no state in the capture", false;
            for (auto& [id, b] : bufs) SetBuf(*b, b->first);
            for (const auto& i : initial)
            {
                auto p = pools.find(i.pool);
                if (p != pools.end() && i.offset + static_cast<size_t>(i.size) <= p->second->backing.size())
                    std::memcpy(p->second->backing.data() + i.offset, i.bytes, i.size);
            }
            for (auto& [id, s] : shaders)
            {
                Put(s->mem, 0x18, reinterpret_cast<uintptr_t>(s->name.c_str()));
                Put(s->mem, 0x4C, static_cast<uint32_t>(s->code.size()));
                Put(s->mem, 0x50, reinterpret_cast<uintptr_t>(s->code.data()));
            }
            // The shader records' target and header words come from the capture's records again.
            at = header.headerSize;
            while (file.size() - at >= sizeof(cap::ChunkHeader))
            {
                cap::ChunkHeader h;
                std::memcpy(&h, file.data() + at, sizeof h);
                const uint8_t* b = file.data() + at + sizeof h;
                at += sizeof h + ((static_cast<size_t>(h.size) + 3u) & ~size_t(3));
                if (h.id != cap::kChunkShader) continue;
                auto r = Get<cap::ShaderRecord>(b);
                auto& s = *shaders[r.id];
                Put(s.mem, 0x24, r.target);
                Put(s.mem, 0x3C, r.header[0]);
                Put(s.mem, 0x40, r.header[1]);
                Put(s.mem, 0x44, static_cast<uint16_t>(r.header[2] & 0xFFFF));
                Put(s.mem, 0x46, static_cast<uint16_t>(r.header[2] >> 16));
            }
            for (int i = 0; i < 80; ++i) vtable[i] = reinterpret_cast<void*>(&NoMark);
            Put(device, 0, reinterpret_cast<uintptr_t>(vtable));
            rsMem.assign(cap::kRenderStates * 0x18, 0);
            Put(device, 0x28F0, cap::kRenderStates);
            Put(device, 0x28F4, reinterpret_cast<uintptr_t>(rsMem.data()));
            Put(device, 0x1B4, header.api ? header.api : 1u);
            if (!gamma.empty()) std::memcpy(device + 0x354, gamma.data(), gamma.size());
            return true;
        }

        void SetBuf(FakeBuf& f, const cap::BufferRecord& r)
        {
            auto p = pools.find(r.pool);
            Put(f.mem, 0x08, p != pools.end() ? reinterpret_cast<uintptr_t>(p->second->mem) : uintptr_t(0));
            Put(f.mem, 0x0C, r.itemSize);
            Put(f.mem, 0x10, r.itemCount);
            Put(f.mem, 0x14, r.size);
            Put(f.mem, 0x18, r.index);
        }

        uintptr_t MapBuf(uint64_t id)
        {
            auto it = bufs.find(id);
            return it != bufs.end() ? reinterpret_cast<uintptr_t>(it->second->mem) : static_cast<uintptr_t>(id);
        }
        uintptr_t MapTex(uint64_t id)
        {
            if (!id) return 0;
            auto it = textures.find(id);
            if (it != textures.end()) return reinterpret_cast<uintptr_t>(it->second->mem);
            ++unknownObjects;
            return reinterpret_cast<uintptr_t>(dummyTex.mem);
        }
        uintptr_t MapShader(uint64_t id)
        {
            if (!id) return 0;
            auto it = shaders.find(id);
            if (it != shaders.end()) return reinterpret_cast<uintptr_t>(it->second->mem);
            ++unknownObjects;
            return reinterpret_cast<uintptr_t>(dummyShader.mem);
        }

        /// The device as BuildState and BuildRenderStates read it (capture/ClientLayout.hpp's offsets).
        void ApplyState()
        {
            cap::DeviceState s;
            std::memcpy(&s, curState.data(), sizeof s);
            std::memcpy(device + 0xF70, s.viewport, sizeof s.viewport);
            std::memcpy(device + 0x2538, s.scissor, sizeof s.scissor);
            std::memcpy(device + 0x174, s.window, sizeof s.window);
            std::memcpy(device + 0xF88, s.projection.m, 64);
            std::memcpy(device + 0xFC8, s.projNative.m, 64);
            for (uint32_t i = 0; i < cap::kXforms; ++i)
            {
                Put(device, 0x1008 + i * 0x118, 0u);
                std::memcpy(device + 0x1008 + i * 0x118 + 8, s.xforms[i].m, 64);
            }
            for (uint32_t i = 0; i < cap::kTexGens; ++i)
            {
                Put(device, 0x1C10 + i * 0x118, 0u);
                std::memcpy(device + 0x1C10 + i * 0x118 + 8, s.texGen[i].m, 64);
            }
            Put(device, 0x24D0, s.clipPlaneMask);
            std::memcpy(device + 0x24D4, s.clipPlanes, sizeof s.clipPlanes);
            for (uint32_t i = 0; i < cap::kLights; ++i)
            {
                uint8_t*          l = device + 0x2548 + i * 0x48;
                const cap::Light& f = s.lights[i];
                std::memcpy(l + 0x00, f.dir, 16);
                std::memcpy(l + 0x10, f.ambient, 12);
                std::memcpy(l + 0x1C, f.diffuse, 12);
                std::memcpy(l + 0x28, f.specular, 12);
                std::memcpy(l + 0x34, f.attenuation, 12);
                Put(l, 0x40, f.enable);
                Put(l, 0x44, f.flags);
            }
            Put(device, 0x2758, s.appMasterEnables);
            Put(device, 0x275C, s.hwMasterEnables);
            for (uint32_t i = 0; i < cap::kVertexAttribs; ++i)
            {
                uint8_t* a = device + 0x2790 + i * 0x10;
                Put(a, 0x0, s.attribs[i].attrib);
                Put(a, 0x4, s.attribs[i].type);
                Put(a, 0x8, s.attribs[i].offset);
                Put(a, 0xC, s.attribs[i].bufSize);
                Put(device, 0x2870 + i * 4, MapBuf(s.attribs[i].buffer));
            }
            Put(device, 0x28A8, s.primVertexMask);
            Put(device, 0x28B0, s.primVertexFormat);
            Put(device, 0x28B8, s.primVertexSize);
            Put(device, 0x1DC, s.multisample);
            Put(device, 0x28B4, MapBuf(s.primVertexBuf));
            Put(device, 0x28BC, MapBuf(s.primIndexBuf));
            for (uint32_t i = 0; i < 2; ++i)
            {
                Put(device, 0x2910 + i * 0xC, MapTex(s.targetTexture[i]));
                Put(device, 0x2910 + i * 0xC + 4, s.targetPlane[i]);
            }
            const auto* rs = reinterpret_cast<const cap::RenderState*>(curStates.data());
            for (uint32_t i = 0; i < cap::kRenderStates; ++i)
            {
                uint8_t* e = rsMem.data() + i * 0x18;
                if (cap::IsObjectState(i))
                {
                    const bool shader = i == cap::kVertexShaderState || i == cap::kPixelShaderState;
                    Put(e, 0x0, shader ? MapShader(rs[i].object) : MapTex(rs[i].object));
                }
                else
                {
                    Put(e, 0x0, rs[i].words[0]);
                    Put(e, 0x4, rs[i].words[1]);
                    Put(e, 0x8, rs[i].words[2]);
                }
                Put(e, 0x10, rs[i].stackDepth);
            }
        }

        /// The scene begun as the client's first DeviceSetFormat begins it (VkDeviceSetFormat ends with SceneBegin),
        /// before its second call begins it again, with no present between.
        void SceneBeginOnly()
        {
            curState  = startState;
            curStates = startStates;
            for (auto& [id, b] : bufs) SetBuf(*b, b->first);
            ApplyState();
            gxcap::SceneBegin(device);
        }

        /// One frame of the capture through the capture's entry points. @p uploads: every texture with texels updated
        /// first, as the client's immediate update does them at a world's entry, then sent at its bind.
        void Frame(uint32_t slot, bool uploads = false)
        {
            curState  = startState;
            curStates = startStates;
            for (auto& [id, b] : bufs) SetBuf(*b, b->first);
            ApplyState();
            gxcap::SceneBegin(device);
            if (uploads)
                for (auto& [id, t] : textures)
                    if (!t->levels.empty()) gxcap::TexUploadDirect(device, t->mem);
            bool dirty = false;
            for (const Event& e : events)
            {
                cap::detail::SpanCursor c{ e.body, e.size, 0 };
                switch (e.id)
                {
                    case cap::kChunkState: cap::detail::ApplyDelta(c, curState, nullptr); dirty = true; break;
                    case cap::kChunkRenderStates: cap::detail::ApplyDelta(c, curStates, nullptr); dirty = true; break;
                    case cap::kChunkConstants:
                    {
                        const uint32_t stage = Get<uint32_t>(e.body), first = Get<uint32_t>(e.body + 4), rows = Get<uint32_t>(e.body + 8);
                        gxcap::Registers(stage, first, rows, reinterpret_cast<const float*>(e.body + 12));
                        break;
                    }
                    case cap::kChunkBuffer:
                    {
                        auto r = Get<cap::BufferRecord>(e.body);
                        SetBuf(*bufs[r.id], r);
                        break;
                    }
                    case cap::kChunkData:
                    {
                        auto r = Get<cap::DataRecord>(e.body);
                        auto p = pools.find(r.pool);
                        if (p == pools.end() || !r.known || r.offset + static_cast<size_t>(r.size) > p->second->backing.size()) break;
                        uint8_t* at = p->second->backing.data() + r.offset;
                        std::memcpy(at, e.body + sizeof r, r.size);  // the client's own writes
                        Put(p->second->writer, 0x14, r.size);
                        Put(p->second->writer, 0x18, r.offset);
                        gxcap::Locked(p->second->writer, reinterpret_cast<const char*>(at));
                        gxcap::Unlocking(p->second->writer);
                        break;
                    }
                    default:
                    {
                        if (dirty) ApplyState();
                        dirty = false;
                        if (e.id == cap::kChunkDraw)
                        {
                            auto    r        = Get<cap::DrawRecord>(e.body);
                            uint8_t batch[16] = {};
                            Put(batch, 0x0, r.primType);
                            Put(batch, 0x4, r.start);
                            Put(batch, 0x8, r.count);
                            Put(batch, 0xC, static_cast<uint16_t>(r.minIndex));
                            Put(batch, 0xE, static_cast<uint16_t>(r.maxIndex));
                            gxcap::Draw(device, batch, r.batches);
                        }
                        else if (e.id == cap::kChunkClear)
                            gxcap::Clear(device, Get<uint32_t>(e.body), Get<uint32_t>(e.body + 4));
                        else if (e.id == cap::kChunkTarget)
                            gxcap::Target(device, Get<uint32_t>(e.body), reinterpret_cast<void*>(MapTex(Get<uint64_t>(e.body + 8))),
                                          Get<uint32_t>(e.body + 4));
                        else if (e.id == cap::kChunkCopy)
                        {
                            const auto* v = reinterpret_cast<const int32_t*>(e.body + 8);
                            gxcap::Copy(device, reinterpret_cast<void*>(MapTex(Get<uint64_t>(e.body))), v, v + 2, v + 4,
                                        static_cast<uint32_t>(v[6]), static_cast<uint32_t>(v[7]));
                        }
                        else if (e.id == cap::kChunkStretch)
                        {
                            const auto* v = reinterpret_cast<const int32_t*>(e.body + 8);
                            gxcap::Stretch(device, reinterpret_cast<void*>(MapTex(Get<uint64_t>(e.body))), v, v + 4,
                                           static_cast<uint32_t>(v[8]), static_cast<uint32_t>(v[9]));
                        }
                        break;
                    }
                }
            }
            gxcap::Present(device, slot);
        }
    };

    struct Sink
    {
        HostModel                  model;
        sw::SwitchDisplay*         display = nullptr;
        std::vector<uint8_t>       frame;  ///< the frame's stream, read by the host model after the frame (not timed)
        uint64_t                   frameBytes = 0;
        bool                       failed = false;
    } g_sink;

    bool LiveWrite(void*, const void* data, uint32_t size)
    {
        g_sink.frameBytes += size;
        // Kept for the host model, read after the frame: the one copy the switch's ring makes too.
        const auto* b = static_cast<const uint8_t*>(data);
        g_sink.frame.insert(g_sink.frame.end(), b, b + size);
        if (g_sink.display) return g_sink.display->Write(data, size) || (g_sink.failed = true, false);
        return true;
    }
    void LiveEnd(void*, uint32_t frame, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t)
    {
        if (g_sink.display) g_sink.display->Submitted(frame);
    }

    std::string Narrow(const std::wstring& w)
    {
        std::string s;
        for (wchar_t c : w) s += c < 128 ? static_cast<char>(c) : '?';
        return s;
    }
} // namespace

int wmain()
{
    int     argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring capture, engine, png, digests;
    uint32_t     frames = 30;
    bool         detail = false;
    bool         deltas = true;  ///< --no-deltas: the capture without deltas (state by blocks, pool data whole)
    bool         doubleStart = false;  ///< --double-start: a scene begun once more before the first frame
    bool         uploads = false;  ///< --uploads: the first frame's textures updated through their callbacks
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        const bool         more = i + 1 < argc;
        if (a == L"--capture" && more) capture = argv[++i];
        else if (a == L"--engine" && more) engine = argv[++i];
        else if (a == L"--png" && more) png = argv[++i];
        else if (a == L"--digests" && more) digests = argv[++i];
        else if (a == L"--frames" && more) frames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else if (a == L"--detail") detail = true;
        else if (a == L"--no-deltas") deltas = false;
        else if (a == L"--double-start") doubleStart = true;
        else if (a == L"--uploads") uploads = true;
    }
    if (capture.empty())
    {
        std::printf("usage: wxl-host-gx-capture-bench-x86 --capture <frame.gxcap> [--frames N] [--detail] [--engine <exe>] [--png <out>] [--digests <out>]\n");
        return 2;
    }
    SetThreadAffinityMask(GetCurrentThread(), 1u << 2);  // one core: the timings of one thread (core 2 assumed idle)

    Bench       bench;
    std::string error;
    if (!bench.Load(capture, error))
    {
        std::printf("capture: %s\n", error.c_str());
        return 1;
    }
    uint32_t draws = 0;
    for (const auto& e : bench.events) draws += e.id == cap::kChunkDraw;
    std::printf("capture %s: %ux%u, %zu events, %u draws, %zu textures, %zu shaders, %zu pools, %zu buffers\n", Narrow(capture).c_str(),
                bench.header.width, bench.header.height, bench.events.size(), draws, bench.textures.size(), bench.shaders.size(),
                bench.pools.size(), bench.bufs.size());

    wxl::host::terminal::TerminalLink         link;
    std::unique_ptr<sw::SwitchDisplay> display;
    if (!engine.empty())
    {
        display = std::make_unique<sw::SwitchDisplay>(link);
        link.OnFatal([](const char* why) { std::printf("fatal: %s\n", why); });
        display->Register();
        wxl::host::terminal::StartOptions o;
        o.enginePath = engine;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        o.logPath        = std::wstring(tmp) + L"wxl-host-gx-capture-bench-engine.log";
        o.extraArguments = L"--workers 2 --render-vulkan";  // the switch is Vulkan: the engine starts none of it otherwise
        if (!link.Start(o, error) || !display->Start(nullptr, bench.header.width, bench.header.height, error))
        {
            std::printf("engine: %s\n", error.c_str());
            return 1;
        }
        g_sink.display = display.get();
    }

    static const gxcap::FormatTables tables{ kBitDepth, kBlockSize, kBytesPerBlock, &MipRange };
    gxcap::SetFormatTables(&tables);
    gxcap::SetDirectMode(true);
    if (!gxcap::StartLiveMirror(&LiveWrite, &LiveEnd, nullptr)) return 1;
    gxcap::SetCostDetail(detail);
    gxcap::SetDeltas(deltas);
    std::printf("capture deltas (Render.SwitchCaptureDeltas): %s\n", deltas ? "on" : "off");
    for (auto& [id, p] : bench.pools)
    {
        gxcap::PoolCreatedOrResized(p->mem, static_cast<uint32_t>(p->backing.size()));
        if (p->backing.empty()) continue;
        // The pool's bytes as the client wrote them before the frame (outside a frame: the capture's mirror).
        Put(p->writer, 0x14, static_cast<uint32_t>(p->backing.size()));
        Put(p->writer, 0x18, 0u);
        gxcap::BufData(p->writer, p->backing.data(), static_cast<uint32_t>(p->backing.size()), 0);
    }
    if (bench.regs)
        for (uint32_t s = 0; s < 2; ++s)
            for (uint32_t r = 0; r < cap::kRegisterRows; ++r)
                if (bench.regs[s].known[r]) gxcap::Registers(s, r, 1, bench.regs[s].rows[r]);
    if (doubleStart)
    {
        bench.SceneBeginOnly();
        std::printf("double start: a scene begun before the first frame's, as the client's two DeviceSetFormat calls do\n");
    }
    gxcap::TakeFrameCosts();

    std::vector<double> drawUs, dataUs, streamUs, otherUs, constUs, totalUs;
    double              steps[7] = {};
    gxcap::FrameCosts   sum{};
    std::FILE*          digestFile = digests.empty() ? nullptr : _wfopen(digests.c_str(), L"w");
    std::vector<uint32_t> image;
    for (uint32_t k = 1; k <= frames; ++k)
    {
        g_sink.frameBytes = 0;
        g_sink.model.frame = {};
        g_sink.model.drawDigests.clear();
        const uint32_t slot = (k - 1) & 1u;
        g_sink.frame.clear();
        g_sink.frame.reserve(k == 1 ? (256u << 20) : (16u << 20));
        bench.Frame(slot, uploads && k == 1);
        const gxcap::FrameCosts c = gxcap::TakeFrameCosts();
        g_sink.model.Feed(g_sink.frame.data(), g_sink.frame.size());
        if (display && !display->ReadBack(k, slot, image, error))
        {
            std::printf("frame %u: read back: %s\n", k, error.c_str());
            return 1;
        }
        const double total = c.drawUs + c.dataUs + c.uploadUs + c.streamUs + c.otherUs + c.constantsUs;
        std::printf("frame %2u: capture %7.0f us (draws %6.0f, pool data %5.0f, uploads %5.0f, constants %4.0f, stream %5.0f, rest %4.0f); "
                    "%7.1f KiB: state %.1f, render states %.1f, constants %.1f, pool data %.1f (not sent: %.1f), textures %.1f, draws %.1f, "
                    "rest %.1f; digest %016llx\n",
                    k, total, c.drawUs, c.dataUs, c.uploadUs, c.constantsUs, c.streamUs, c.otherUs, g_sink.frameBytes / 1024.0,
                    c.stateBytes / 1024.0, c.renderStateBytes / 1024.0, c.constantBytes / 1024.0, c.dataBytes / 1024.0,
                    c.dataSkippedBytes / 1024.0, c.textureBytes / 1024.0, c.drawBytes / 1024.0, c.otherBytes / 1024.0,
                    static_cast<unsigned long long>(g_sink.model.frame.h));
        if (k == 1) std::printf("frame 1's texels: %s\n", gxcap::TakeUploadsByCallback().c_str());
        if (digestFile)
        {
            std::fprintf(digestFile, "frame %u\n", k);
            for (uint64_t d : g_sink.model.drawDigests) std::fprintf(digestFile, "%016llx\n", static_cast<unsigned long long>(d));
        }
        if (k > 1)
        {
            drawUs.push_back(c.drawUs);
            dataUs.push_back(c.dataUs);
            streamUs.push_back(c.streamUs);
            otherUs.push_back(c.otherUs);
            constUs.push_back(c.constantsUs);
            totalUs.push_back(total);
            for (int i = 0; i < 7; ++i) steps[i] += c.drawStepUs[i];
            sum.stateBytes += c.stateBytes;
            sum.renderStateBytes += c.renderStateBytes;
            sum.constantBytes += c.constantBytes;
            sum.dataBytes += c.dataBytes;
            sum.dataSkippedBytes += c.dataSkippedBytes;
            sum.textureBytes += c.textureBytes;
            sum.drawBytes += c.drawBytes;
            sum.otherBytes += c.otherBytes;
        }
    }
    if (digestFile) std::fclose(digestFile);
    std::printf("steady frames' texels: %s\n", gxcap::TakeUploadsByCallback().c_str());
    auto p50 = [](std::vector<double> v) {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    const double n = frames > 1 ? frames - 1.0 : 1.0;
    std::printf("steady frames (p50 us): capture %.0f = draws %.0f + pool data %.0f + constants %.0f + stream %.0f + rest %.0f; "
                "%.0f ns a draw\n",
                p50(totalUs), p50(drawUs), p50(dataUs), p50(constUs), p50(streamUs), p50(otherUs), 1000.0 * p50(drawUs) / (draws ? draws : 1));
    if (detail)
        std::printf("draw steps (mean us a frame, with their timers): shaders %.0f, textures %.0f, buffers %.0f, device state %.0f, "
                    "render states %.0f, record %.0f\n",
                    steps[0] / n, steps[1] / n, steps[2] / n, steps[3] / n, steps[4] / n, steps[5] / n);
    std::printf("steady frames (mean KiB): state %.1f, render states %.1f, constants %.1f, pool data %.1f (not sent %.1f), textures %.1f, "
                "draws %.1f, rest %.1f; total %.1f\n",
                sum.stateBytes / 1024.0 / n, sum.renderStateBytes / 1024.0 / n, sum.constantBytes / 1024.0 / n, sum.dataBytes / 1024.0 / n,
                sum.dataSkippedBytes / 1024.0 / n, sum.textureBytes / 1024.0 / n, sum.drawBytes / 1024.0 / n, sum.otherBytes / 1024.0 / n,
                (sum.stateBytes + sum.renderStateBytes + sum.constantBytes + sum.dataBytes + sum.textureBytes + sum.drawBytes + sum.otherBytes) /
                    1024.0 / n);
    if (bench.unknownObjects) std::printf("note: %u bindings to objects the capture does not hold (bound to a dummy)\n", bench.unknownObjects);
    if (display && !png.empty())
    {
        const bool ok = cap::WritePngBgra(Narrow(png), bench.header.width, bench.header.height, image.data());
        std::printf("image of frame %u: %s%s\n", frames, Narrow(png).c_str(), ok ? "" : " (NOT written)");
    }
    gxcap::StopLiveMirror();
    if (display) display->Stop();
    link.Stop();
    return g_sink.failed ? 1 : 0;
}
