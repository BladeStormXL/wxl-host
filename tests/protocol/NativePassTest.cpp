// The native pass chunk (wxl/host/capture/NativePass.hpp) in both architectures: what the terminal writes is what
// the engine reads, a chunk that breaks a rule is refused with its reason and never stops the stream, a reader that does
// not know the chunk (the StreamSink's defaults, an id it has no case for) reads on, and StreamControl is version 5.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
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

namespace
{
    struct Pass
    {
        cap::NativePassRecord record{};
        cap::NativePassInput  inputs[cap::kNativePassMaxInputs]{};
        std::vector<uint8_t>  params;
        std::string           name;
        std::string           strings[cap::kNativePassMaxInputs];
    };

    Pass Sample()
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

    std::vector<uint8_t> Chunk(const Pass& p)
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
    bool ReadAll(const std::vector<uint8_t>& bytes, cap::StreamSink& sink, std::string* error = nullptr)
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

    std::vector<uint8_t> ClearChunk()
    {
        cap::Writer out;
        const size_t start = out.Begin(cap::kChunkClear);
        out.Put32(1);
        out.Put32(0xFF000000u);
        out.End(start);
        return out.Bytes();
    }

    /// The reason a chunk made of @p p is refused with ("" when read).
    std::string RefusalOf(const Pass& p, const std::vector<uint8_t>* raw = nullptr)
    {
        Seen s;
        REQUIRE(ReadAll(raw ? *raw : Chunk(p), s));
        if (!s.refusals.empty()) return s.refusals.front();
        CHECK(s.passes.size() == 1);
        return "";
    }
}

TEST_CASE("native pass: the bytes the terminal writes are the pass the engine reads")
{
    const Pass                 p     = Sample();
    const std::vector<uint8_t> bytes = Chunk(p);
    cap::ChunkHeader           h{};
    std::memcpy(&h, bytes.data(), sizeof h);
    CHECK(h.id == cap::kChunkNativePass);
    CHECK(h.size == sizeof(cap::NativePassRecord) + 2 * sizeof(cap::NativePassInput) + 12 + 19);
    CHECK(bytes.size() % 4 == 0);
    // The parameters start 16-byte aligned in the body.
    CHECK((sizeof(cap::NativePassRecord) + 2 * sizeof(cap::NativePassInput)) % 16 == 0);

    Seen s;
    REQUIRE(ReadAll(bytes, s));
    REQUIRE(s.passes.size() == 1);
    CHECK(s.refusals.empty());
    const Pass& r = s.passes[0];
    CHECK(std::memcmp(&r.record, &p.record, sizeof r.record) == 0);
    CHECK(std::memcmp(r.inputs, p.inputs, 2 * sizeof(cap::NativePassInput)) == 0);
    CHECK(r.params == p.params);
    CHECK(r.name == "wxl-test/dummy.pass");
}

TEST_CASE("native pass: no parameters, no input, the whole back buffer")
{
    Pass p;
    p.record.abi       = cap::kNativePassAbi;
    p.name             = "grade";
    p.record.nameBytes = 5;
    Seen s;
    REQUIRE(ReadAll(Chunk(p), s));
    REQUIRE(s.passes.size() == 1);
    CHECK(s.passes[0].params.empty());
    CHECK(s.passes[0].name == "grade");
    CHECK(s.passes[0].record.target == 0);
}

