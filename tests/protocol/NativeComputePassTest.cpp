// The native compute passes and their volumes (wxl/host/capture/NativePass.hpp, wxl.gxnative version 2 and later), and
// the files and shared volumes named by strings after the pass's name with the newer flags: written, read, and refused
// when they break a rule. Part of the native pass test (NativePassTest.cpp).

#include <doctest/doctest.h>

#include "NativePassTestSupport.hpp"

#include "wxl/host/capture/NativePass.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/capture/Writer.hpp"

#include <cstring>
#include <vector>

using namespace wxl::host::capture::tests;

TEST_CASE("native pass: a compute pass and its volumes are read, and their rules hold")
{
    auto Compute = [] {
        Pass p              = Sample();
        p.record.flags      = cap::kNativePassCompute | cap::kNativePassReadsDepth;
        p.record.target     = 0;
        p.record.rect[0]    = 20;
        p.record.rect[1]    = 12;
        p.record.rect[2]    = 128;
        p.record.rect[3]    = 0;
        p.record.inputCount = 3;
        p.inputs[0]         = { cap::kNativeInputVolume, cap::kNativeSamplerStorage, cap::NativeVolumeId(2, cap::kNativeVolumeRgba16f, 160, 90, 128) };
        p.inputs[1]         = { cap::kNativeInputVolume, cap::kNativeSamplerLinearWrap, cap::NativeVolumeId(1, cap::kNativeVolumeRgba8, 64, 64, 64) };
        p.inputs[2]         = { cap::kNativeInputGxTexture, cap::kNativeSamplerLinearClamp, 0xAAAA0000ull };
        return p;
    };
    {
        const Pass p = Compute();
        Seen       s;
        REQUIRE(ReadAll(Chunk(p), s));
        REQUIRE(s.passes.size() == 1);
        CHECK(s.refusals.empty());
        const cap::NativeVolumeShape v = cap::NativeVolumeOf(s.passes[0].inputs[0].id);
        CHECK(v.number == 2);
        CHECK(v.format == cap::kNativeVolumeRgba16f);
        CHECK(v.width == 160);
        CHECK(v.height == 90);
        CHECK(v.depth == 128);
        CHECK(cap::NativeVolumeTexelBytes(v.format) == 8);
        CHECK(s.passes[0].record.rect[2] == 128);
    }
    // The public header's packing (WXL_GXNATIVE_VOLUME low word, WXL_GXNATIVE_VOLUME_SIZE high word) is NativeVolumeId's.
    {
        const uint32_t low  = (cap::kNativeVolumeRg16f << 8) | 200u;
        const uint32_t high = (1023u << 22) | (2047u << 11) | 2047u;
        const cap::NativeVolumeShape v = cap::NativeVolumeOf((static_cast<uint64_t>(high) << 32) | low);
        CHECK(v.number == 200);
        CHECK(v.width == 2047);
        CHECK(v.height == 2047);
        CHECK(v.depth == 1023);
        CHECK(cap::NativeVolumeId(200, cap::kNativeVolumeRg16f, 2047, 2047, 1023) == ((static_cast<uint64_t>(high) << 32) | low));
    }
    {
        Pass p = Compute();
        p.record.flags |= cap::kNativePassBlend;
        CHECK(RefusalOf(p) == "a compute pass that reads the scene or blends");
    }
    {
        Pass p          = Compute();
        p.record.target = 0x1234;
        CHECK(RefusalOf(p) == "a compute pass with a target");
    }
    {
        Pass p           = Compute();
        p.record.rect[1] = 0;
        CHECK(RefusalOf(p) == "a compute pass's groups not 1 to 65535 each");
    }
    {
        Pass p           = Compute();
        p.record.rect[3] = 1;
        CHECK(RefusalOf(p) == "a compute pass's fourth group count not 0");
    }
    {
        Pass p        = Compute();
        p.inputs[0].id = cap::NativeVolumeId(0, cap::kNativeVolumeRgba16f, 4, 4, 4);
        CHECK(RefusalOf(p) == "a volume numbered 0");
    }
    {
        Pass p        = Compute();
        p.inputs[0].id = cap::NativeVolumeId(3, 9, 4, 4, 4);
        CHECK(RefusalOf(p) == "a volume of an unknown format");
    }
    {
        Pass p        = Compute();
        p.inputs[0].id = cap::NativeVolumeId(3, cap::kNativeVolumeR32f, 4, 0, 4);
        CHECK(RefusalOf(p) == "a volume of an empty size");
    }
    {
        // By address past the sixth input.
        Pass p              = Compute();
        p.record.inputCount = 7;
        for (uint32_t i = 0; i < 7; ++i)
            p.inputs[i] = { cap::kNativeInputVolume, i == 6 ? cap::kNativeSamplerStorage : cap::kNativeSamplerLinearClamp,
                            cap::NativeVolumeId(10 + i, cap::kNativeVolumeR32f, 4, 4, 4) };
        CHECK(RefusalOf(p) == "a volume by address past the sixth input");
    }
    {
        Pass p        = Compute();
        p.inputs[1].id = cap::NativeVolumeId(2, cap::kNativeVolumeRgba16f, 160, 90, 128);  // input 0's volume, sampled
        CHECK(RefusalOf(p) == "a volume both by address and sampled in one pass");
    }
    {
        // A GX texture is never by address.
        Pass p             = Compute();
        p.inputs[2].sampler = cap::kNativeSamplerStorage;
        CHECK(RefusalOf(p) == "unknown sampler");
    }
    {
        // A pixel pass may sample a volume.
        Pass p              = Sample();
        p.record.target     = 0;
        p.inputs[1]         = { cap::kNativeInputVolume, cap::kNativeSamplerLinearClamp, cap::NativeVolumeId(3, cap::kNativeVolumeRgba16f, 160, 90, 128) };
        CHECK(RefusalOf(p).empty());
    }
}

