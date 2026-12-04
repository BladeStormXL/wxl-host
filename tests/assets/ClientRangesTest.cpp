// ClientFiles::ReadRanges and Layout (the engine reads a texture's header, then the mip levels it keeps): ranges of a
// file found as the client finds it are the bytes the whole file holds there, whatever the file's storage (sectors, one
// unit, plain, a patch folder, the game folder); a range outside the file refuses the call before anything is read; a
// texture laid out as a BLP is read header first, then one mip level, without the others.

#include "TinyMpq.hpp"
#include "wxl/host/assets/ClientFiles.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    constexpr uint32_t kSector = TinyMpq::kSectorBytes;

    struct RangeGame {
        std::filesystem::path root;
        std::filesystem::path data;
        std::unique_ptr<ClientFiles> files;

        RangeGame() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-client-ranges-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
        }
        ~RangeGame() {
            files.reset();
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }

        void Start(const std::vector<std::pair<std::string, int32_t>>& archives) {
            ClientFilesOptions options;
            options.basePath = root;
            auto started = ClientFiles::Start(options, {});
            REQUIRE(started);
            files = std::move(started.value());
            for (const auto& [path, priority] : archives) {
                REQUIRE_MESSAGE(files->OpenArchive(path, priority, 0), path);
            }
        }
    };

    void WriteBytes(const std::filesystem::path& path, std::string_view bytes) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    /// Text that compresses, with every third sector noise.
    std::string Content(size_t bytes, uint32_t seed) {
        std::mt19937 random(seed);
        std::string content;
        while (content.size() < bytes) {
            if ((content.size() / kSector) % 3 == 2) {
                content.push_back(static_cast<char>(random()));
            } else {
                content += "texel row " + std::to_string(content.size()) + "\n";
            }
        }
        content.resize(bytes);
        return content;
    }

    /// A BLP2 file as the 3.3.5a client reads one (wowdev BLP: "BLP2", type, compression, alpha depth, alpha type,
    /// has mips, width, height, 16 mip offsets, 16 mip sizes, then the palette and the levels): @p levels DXT1 levels of
    /// a square texture, each filled with its own byte.
    std::string Blp(uint32_t size, uint32_t levels) {
        std::string out(148, '\0');
        std::memcpy(out.data(), "BLP2", 4);
        const uint32_t type = 1;
        const uint8_t compression = 2, alphaDepth = 0, alphaType = 0, hasMips = 1;
        std::memcpy(out.data() + 4, &type, 4);
        out[8] = static_cast<char>(compression);
        out[9] = static_cast<char>(alphaDepth);
        out[10] = static_cast<char>(alphaType);
        out[11] = static_cast<char>(hasMips);
        std::memcpy(out.data() + 12, &size, 4);
        std::memcpy(out.data() + 16, &size, 4);
        out.resize(148 + 1024); // the palette, unused by DXT
        for (uint32_t level = 0; level < levels; ++level) {
            const uint32_t side = std::max(1u, size >> level);
            const uint32_t bytes = std::max(1u, (side + 3) / 4) * std::max(1u, (side + 3) / 4) * 8;
            const uint32_t offset = static_cast<uint32_t>(out.size());
            std::memcpy(out.data() + 20 + 4 * level, &offset, 4);
            std::memcpy(out.data() + 84 + 4 * level, &bytes, 4);
            out.append(bytes, static_cast<char>(0x40 + level));
        }
        return out;
    }

    uint32_t Word(const std::byte* at) {
        uint32_t value = 0;
        std::memcpy(&value, at, 4);
        return value;
    }

} // namespace

