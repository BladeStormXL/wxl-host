// Reading a part of a file (FileSystem::ReadRangeInto), from archives made by the test (TinyMpq.hpp):
// a range is the same bytes as the whole file however the file is stored, several threads fill one
// buffer with the ranges of one file, and a range that is not inside its file, a file above the limit
// or a sector table that lies is refused without harm.

#include "wxl/host/assets/FileSystem.hpp"

#include "wxl/host/assets/Core.hpp"
#include "TinyMpq.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <ostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    constexpr int64_t kOutOfRange = 38;
    constexpr int64_t kTooLarge = 223;
    constexpr uint32_t kSector = TinyMpq::kSectorBytes;
    constexpr size_t kGiB = size_t{1} << 30;

    /// A data folder with the three required archives; the test fills common.MPQ and, when it wants
    /// loose files, the folder patch-M.MPQ.
    struct RangeData {
        std::filesystem::path root;
        std::filesystem::path data;

        RangeData() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-range-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
            TinyMpq locale;
            locale.Add("Locale.txt", "locale");
            locale.Write(data / "enUS" / "locale-enUS.MPQ");
            TinyMpq speech;
            speech.Add("Speech.txt", "speech");
            speech.Write(data / "enUS" / "speech-enUS.MPQ");
        }
        ~RangeData() {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }

        void WriteLoose(std::string_view name, std::string_view content) const {
            const std::filesystem::path path = data / "patch-M.MPQ" / name;
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path, std::ios::binary).write(content.data(), static_cast<std::streamsize>(content.size()));
        }

        [[nodiscard]] std::unique_ptr<FileSystem> Mount(const MountLimits& limits = {}) const {
            MountOptions options;
            options.dataFolder = data;
            options.locale = "enUS";
            options.limits = limits;
            auto mounted = FileSystem::Mount(options, 1, {});
            REQUIRE_MESSAGE(mounted, (mounted ? "" : mounted.error().what));
            return std::move(mounted).value();
        }
    };

    /// @p bytes of content no two sectors of which are alike: lines of text that compress well, and
    /// every third sector noise that does not (an archive stores such a sector as it is).
    std::string Content(size_t bytes, uint32_t seed) {
        std::mt19937 random(seed);
        std::string content;
        content.reserve(bytes + 64);
        while (content.size() < bytes) {
            if ((content.size() / kSector) % 3 == 2) {
                content.push_back(static_cast<char>(random()));
            } else {
                content += "record " + std::to_string(content.size()) + " of " + std::to_string(seed) + "\n";
            }
        }
        content.resize(bytes);
        return content;
    }

    struct Range {
        uint64_t offset;
        size_t count;
    };

    /// Ranges of a file of @p size bytes: its ends, single bytes, whole sectors, ranges that start and
    /// end inside a sector, and ranges that cross several.
    std::vector<Range> RangesOf(size_t size) {
        std::vector<Range> ranges = {{0, 0}, {0, size}, {size, 0}};
        const Range wanted[] = {{0, 1},
                                {0, kSector},
                                {kSector, kSector},
                                {kSector - 1, 2},
                                {1, 2 * kSector - 1},
                                {2 * kSector + 17, 3 * kSector + 5},
                                {3 * kSector, 5 * kSector},
                                {5, 7}};
        for (const Range& range : wanted) {
            if (range.offset + range.count <= size) {
                ranges.push_back(range);
            }
        }
        if (size > 0) {
            ranges.push_back({size - 1, 1});
            ranges.push_back({size / 2, size - size / 2});
        }
        return ranges;
    }

    void CheckRangesMatchWhole(const FileSystem& files, std::string_view path, std::string_view expected) {
        CAPTURE(path);
        auto whole = files.Read(path);
        REQUIRE_MESSAGE(whole, (whole ? "" : whole.error().what));
        REQUIRE(whole.value().text() == expected);
        for (const Range& range : RangesOf(expected.size())) {
            CAPTURE(range.offset);
            CAPTURE(range.count);
            // One byte more than asked on each side, to see that a range writes its own bytes only.
            std::vector<std::byte> buffer(range.count + 2, std::byte{0x5A});
            auto read = files.ReadRangeInto(path, range.offset, std::span(buffer).subspan(1, range.count));
            REQUIRE_MESSAGE(read, (read ? "" : read.error().what));
            CHECK(read.value() == range.count);
            CHECK(std::memcmp(buffer.data() + 1, expected.data() + range.offset, range.count) == 0);
            CHECK(buffer.front() == std::byte{0x5A});
            CHECK(buffer.back() == std::byte{0x5A});
        }
    }

} // namespace

