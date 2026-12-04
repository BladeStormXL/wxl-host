// The native pass chunk (wxl/host/capture/NativePass.hpp) in both architectures: what the terminal writes is what
// the engine reads, a chunk that breaks a rule is refused with its reason and never stops the stream, a reader that does
// not know the chunk (the StreamSink's defaults, an id it has no case for) reads on, and StreamControl is version 5.
// The compute passes are in NativeComputePassTest.cpp, the frame-level chunks in NativeFrameChunksTest.cpp, the
// helpers in NativePassTestSupport.hpp.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "NativePassTestSupport.hpp"

#include "wxl/host/capture/NativePass.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/capture/Writer.hpp"
#include "wxl/host/protocol/GxSession.hpp"

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

using namespace wxl::host::capture::tests;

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
