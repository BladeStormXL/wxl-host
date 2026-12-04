// The helpers of the native pass tests (NativePassTest.cpp, NativeComputePassTest.cpp, NativeFrameChunksTest.cpp): a
// pass as the terminal fills it, its chunk, a sink that keeps what it reads, and a reader of a chunk list.

#pragma once

#include <doctest/doctest.h>

#include "wxl/host/capture/NativePass.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/capture/Writer.hpp"
#include "wxl/host/protocol/GxSession.hpp"

#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace cap = wxl::host::capture;
namespace gm  = wxl::host::protocol::gxsession;

namespace wxl::host::capture::tests
{
    struct Pass
    {
        cap::NativePassRecord record{};
        cap::NativePassInput  inputs[cap::kNativePassMaxInputs]{};
        std::vector<uint8_t>  params;
        std::string           name;
        std::string           strings[cap::kNativePassMaxInputs];
    };

    inline Pass Sample()
    {
        Pass p;
        p.record.abi        = cap::kNativePassAbi;
        p.record.flags      = cap::kNativePassReadsScene | cap::kNativePassBlend;
        p.name              = "wxl-test/dummy.pass";
        p.record.nameBytes  = static_cast<uint32_t>(p.name.size());
        p.params            = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        p.record.paramBytes = static_cast<uint32_t>(p.params.size());
        p.record.inputCount = 2;
        p.record.rect[2]    = 640;
        p.record.rect[3]    = 480;
        p.record.target     = 0x1234;
        p.inputs[0]         = { cap::kNativeInputGxTexture, cap::kNativeSamplerLinearClamp, 0xAAAA0000ull };
        p.inputs[1]         = { cap::kNativeInputGxTexture, cap::kNativeSamplerPointWrap, 0xBBBB0000ull };
        return p;
    }

    inline std::vector<uint8_t> Chunk(const Pass& p)
    {
        cap::Writer      out;
        std::string_view strings[cap::kNativePassMaxInputs];
        for (uint32_t i = 0; i < cap::kNativePassMaxInputs; ++i) strings[i] = p.strings[i];
        cap::WriteNativePass(out, p.record, p.inputs, p.params.data(), p.name, strings);
        return out.Bytes();
    }

    struct Seen final : cap::StreamSink
    {
        std::vector<Pass>        passes;
        std::vector<std::string> refusals;
        uint32_t                 clears = 0;

        bool OnNativePass(const cap::NativePassView& v) override
        {
            Pass p;
            p.record = v.record;
            std::memcpy(p.inputs, v.inputs, sizeof p.inputs);
            if (v.params) p.params.assign(v.params, v.params + v.record.paramBytes);
            p.name = std::string(v.name);
            for (uint32_t i = 0; i < cap::kNativePassMaxInputs; ++i) p.strings[i] = std::string(v.strings[i]);
            passes.push_back(p);
            return true;
        }
        std::vector<cap::NativeFrameRecord> frames;
        std::vector<uint32_t>               tags;
        std::vector<cap::NativeEnvRecord>   envs;
        std::vector<std::vector<cap::NativePointLight>> lightLists;
        bool OnNativeFrame(const cap::NativeFrameRecord& f) override
        {
            frames.push_back(f);
            return true;
        }
        bool OnSceneTag(uint32_t tag) override
        {
            tags.push_back(tag);
            return true;
        }
        bool OnNativeEnv(const cap::NativeEnvRecord& env) override
        {
            envs.push_back(env);
            return true;
        }
        bool OnNativeLights(const cap::NativePointLight* lights, uint32_t count) override
        {
            lightLists.emplace_back(lights && count ? lights : nullptr, lights && count ? lights + count : nullptr);
            return true;
        }
        bool OnNativePassRefused(uint32_t, std::string_view why) override
        {
            refusals.emplace_back(why);
            return true;
        }
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    };

    /// Reads every chunk of @p bytes; false as soon as one is refused by ReadChunk.
    inline bool ReadAll(const std::vector<uint8_t>& bytes, cap::StreamSink& sink, std::string* error = nullptr)
    {
        cap::StreamState st;
        size_t           at = 0;
        while (at + sizeof(cap::ChunkHeader) <= bytes.size())
        {
            cap::ChunkHeader h{};
            std::memcpy(&h, bytes.data() + at, sizeof h);
            at += sizeof h;
            if (h.size > bytes.size() - at) return false;
            bool ended = false;
            if (!cap::ReadChunk(h, bytes.data() + at, st, sink, ended, error)) return false;
            at += (static_cast<size_t>(h.size) + 3u) & ~size_t(3);
        }
        return true;
    }

    inline std::vector<uint8_t> ClearChunk()
    {
        cap::Writer out;
        const size_t start = out.Begin(cap::kChunkClear);
        out.Put32(1);
        out.Put32(0xFF000000u);
        out.End(start);
        return out.Bytes();
    }

    /// The reason a chunk made of @p p is refused with ("" when read).
    inline std::string RefusalOf(const Pass& p, const std::vector<uint8_t>* raw = nullptr)
    {
        Seen s;
        REQUIRE(ReadAll(raw ? *raw : Chunk(p), s));
        if (!s.refusals.empty()) return s.refusals.front();
        CHECK(s.passes.size() == 1);
        return "";
    }
}