TEST_CASE("a range of a file is the bytes the whole file holds there, however the file is stored") {
    const std::string inSectors = Content(10 * kSector + 1234, 1);
    const std::string exactSectors = Content(4 * kSector, 2);
    const std::string plain = Content(6 * kSector + 99, 3);
    const std::string oneUnit = Content(5 * kSector + 7, 4);
    const std::string small = "a few bytes";
    const std::string loose = Content(7 * kSector + 321, 5);

    RangeData temp;
    TinyMpq common;
    common.AddInSectors("Sectors.bin", inSectors);
    common.AddInSectors("Exact.bin", exactSectors);
    common.Add("Plain.bin", plain);
    common.AddOneUnit("OneUnit.bin", oneUnit);
    common.AddInSectors("Small.txt", small);
    common.AddInSectors("Empty.bin", "");
    common.Write(temp.data / "common.MPQ");
    temp.WriteLoose("Loose.bin", loose);
    const auto files = temp.Mount();

    CheckRangesMatchWhole(*files, "sectors.bin", inSectors);
    CheckRangesMatchWhole(*files, "exact.bin", exactSectors);
    CheckRangesMatchWhole(*files, "plain.bin", plain);
    CheckRangesMatchWhole(*files, "oneunit.bin", oneUnit);
    CheckRangesMatchWhole(*files, "small.txt", small);
    CheckRangesMatchWhole(*files, "empty.bin", "");
    CheckRangesMatchWhole(*files, "loose.bin", loose);

    // Where each is cut: an archive's sector, nowhere for one unit, anywhere for a loose file.
    CHECK(files->Info("sectors.bin").value().sectorBytes == kSector);
    CHECK(files->Info("plain.bin").value().sectorBytes == kSector);
    CHECK(files->Info("oneunit.bin").value().sectorBytes == 0);
    CHECK(files->Info("loose.bin").value().sectorBytes == 1);
    files->Enumerate("oneunit.bin", [](std::string_view, const FileInfo& info) { CHECK(info.sectorBytes == 0); });
    files->Enumerate("sect*", [](std::string_view, const FileInfo& info) { CHECK(info.sectorBytes == kSector); });
}

