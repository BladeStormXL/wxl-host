// The zlib sectors' inflater (wxl/host/assets/Inflate.hpp): libdeflate and StormLib's zlib give the same bytes for
// every file, valid or not; a stream libdeflate refuses is decided by zlib (the preset dictionary case, where zlib
// answers 0 bytes and success); with WXL_HOST_TEST_DATA, the player's files read the same through both.

#include "wxl/host/assets/FileSystem.hpp"
#include "wxl/host/assets/Inflate.hpp"

#include "TinyMpq.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <ostream>
#include <random>
#include <string>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    constexpr uint32_t kSector = TinyMpq::kSectorBytes;

    /// A data folder with the three required archives; the test writes common.MPQ.
    struct InflateData {
        std::filesystem::path root;
        std::filesystem::path data;

        InflateData() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-inflate-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
            TinyMpq locale;
            locale.Add("Locale.txt", "locale");
            locale.Write(data / "enUS" / "locale-enUS.MPQ");
            TinyMpq speech;
            speech.Add("Speech.txt", "speech");
            speech.Write(data / "enUS" / "speech-enUS.MPQ");
        }
        ~InflateData() {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }

        [[nodiscard]] std::unique_ptr<FileSystem> Mount() const {
            MountOptions options;
            options.dataFolder = data;
            options.locale = "enUS";
            auto mounted = FileSystem::Mount(options, 1, {});
            REQUIRE_MESSAGE(mounted, (mounted ? "" : mounted.error().what));
            return std::move(mounted).value();
        }
    };

    /// Lines of text (they compress well), runs of one byte, and noise (stored as it is).
    std::string Content(size_t bytes, uint32_t seed) {
        std::mt19937 random(seed);
        std::string content;
        content.reserve(bytes + 64);
        while (content.size() < bytes) {
            switch ((content.size() / kSector) % 3) {
                case 0:
                    content += "line " + std::to_string(content.size()) + " of " + std::to_string(seed) + " \n";
                    break;
                case 1:
                    content.append(97, static_cast<char>('a' + seed % 26));
                    break;
                default:
                    content.push_back(static_cast<char>(random()));
                    break;
            }
        }
        content.resize(bytes);
        return content;
    }

    /// The file read whole through @p inflater on this thread; nullopt when the read fails.
    std::optional<std::string> ReadThrough(const FileSystem& files, std::string_view path, Inflater inflater) {
        const ScopedInflater scope(inflater);
        auto read = files.Read(path);
        if (!read) {
            return std::nullopt;
        }
        return std::string(read.value().text());
    }

} // namespace

TEST_CASE("libdeflate and zlib read the same bytes, which are the file's") {
    InflateData temp;
    TinyMpq common;
    std::vector<std::pair<std::string, std::string>> expected;
    for (uint32_t i = 0; i < 12; ++i) {
        const size_t size = i == 0 ? 0 : (i * 7919u) % (20 * kSector) + i;
        expected.emplace_back("Sectors" + std::to_string(i) + ".bin", Content(size, i));
        common.AddInSectors(expected.back().first, expected.back().second);
        expected.emplace_back("Unit" + std::to_string(i) + ".bin", Content(size / 2, 100 + i));
        common.AddOneUnit(expected.back().first, expected.back().second);
    }
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();

    CountInflates(true);
    (void)TakeInflateCounters();
    for (const auto& [path, content] : expected) {
        CAPTURE(path);
        const std::optional<std::string> zlib = ReadThrough(*files, path, Inflater::Zlib);
        const std::optional<std::string> libdeflate = ReadThrough(*files, path, Inflater::Libdeflate);
        REQUIRE(zlib.has_value());
        REQUIRE(libdeflate.has_value());
        CHECK(*zlib == content);
        CHECK(*libdeflate == content);
    }
    const InflateCounters counters = TakeInflateCounters();
    CountInflates(false);
    CHECK(counters.sectors > 100);
    CHECK(counters.refused == 0);
    CHECK(counters.outBytes > counters.inBytes);
}

TEST_CASE("a damaged sector ends the same way through both inflaters") {
    const std::string content = Content(9 * kSector + 321, 7);
    std::mt19937 random(755);
    uint32_t failedBoth = 0;
    uint32_t readBoth = 0;
    for (uint32_t round = 0; round < 60; ++round) {
        CAPTURE(round);
        const uint32_t seed = static_cast<uint32_t>(random());
        InflateData temp;
        TinyMpq common;
        // Sector 0 and 3 are text, stored compressed: a few of their bytes changed (the first, which says how the
        // sector was compressed, kept), or the stream cut short by zeros.
        common.AddInSectors("Damaged.bin", content, [seed](TinyMpq::StoredSectors s) {
            std::mt19937 change(seed);
            const size_t tableBytes = s.starts.size() * 4;
            for (const uint32_t sector : {0u, 3u}) {
                const size_t begin = s.starts[sector] - tableBytes + 1;
                const size_t end = s.starts[sector + 1] - tableBytes;
                if (end <= begin + 1) {
                    continue;
                }
                if (change() % 4 == 0) {
                    std::fill(s.bytes.begin() + static_cast<std::ptrdiff_t>(begin + (end - begin) / 2),
                              s.bytes.begin() + static_cast<std::ptrdiff_t>(end), uint8_t{0});
                } else {
                    for (uint32_t n = 1 + change() % 3; n > 0; --n) {
                        s.bytes[begin + change() % (end - begin)] ^= static_cast<uint8_t>(1u << (change() % 8));
                    }
                }
            }
        });
        common.Write(temp.data / "common.MPQ");
        const auto files = temp.Mount();
        const std::optional<std::string> zlib = ReadThrough(*files, "Damaged.bin", Inflater::Zlib);
        const std::optional<std::string> libdeflate = ReadThrough(*files, "Damaged.bin", Inflater::Libdeflate);
        CHECK(zlib.has_value() == libdeflate.has_value());
        if (zlib && libdeflate) {
            CHECK(*zlib == *libdeflate);
            ++readBoth;
        } else if (!zlib && !libdeflate) {
            ++failedBoth;
        }
    }
    MESSAGE(failedBoth, " damaged files refused by both, ", readBoth, " read the same by both");
    CHECK(failedBoth > 0);
}