TEST_CASE("ranges of a file found as the client finds it are the bytes the whole file holds") {
    const std::string inSectors = Content(12 * kSector + 777, 1);
    const std::string oneUnit = Content(6 * kSector + 5, 2);
    const std::string plain = Content(3 * kSector + 1, 3);
    const std::string loose = Content(5 * kSector + 11, 4);
    const std::string disk = Content(2 * kSector + 3, 5);
    RangeGame game;
    TinyMpq common;
    common.AddInSectors("Textures\\Sectors.blp", inSectors);
    common.AddOneUnit("Textures\\Unit.blp", oneUnit);
    common.Add("Textures\\Plain.blp", plain);
    common.Write(game.data / "common.MPQ");
    WriteBytes(game.data / "Patch-Mine.MPQ" / "Textures" / "Loose.blp", loose);
    WriteBytes(game.root / "Disk.blp", disk);
    game.Start({{"Data\\Patch-Mine.MPQ", 64}, {"Data\\common.MPQ", 47}});

    struct Case {
        const char* name;
        const std::string* content;
        uint32_t flags;
        FileOrigin origin;
        uint32_t sectorBytes; ///< 0: one unit, 1: loose, otherwise the archive's sector
    };
    const Case cases[] = {
        {"textures/sectors.blp", &inSectors, 0, FileOrigin::Chain, kSector},
        {"TEXTURES\\UNIT.BLP", &oneUnit, 0, FileOrigin::Chain, 0},
        {"Textures\\Plain.blp", &plain, 0, FileOrigin::Chain, kSector},
        {"Textures\\Loose.blp", &loose, 0, FileOrigin::Chain, 1},
        {"Disk.blp", &disk, 1, FileOrigin::Disk, 1}, // flags & 3: the game folder's own files first
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        const std::string& content = *c.content;
        auto layout = game.files->Layout(c.name, c.flags);
        REQUIRE_MESSAGE(layout, (layout ? "" : layout.error().what));
        CHECK(layout.value().size == content.size());
        CHECK(layout.value().origin == c.origin);
        CHECK(layout.value().sectorBytes == c.sectorBytes);

        // Several ranges in one call: the start, one crossing a sector boundary, the end, an empty one, the start again.
        const size_t size = content.size();
        struct Want {
            uint64_t offset;
            size_t count;
        };
        const Want wants[] = {{0, 148}, {kSector - 3, kSector + 6}, {size - 17, 17}, {size, 0}, {0, 1}, {size / 2, size - size / 2}};
        std::vector<std::vector<std::byte>> buffers;
        std::vector<FileRange> ranges;
        for (const Want& w : wants) {
            buffers.emplace_back(w.count + 2, std::byte{0x5A});
        }
        for (size_t i = 0; i < std::size(wants); ++i) {
            ranges.push_back({wants[i].offset, std::span(buffers[i]).subspan(1, wants[i].count)});
        }
        FileLayout seen;
        auto read = game.files->ReadRanges(c.name, ranges, c.flags, &seen);
        REQUIRE_MESSAGE(read, (read ? "" : read.error().what));
        size_t total = 0;
        for (size_t i = 0; i < std::size(wants); ++i) {
            CAPTURE(i);
            total += wants[i].count;
            CHECK(std::memcmp(buffers[i].data() + 1, content.data() + wants[i].offset, wants[i].count) == 0);
            CHECK(buffers[i].front() == std::byte{0x5A});
            CHECK(buffers[i].back() == std::byte{0x5A});
        }
        CHECK(read.value() == total);
        CHECK(seen.size == content.size());
    }
    CHECK(game.files->OpenFileCount() == 0); // nothing stays open
}

TEST_CASE("a range outside the file refuses the whole call before anything is read") {
    const std::string content = Content(4 * kSector, 6);
    RangeGame game;
    TinyMpq common;
    common.AddInSectors("File.bin", content);
    common.Write(game.data / "common.MPQ");
    game.Start({{"Data\\common.MPQ", 47}});

    std::vector<std::byte> first(16, std::byte{0x5A});
    std::vector<std::byte> second(16, std::byte{0x5A});
    const std::vector<std::byte> untouched = first;
    const FileRange past[] = {{0, first}, {content.size() - 8, second}};
    auto refused = game.files->ReadRanges("File.bin", past);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().code == error::kHandleEof);
    CHECK(first == untouched); // the valid range before it was not read either
    const FileRange wrapping[] = {{UINT64_MAX - 4, second}};
    CHECK(game.files->ReadRanges("File.bin", wrapping).error().code == error::kHandleEof);
    const FileRange absentRange[] = {{0, first}};
    CHECK(game.files->ReadRanges("No\\Such.blp", absentRange).error().code == error::kFileNotFound);
    CHECK(game.files->Layout("No\\Such.blp").error().code == error::kFileNotFound);
    // No range at all: the lookup only.
    auto none = game.files->ReadRanges("File.bin", {});
    REQUIRE(none);
    CHECK(none.value() == 0);
}

TEST_CASE("a texture is read header first, then the one mip level wanted, without the others") {
    const std::string blp = Blp(256, 9);
    RangeGame game;
    TinyMpq common;
    common.AddInSectors("Textures\\Wall.blp", blp);
    common.Write(game.data / "common.MPQ");
    game.Start({{"Data\\common.MPQ", 47}});

    std::vector<std::byte> header(148);
    const FileRange head[] = {{0, header}};
    FileLayout layout;
    REQUIRE(game.files->ReadRanges("Textures\\Wall.blp", head, 0, &layout));
    CHECK(std::memcmp(header.data(), "BLP2", 4) == 0);
    CHECK(layout.sectorBytes == kSector);
    // Level 2 (64 x 64 DXT1: 2 048 bytes), where the header says it is.
    const uint32_t offset = Word(header.data() + 20 + 4 * 2);
    const uint32_t bytes = Word(header.data() + 84 + 4 * 2);
    CHECK(bytes == 16u * 16u * 8u);
    std::vector<std::byte> level(bytes);
    const FileRange mip[] = {{offset, level}};
    REQUIRE(game.files->ReadRanges("Textures\\Wall.blp", mip));
    CHECK(std::all_of(level.begin(), level.end(), [](std::byte b) { return b == std::byte{0x42}; }));
    // The two smallest levels and the header again in one call: one open of the file inside the archive.
    std::vector<std::byte> small7(Word(header.data() + 84 + 4 * 7)), small8(Word(header.data() + 84 + 4 * 8)), again(148);
    const FileRange tail[] = {{Word(header.data() + 20 + 4 * 7), small7}, {Word(header.data() + 20 + 4 * 8), small8}, {0, again}};
    REQUIRE(game.files->ReadRanges("Textures\\Wall.blp", tail));
    CHECK(small7[0] == std::byte{0x47});
    CHECK(small8[0] == std::byte{0x48});
    CHECK(again == header);
}