TEST_CASE("several threads fill one buffer with the ranges of one file") {
    const std::string content = Content(96 * kSector + 777, 6);
    RangeData temp;
    TinyMpq common;
    common.AddInSectors("Large.bin", content);
    common.Write(temp.data / "common.MPQ");
    temp.WriteLoose("LooseLarge.bin", content);
    const auto files = temp.Mount();

    for (const char* path : {"large.bin", "looselarge.bin"}) {
        CAPTURE(path);
        const FileInfo info = files->Info(path).value();
        REQUIRE(info.size == content.size());
        // Ranges of five sectors, so that the last one is short; more ranges than threads.
        const size_t rangeBytes = size_t{5} * kSector;
        const size_t rangeCount = (content.size() + rangeBytes - 1) / rangeBytes;
        std::vector<std::byte> buffer(content.size());
        std::atomic<size_t> next{0};
        std::atomic<int> failures{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&] {
                for (size_t i = next++; i < rangeCount; i = next++) {
                    const size_t offset = i * rangeBytes;
                    const size_t count = std::min(rangeBytes, content.size() - offset);
                    auto read = files->ReadRangeInto(path, offset, std::span(buffer).subspan(offset, count));
                    failures += (read && read.value() == count) ? 0 : 1;
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        CHECK(failures == 0);
        CHECK(std::memcmp(buffer.data(), content.data(), content.size()) == 0);
    }
}

TEST_CASE("a range that does not lie inside its file is refused, whatever the offset and the count") {
    const std::string content = Content(3 * kSector + 10, 7);
    RangeData temp;
    TinyMpq common;
    common.AddInSectors("Sectors.bin", content);
    common.AddOneUnit("OneUnit.bin", content);
    common.Add("Plain.bin", content);
    common.Write(temp.data / "common.MPQ");
    temp.WriteLoose("Loose.bin", content);
    const auto files = temp.Mount();

    constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
    const uint64_t size = content.size();
    // Offsets and counts whose sum passes the end, or wraps around 64 bits (or 32) back into the file.
    const Range outside[] = {{size, 1},
                             {size + 1, 0},
                             {size - 1, 2},
                             {0, static_cast<size_t>(size + 1)},
                             {kMax, 1},
                             {kMax, 0},
                             {kMax - 3, 16},
                             {uint64_t{1} << 32, 4},
                             {(uint64_t{1} << 32) + 5, 4},
                             {uint64_t{1} << 63, 8},
                             {1, size_t{1} << 40},
                             {0, (size_t{1} << 32) + 16}};
    std::vector<std::byte> buffer(size + 64, std::byte{0x5A});
    const std::vector<std::byte> untouched = buffer;
    for (const char* path : {"sectors.bin", "oneunit.bin", "plain.bin", "loose.bin"}) {
        CAPTURE(path);
        for (const Range& range : outside) {
            CAPTURE(range.offset);
            CAPTURE(range.count);
            // The span is as long as the count says; a refusal never looks at what it covers.
            auto read = files->ReadRangeInto(path, range.offset, std::span<std::byte>(buffer.data(), range.count));
            REQUIRE_FALSE(read);
            CHECK(read.error().code == kOutOfRange);
        }
    }
    CHECK(buffer == untouched);

    // An absent file stays absent, whatever the range.
    auto absent = files->ReadRangeInto("nowhere.bin", 0, std::span(buffer).first(4));
    REQUIRE_FALSE(absent);
    CHECK(absent.error().code == 2);
}

TEST_CASE("a range of a file above the read limit is refused before anything is read") {
    RangeData temp;
    TinyMpq common;
    common.AddClaiming("Huge.bin", "not that many bytes", 0xF0000000u);
    common.AddInSectors("Medium.bin", Content(3 * kSector, 8));
    common.Write(temp.data / "common.MPQ");

    const size_t before = wxl::host::assets::core::GetMemoryStats().peakCommit;
    std::vector<std::byte> buffer(16);
    {
        const auto files = temp.Mount();
        for (const uint64_t offset : {uint64_t{0}, uint64_t{4096}, uint64_t{0xEFFFFFF0u}}) {
            auto read = files->ReadRangeInto("huge.bin", offset, buffer);
            REQUIRE_FALSE(read);
            CHECK(read.error().code == kTooLarge);
        }
        CHECK(files->ReadRangeInto("medium.bin", kSector, buffer));
    }
    {
        // The limit is the mount's: lowered below a file, it refuses that file's ranges too.
        MountLimits limits;
        limits.maxFileBytes = 2 * kSector;
        const auto files = temp.Mount(limits);
        auto read = files->ReadRangeInto("medium.bin", kSector, buffer);
        REQUIRE_FALSE(read);
        CHECK(read.error().code == kTooLarge);
    }
    CHECK(wxl::host::assets::core::GetMemoryStats().peakCommit - before < kGiB);
}

TEST_CASE("a sector table that lies fails the reads it serves and nothing else") {
    const std::string content = Content(8 * kSector + 100, 9);
    struct Lie {
        const char* what;
        TinyMpq::SectorMutation mutate;
        bool everyReadFails; ///< false: only the reads that touch sector 1
    };
    const Lie lies[] = {
        {"a sector that starts before the one it follows", [](TinyMpq::StoredSectors s) { std::swap(s.starts[3], s.starts[5]); }, true},
        {"a sector larger than a sector can be", [](TinyMpq::StoredSectors s) { s.starts[4] += 3 * kSector; }, true},
        {"sectors that start past the end of the archive",
         [](TinyMpq::StoredSectors s) {
             for (uint32_t& start : s.starts) {
                 start += 0x40000000u;
             }
         },
         true},
        {"a sector whose compressed bytes are not a stream",
         [](TinyMpq::StoredSectors s) {
             // Sector 1 is text, stored compressed. Its bytes follow the table; the first of them
             // says how it was compressed and is kept.
             const size_t tableBytes = s.starts.size() * 4;
             std::fill(s.bytes.begin() + (s.starts[1] - tableBytes) + 1, s.bytes.begin() + (s.starts[2] - tableBytes), uint8_t{0xFF});
         },
         false},
    };
    for (const Lie& lie : lies) {
        CAPTURE(lie.what);
        RangeData temp;
        TinyMpq common;
        common.AddInSectors("Lies.bin", content, lie.mutate);
        common.AddInSectors("Honest.bin", content);
        common.Write(temp.data / "common.MPQ");

        const size_t before = wxl::host::assets::core::GetMemoryStats().peakCommit;
        const auto files = temp.Mount();
        std::vector<std::byte> buffer(content.size());
        if (lie.everyReadFails) {
            CHECK_FALSE(files->Read("lies.bin"));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", 0, std::span(buffer).first(kSector)));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", 6 * kSector, std::span(buffer).first(2 * kSector)));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", 17, std::span(buffer).first(5)));
        } else {
            // The broken sector is sector 1: what does not touch it reads true, what does fails.
            CHECK_FALSE(files->Read("lies.bin"));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", kSector, std::span(buffer).first(kSector)));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", kSector + 100, std::span(buffer).first(8)));
            CHECK_FALSE(files->ReadRangeInto("lies.bin", 0, std::span(buffer).first(3 * kSector)));
            auto first = files->ReadRangeInto("lies.bin", 0, std::span(buffer).first(kSector));
            REQUIRE(first);
            CHECK(std::memcmp(buffer.data(), content.data(), kSector) == 0);
            auto rest = files->ReadRangeInto("lies.bin", 2 * kSector, std::span(buffer).first(content.size() - 2 * kSector));
            REQUIRE(rest);
            CHECK(std::memcmp(buffer.data(), content.data() + 2 * kSector, content.size() - 2 * kSector) == 0);
        }
        CHECK(wxl::host::assets::core::GetMemoryStats().peakCommit - before < kGiB);
        // The file beside it is untouched by the lie.
        CHECK(files->Read("honest.bin").value().text() == content);
    }
}