TEST_CASE("native pass: a chunk that breaks a rule is refused with its reason, and the stream reads on")
{
    {
        Pass p = Sample();
        p.record.abi = 2;
        CHECK(RefusalOf(p) == "unknown record version (abi)");
    }
    {
        Pass p = Sample();
        p.record.flags |= 0x100;
        CHECK(RefusalOf(p) == "unknown flags");
    }
    {
        Pass p = Sample();
        p.record.reserved = 1;
        CHECK(RefusalOf(p) == "reserved word not 0");
    }
    {
        Pass p = Sample();
        p.params.push_back(13);
        p.record.paramBytes = 13;
        CHECK(RefusalOf(p) == "parameters not a multiple of 4 bytes");
    }
    {
        Pass p = Sample();
        p.params.assign(4100, 0);
        p.record.paramBytes = 4100;
        CHECK(RefusalOf(p) == "parameters larger than 4096 bytes");
    }
    {
        Pass p = Sample();
        p.name             = "Grade";
        p.record.nameBytes = 5;
        CHECK(RefusalOf(p) == "name not made of segments of a-z 0-9 . _ - split by '/' (none empty, '.' or '..')");
    }
    // The name leads to a file: it never leaves the programs' folders.
    for (const char* name : { "../grade", "ext/../grade", "/grade", "ext/", "ext//grade", "./grade", "ext\\grade", "ext/..." })
    {
        Pass p = Sample();
        p.name             = name;
        p.record.nameBytes = static_cast<uint32_t>(p.name.size());
        CHECK_MESSAGE(RefusalOf(p) == "name not made of segments of a-z 0-9 . _ - split by '/' (none empty, '.' or '..')", name);
    }
    {
        Pass p = Sample();
        p.name.assign(128, 'a');
        p.record.nameBytes = 128;
        CHECK(RefusalOf(p) == "name empty or longer than 127 bytes");
    }
    {
        // The longest name, with its extension: read.
        Pass p = Sample();
        p.name = "wxl-modern-adt/" + std::string(127 - 15, 'g');
        p.record.nameBytes = 127;
        CHECK(RefusalOf(p).empty());
    }
    {
        Pass p = Sample();
        // A file named by no string (its id's length 0).
        p.inputs[1].kind = cap::kNativeInputFile;
        p.inputs[1].id   = 0;
        CHECK(RefusalOf(p) == "a file's path or a shared volume's name empty or longer than 127 bytes");
    }
    {
        Pass p = Sample();
        p.inputs[0].sampler = cap::kNativeSamplerCount;
        CHECK(RefusalOf(p) == "unknown sampler");
    }
    {
        Pass p = Sample();
        p.inputs[0].id = 0;
        CHECK(RefusalOf(p) == "input without a texture");
    }
    {
        Pass p = Sample();
        p.record.rect[2] = 0;  // x1 0 while y1 is 480: neither the whole target nor a rectangle
        CHECK(RefusalOf(p) == "rectangle empty or negative");
    }
    {
        // The counts say more bytes than the chunk holds, then fewer.
        const Pass           p   = Sample();
        std::vector<uint8_t> raw = Chunk(p);
        cap::ChunkHeader     h{};
        std::memcpy(&h, raw.data(), sizeof h);
        h.size -= 4;
        std::memcpy(raw.data(), &h, sizeof h);
        CHECK(RefusalOf(p, &raw) == "chunk shorter than its counts");
        h.size += 8;
        std::memcpy(raw.data(), &h, sizeof h);
        raw.resize(raw.size() + 4, 0);
        CHECK(RefusalOf(p, &raw) == "chunk longer than its counts");
    }
    {
        cap::Writer out;
        const size_t start = out.Begin(cap::kChunkNativePass);
        out.Put32(cap::kNativePassAbi);
        out.End(start);
        CHECK(RefusalOf(Sample(), &out.Bytes()) == "chunk shorter than its record");
    }

    // Between two clears: the refused pass is skipped, both clears are read.
    Pass bad = Sample();
    bad.record.abi = 9;
    std::vector<uint8_t> stream = ClearChunk();
    const auto           mid = Chunk(bad);
    stream.insert(stream.end(), mid.begin(), mid.end());
    const auto tail = ClearChunk();
    stream.insert(stream.end(), tail.begin(), tail.end());
    Seen s;
    REQUIRE(ReadAll(stream, s));
    CHECK(s.clears == 2);
    CHECK(s.passes.empty());
    CHECK(s.refusals.size() == 1);
}

TEST_CASE("native pass: a reader that does not know the chunk reads on")
{
    // The defaults of StreamSink (a sink that overrides only OnClear): the pass and a refused one, between two clears.
    struct Old final : cap::StreamSink
    {
        uint32_t clears = 0;
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    } old;
    Pass bad = Sample();
    bad.record.abi = 9;
    std::vector<uint8_t> stream = ClearChunk();
    for (const auto& part : { Chunk(Sample()), Chunk(bad), ClearChunk() }) stream.insert(stream.end(), part.begin(), part.end());
    REQUIRE(ReadAll(stream, old));
    CHECK(old.clears == 2);

    // A reader without the chunk's case takes it as an unknown id: ReadChunk's default.
    std::vector<uint8_t> unknown = Chunk(Sample());
    const uint32_t       other   = cap::FourCc('N', 'P', 'A', 'Z');
    std::memcpy(unknown.data(), &other, sizeof other);
    const auto clear = ClearChunk();
    unknown.insert(unknown.end(), clear.begin(), clear.end());
    Seen s;
    REQUIRE(ReadAll(unknown, s));
    CHECK(s.passes.empty());
    CHECK(s.refusals.empty());
    CHECK(s.clears == 1);
}