TEST_CASE("a stream that asks for a preset dictionary ends as it ends through zlib") {
    const std::string content = Content(4 * kSector, 11);
    InflateData temp;
    TinyMpq common;
    // Sector 0 (text, compressed) replaced by a zlib header with FDICT set (0x78 0x20: (0x78 * 256 + 0x20) % 31 == 0)
    // and a dictionary identifier: zlib's inflate stops there with Z_NEED_DICT, a success of 0 bytes for StormLib's
    // Decompress_ZLIB (an archive of format 1, as TinyMpq writes, then refuses the empty sector; one of format 2 fills it
    // with zeros); libdeflate refuses the header, and zlib decides.
    common.AddInSectors("Dictionary.bin", content, [](TinyMpq::StoredSectors s) {
        const size_t tableBytes = s.starts.size() * 4;
        const size_t begin = s.starts[0] - tableBytes + 1;
        const uint8_t header[] = {0x78, 0x20, 0x00, 0x00, 0x00, 0x01};
        REQUIRE(s.starts[1] - tableBytes >= begin + sizeof(header));
        std::memcpy(s.bytes.data() + begin, header, sizeof(header));
    });
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();
    (void)TakeInflateCounters();
    const std::optional<std::string> zlib = ReadThrough(*files, "Dictionary.bin", Inflater::Zlib);
    const std::optional<std::string> libdeflate = ReadThrough(*files, "Dictionary.bin", Inflater::Libdeflate);
    CHECK(zlib.has_value() == libdeflate.has_value());
    if (zlib && libdeflate) {
        CHECK(*zlib == *libdeflate);
    }
    CHECK(TakeInflateCounters().refused == 1); // libdeflate's read only
}

TEST_CASE("the inflater in use is the one set, and a thread's own overrides it") {
    const Inflater before = CurrentInflater();
    SetInflater(Inflater::Zlib);
    CHECK(CurrentInflater() == Inflater::Zlib);
    {
        const ScopedInflater scope(Inflater::Libdeflate);
        CHECK(CurrentInflater() == Inflater::Libdeflate);
    }
    CHECK(CurrentInflater() == Inflater::Zlib);
    SetInflater(before);
    CHECK(std::string(InflaterName(Inflater::Libdeflate)).starts_with("libdeflate 1."));
}

TEST_CASE("the player's files read the same through libdeflate and zlib") {
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "WXL_HOST_TEST_DATA") != 0 || value == nullptr) {
        MESSAGE("WXL_HOST_TEST_DATA is not set: skipped");
        return;
    }
    std::string folder(value);
    std::free(value);
    if (const size_t cut = folder.find(';'); cut != std::string::npos) {
        folder.resize(cut);
    }
    MountOptions options;
    options.dataFolder = std::filesystem::path(std::u8string(folder.begin(), folder.end()));
    auto mounted = FileSystem::Mount(options, 8, {});
    REQUIRE_MESSAGE(mounted, folder);
    const FileSystem& files = *mounted.value();

    // One file in 211 of the archives in path order (the bench reads them all: bench/InflateBench.cpp).
    std::vector<std::string> paths;
    files.Enumerate("*", [&](std::string_view path, const FileInfo& info) {
        if (info.sectorBytes != 1) {
            paths.emplace_back(path);
        }
    });
    std::sort(paths.begin(), paths.end());
    uint64_t bytes = 0;
    size_t different = 0;
    size_t sampled = 0;
    for (size_t i = 0; i < paths.size(); i += 211) {
        const std::optional<std::string> zlib = ReadThrough(files, paths[i], Inflater::Zlib);
        const std::optional<std::string> libdeflate = ReadThrough(files, paths[i], Inflater::Libdeflate);
        different += (zlib.has_value() != libdeflate.has_value() || (zlib && *zlib != *libdeflate)) ? 1 : 0;
        bytes += zlib ? zlib->size() : 0;
        ++sampled;
    }
    MESSAGE(sampled, " files of the archives, ", bytes >> 20, " MiB, ", different, " different between libdeflate and zlib");
    CHECK(different == 0);
}