TEST_CASE("native pass: files and shared volumes named by strings after the name, the new flags, and their rules")
{
    auto WithStrings = [] {
        Pass p              = Sample();
        p.record.flags      = cap::kNativePassReadsScene | cap::kNativePassLinearDepth | cap::kNativePassHistory;
        p.record.inputCount = 4;
        p.strings[1]        = "world/maps/2863/2863_mist_ground.ktx2";
        p.strings[2]        = "wxl-modern-adt:2";
        p.inputs[1]         = { cap::kNativeInputFile, cap::kNativeSamplerLinearWrap, cap::NativeStringInputId(static_cast<uint32_t>(p.strings[1].size())) };
        p.inputs[2]         = { cap::kNativeInputSharedVolume, cap::kNativeSamplerStorage,
                                cap::NativeStringInputId(static_cast<uint32_t>(p.strings[2].size()), 0x12345678u) };
        p.inputs[3]         = { cap::kNativeInputVolume, cap::kNativeSamplerPointClamp, cap::NativeVolumeId(1, cap::kNativeVolumeR32f, 8, 8, 1) };
        return p;
    };
    {
        const Pass p = WithStrings();
        const std::vector<uint8_t> bytes = Chunk(p);
        cap::ChunkHeader h{};
        std::memcpy(&h, bytes.data(), sizeof h);
        CHECK(h.size == sizeof(cap::NativePassRecord) + 4 * sizeof(cap::NativePassInput) + 12 + 19 + 37 + 16);
        Seen s;
        REQUIRE(ReadAll(bytes, s));
        REQUIRE(s.passes.size() == 1);
        CHECK(s.refusals.empty());
        const Pass& r = s.passes[0];
        CHECK(r.record.flags == p.record.flags);
        CHECK(r.name == "wxl-test/dummy.pass");
        CHECK(r.strings[0].empty());
        CHECK(r.strings[1] == "world/maps/2863/2863_mist_ground.ktx2");
        CHECK(r.strings[2] == "wxl-modern-adt:2");
        CHECK(r.strings[3].empty());
        CHECK((r.inputs[2].id >> 32) == 0x12345678u);
    }
    for (const char* path : { "World/x.ktx2", "../x.ktx2", "a//b", "a\b", "/a" })
    {
        Pass p       = WithStrings();
        p.strings[1] = path;
        p.inputs[1].id = cap::NativeStringInputId(static_cast<uint32_t>(p.strings[1].size()));
        CHECK_MESSAGE(RefusalOf(p) == "a file's path not made of segments of a-z 0-9 . _ - split by '/'", path);
    }
    for (const char* name : { "wxl-modern-adt", "wxl-modern-adt:0", "wxl-modern-adt:256", ":2", "Adt:2", "adt:02", "adt:2x" })
    {
        Pass p       = WithStrings();
        p.strings[2] = name;
        p.inputs[2].id = cap::NativeStringInputId(static_cast<uint32_t>(p.strings[2].size()));
        CHECK_MESSAGE(RefusalOf(p) == "a shared volume's name not \"<extension>:<1 to 255>\"", name);
    }
    {
        Pass p = WithStrings();
        p.inputs[1].id |= 1ull << 32;  // a file with a size
        CHECK(RefusalOf(p) == "a file input with a size");
    }
    {
        Pass p = WithStrings();
        p.inputs[1].sampler = cap::kNativeSamplerStorage;
        CHECK(RefusalOf(p) == "unknown sampler (a file is sampled)");
    }
    {
        // A string's length says more bytes than the chunk holds.
        Pass p = WithStrings();
        std::vector<uint8_t> raw = Chunk(p);
        cap::ChunkHeader h{};
        std::memcpy(&h, raw.data(), sizeof h);
        h.size -= 4;
        std::memcpy(raw.data(), &h, sizeof h);
        CHECK(RefusalOf(p, &raw) == "chunk shorter than its counts");
    }
}