TEST_CASE("a sector table changed at random: every range reads or fails, none harms") {
    const std::string content = Content(6 * kSector + 50, 10);
    std::mt19937 random(20261112);
    for (int iteration = 0; iteration < 150; ++iteration) {
        CAPTURE(iteration);
        RangeData temp;
        TinyMpq common;
        common.AddInSectors("Changed.bin", content, [&](TinyMpq::StoredSectors s) {
            constexpr uint32_t kOdd[] = {0u, 1u, 3u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFF0u, kSector, kSector + 1};
            for (uint32_t i = 0, count = 1 + random() % 3; i < count; ++i) {
                if (random() % 4 == 0) {
                    s.bytes[random() % s.bytes.size()] = static_cast<uint8_t>(random());
                } else {
                    uint32_t& start = s.starts[random() % s.starts.size()];
                    start = (random() % 2) ? kOdd[random() % std::size(kOdd)] : start + random() % 64 - 32;
                }
            }
        });
        common.Write(temp.data / "common.MPQ");
        const auto files = temp.Mount();
        std::vector<std::byte> buffer(content.size());
        for (const Range& range : RangesOf(content.size())) {
            auto read = files->ReadRangeInto("changed.bin", range.offset, std::span(buffer).first(range.count));
            // A lie the archive cannot be caught at gives other bytes of the archive: never more than asked.
            CHECK((!read || read.value() == range.count));
        }
    }
}

TEST_CASE("a loose file cut short after the mount: the ranges past its new end are refused") {
    const std::string content = Content(4 * kSector, 11);
    RangeData temp;
    TinyMpq common;
    common.Add("Other.txt", "other");
    common.Write(temp.data / "common.MPQ");
    temp.WriteLoose("Loose.bin", content);
    const auto files = temp.Mount();

    std::filesystem::resize_file(temp.data / "patch-M.MPQ" / "Loose.bin", kSector + 10);
    std::vector<std::byte> buffer(kSector);
    auto inside = files->ReadRangeInto("loose.bin", 0, buffer);
    REQUIRE(inside);
    CHECK(std::memcmp(buffer.data(), content.data(), kSector) == 0);
    auto across = files->ReadRangeInto("loose.bin", kSector, buffer);
    REQUIRE_FALSE(across);
    CHECK(across.error().code == kOutOfRange);
    auto past = files->ReadRangeInto("loose.bin", 3 * kSector, buffer);
    REQUIRE_FALSE(past);
    CHECK(past.error().code == kOutOfRange);
}