TEST_CASE("native pass: a .gxcap that holds one is read whole (wxl-host-gx-replay's path)")
{
    cap::FileHeader header{};
    header.magic      = cap::kMagic;
    header.version    = cap::kVersion;
    header.headerSize = sizeof header;
    header.width      = 64;
    header.height     = 32;
    std::vector<uint8_t> file(sizeof header);
    std::memcpy(file.data(), &header, sizeof header);
    for (const auto& part : { ClearChunk(), Chunk(Sample()) }) file.insert(file.end(), part.begin(), part.end());
    cap::Writer end;
    const size_t at = end.Begin(cap::kChunkEnd);
    end.PutRecord(cap::EndRecord{});
    end.End(at);
    file.insert(file.end(), end.Bytes().begin(), end.Bytes().end());
    Seen        s;
    std::string error;
    REQUIRE_MESSAGE(cap::ReadStream(file.data(), file.size(), s, &error), error);
    CHECK(s.clears == 1);
    CHECK(s.passes.size() == 1);
}

TEST_CASE("native pass: StreamControl version 5 carries the passes' setting and layout")
{
    CHECK(gm::kStreamVersion == 5);
    gm::StreamControl c;
    gm::InitStream(c);
    CHECK(c.version == 5);
    CHECK(c.nativePasses == 0);
    CHECK(c.nativePassAbi == 0);  // the terminal writes it (SwitchDisplay::MakeStream)
    CHECK(offsetof(gm::StreamControl, nativePassAbi) + sizeof(uint32_t) <= gm::kHeaderBytes);
    CHECK(offsetof(gm::StreamControl, nativePasses) > offsetof(gm::StreamControl, alphaTestVariantsOff));
}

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

TEST_CASE("native frame block: written, read, and refused when it breaks a rule")
{
    cap::NativeFrameRecord f{};
    f.abi         = cap::kNativeFrameAbi;
    f.event       = cap::kNativeFrameWorldBegin;
    f.clientFrame = 77;
    f.flags       = cap::kNativeFrameWorld;
    f.seconds     = 7200.123456789;  // past 3600 s: never wrapped
    f.deltaSeconds = 0.016f;
    // A view: the eye at (3, -4, 5), WoW's axes turned (x forward, z up) to row vectors.
    const float rot[9] = { 0, 0, 1, -1, 0, 0, 0, 1, 0 };
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) f.view[i * 4 + j] = rot[i * 3 + j];
    const float eye[3] = { 3, -4, 5 };
    for (int j = 0; j < 3; ++j) f.view[12 + j] = -(eye[0] * rot[0 * 3 + j] + eye[1] * rot[1 * 3 + j] + eye[2] * rot[2 * 3 + j]);
    f.view[15] = 1;
    f.projection[0] = 1.104f, f.projection[5] = 1.9626f, f.projection[10] = 1.000286f, f.projection[11] = 1, f.projection[14] = -0.2001f;
    const float vp[6] = { 0, 1, 0, 1, 0, 0.94f };
    std::memcpy(f.viewport, vp, sizeof vp);
    cap::NativeEyeOf(f.view, f.camera);
    CHECK(f.camera[0] == doctest::Approx(3.0f));
    CHECK(f.camera[1] == doctest::Approx(-4.0f));
    CHECK(f.camera[2] == doctest::Approx(5.0f));
    CHECK(cap::NativeFrameInvalid(f) == nullptr);

    cap::Writer out;
    cap::WriteNativeFrame(out, f);
    const std::vector<uint8_t> clear = ClearChunk();
    std::vector<uint8_t>       bytes = out.Bytes();
    bytes.insert(bytes.end(), clear.begin(), clear.end());
    Seen s;
    REQUIRE(ReadAll(bytes, s));
    REQUIRE(s.frames.size() == 1);
    CHECK(std::memcmp(&s.frames[0], &f, sizeof f) == 0);
    CHECK(s.frames[0].seconds == 7200.123456789);
    CHECK(s.clears == 1);

    auto refused = [&](cap::NativeFrameRecord bad) {
        cap::Writer w;
        cap::WriteNativeFrame(w, bad);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.frames.empty());
        return r.refusals.empty() ? std::string() : r.refusals.front();
    };
    cap::NativeFrameRecord b = f;
    b.event = 3;
    CHECK(refused(b) == "unknown frame block event");
    b = f;
    b.viewport[5] = 1.5f;
    CHECK(refused(b) == "a frame block's depth range empty or outside 0..1");
    b = f;
    b.view[3] = std::numeric_limits<float>::quiet_NaN();
    CHECK(refused(b) == "a frame block's matrix not finite");
    b = f;
    b.flags = 2;
    CHECK(refused(b) == "unknown frame block flags");

    // A reader without the chunk's case reads on: OnNativeFrame's default.
    struct Old final : cap::StreamSink
    {
        uint32_t clears = 0;
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    } old;
    REQUIRE(ReadAll(bytes, old));
    CHECK(old.clears == 1);
}

