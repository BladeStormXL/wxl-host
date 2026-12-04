// The rig of the capture bench (CaptureBench.cpp): a keyframe turned back into what the client's device held, played again
// through the capture's real entry points, and the sink that takes the live stream (the host model, the engine's display).

#pragma once

#include "CaptureBenchModel.hpp"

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
    };
    inline Sink g_sink;

    inline bool LiveWrite(void*, const void* data, uint32_t size)
    {
        g_sink.frameBytes += size;
        // Kept for the host model, read after the frame: the one copy the switch's ring makes too.
        const auto* b = static_cast<const uint8_t*>(data);
        g_sink.frame.insert(g_sink.frame.end(), b, b + size);
        if (g_sink.display) return g_sink.display->Write(data, size) || (g_sink.failed = true, false);
        return true;
    }
    inline void LiveEnd(void*, uint32_t frame, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t)
    {
        if (g_sink.display) g_sink.display->Submitted(frame);
    }

    inline std::string Narrow(const std::wstring& w)
    {
        std::string s;
        for (wchar_t c : w) s += c < 128 ? static_cast<char>(c) : '?';
        return s;
    }
}