TEST_CASE("SceneFrame v4 chunks: STAG, NENV, NLGT round-trip, validation, and backward-compatible skipping")
{
    cap::Writer out;
    cap::WriteSceneTag(out, cap::kSceneTagTerrain);
    cap::WriteSceneTag(out, cap::kSceneTagWmo | cap::kSceneTagIndoorBit);

    cap::NativeEnvRecord env{};
    env.abi          = cap::kNativeEnvAbi;
    env.flags        = cap::kNativeEnvValid | cap::kNativeEnvFromRetailLight | cap::kNativeEnvHasOverrideSun;
    env.sunDir[0]    = 0.0f;
    env.sunDir[1]    = 0.6f;
    env.sunDir[2]    = 0.8f;
    env.sunDir[3]    = 0.8f;
    env.sunColor[0]  = 1.0f;
    env.sunColor[1]  = 0.9f;
    env.sunColor[2]  = 0.7f;
    env.sunColor[3]  = 1.25f;
    env.skyTop[2]    = 0.45f;
    env.skybox[0]    = 12345u;
    env.skybox[1]    = 67890u;
    env.skybox[2]    = 3u;
    env.skybox[3]    = env.flags;
    CHECK(cap::NativeEnvInvalid(env) == nullptr);
    cap::WriteNativeEnv(out, env);

    cap::NativePointLight lights[2]{};
    lights[0] = { { 10.0f, 20.0f, 30.0f }, 15.0f, { 1.0f, 0.5f, 0.1f }, 2.5f, 1u, { 0, 0, 0 } };
    lights[1] = { { -5.0f, 2.0f, 8.0f }, 25.0f, { 0.2f, 0.4f, 1.0f }, 1.2f, 2u, { 0, 0, 0 } };
    cap::WriteNativeLights(out, lights, 2);

    const std::vector<uint8_t> clear = ClearChunk();
    std::vector<uint8_t>       bytes = out.Bytes();
    bytes.insert(bytes.end(), clear.begin(), clear.end());

    Seen s;
    REQUIRE(ReadAll(bytes, s));
    CHECK(s.refusals.empty());
    REQUIRE(s.tags.size() == 2);
    CHECK(s.tags[0] == cap::kSceneTagTerrain);
    CHECK(s.tags[1] == (cap::kSceneTagWmo | cap::kSceneTagIndoorBit));
    REQUIRE(s.envs.size() == 1);
    CHECK(std::memcmp(&s.envs[0], &env, sizeof env) == 0);
    REQUIRE(s.lightLists.size() == 1);
    REQUIRE(s.lightLists[0].size() == 2);
    CHECK(std::memcmp(s.lightLists[0].data(), lights, sizeof lights) == 0);
    CHECK(s.clears == 1);

    // Invalid env / lights chunks are refused cleanly without stopping the stream.
    {
        cap::NativeEnvRecord badEnv = env;
        badEnv.sunDir[0]            = std::numeric_limits<float>::quiet_NaN();
        cap::Writer w;
        cap::WriteNativeEnv(w, badEnv);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.envs.empty());
        REQUIRE(r.refusals.size() == 1);
        CHECK(r.refusals[0] == "environment block float not finite");
    }
    {
        cap::Writer            w;
        cap::NativeLightsHeader hdr{ cap::kNativeLightsAbi, cap::kNativeLightsMaxCount + 1u, { 0, 0 } };
        const size_t           st = w.Begin(cap::kChunkNativeLights);
        w.PutRecord(hdr);
        w.End(st);
        Seen r;
        REQUIRE(ReadAll(w.Bytes(), r));
        CHECK(r.lightLists.empty());
        REQUIRE(r.refusals.size() == 1);
        CHECK(r.refusals[0] == "lights chunk exceeds maximum count");
    }

    // A sink with default no-op handlers skips STAG/NENV/NLGT seamlessly.
    struct Old final : cap::StreamSink
    {
        uint32_t clears = 0;
        bool OnClear(uint32_t, uint32_t) override
        {
            ++clears;
            return true;
        }
    } old;
    REQUIRE(ReadAll(bytes, old));
    CHECK(old.clears == 1);
}
