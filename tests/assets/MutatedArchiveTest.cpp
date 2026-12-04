// An archive whose header, hash table and block table are changed at random, or which is cut short:
// the mount fails or succeeds, and whatever it then lists can be asked for without harm. The sequence
// is fixed by its seed, so a failure is reproducible. WXL_HOST_FUZZ=<count> runs more mutations by hand.

#include "wxl/host/assets/FileSystem.hpp"

#include "TinyMpq.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <ostream>
#include <random>
#include <string>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    uint32_t FuzzCount(uint32_t byDefault) {
        char* value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "WXL_HOST_FUZZ") != 0 || value == nullptr) {
            return byDefault;
        }
        const unsigned long count = std::strtoul(value, nullptr, 10);
        std::free(value);
        return count == 0 ? byDefault : static_cast<uint32_t>(count);
    }

    uint32_t OddValue(std::mt19937& random) {
        constexpr uint32_t kExtremes[] = {0u, 1u, 31u, 33u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFF0u, 0x10000u};
        return (random() % 2) ? kExtremes[random() % std::size(kExtremes)] : random() % 4096;
    }

    /// One to three words changed, in the header (past the signature and the header size, without
    /// which there is no archive to read), the hash table or the block table.
    void MutateTables(TinyMpq::PlainTables tables, void* user) {
        std::mt19937& random = *static_cast<std::mt19937*>(user);
        for (uint32_t i = 0, count = 1 + random() % 3; i < count; ++i) {
            switch (random() % 3) {
                case 0:
                    tables.header[2 + random() % 6] = OddValue(random);
                    break;
                case 1:
                    tables.hashes[random() % tables.hashes.size()] = OddValue(random);
                    break;
                default:
                    tables.blocks[random() % tables.blocks.size()] = OddValue(random);
                    break;
            }
        }
    }

    TinyMpq SampleArchive() {
        TinyMpq archive;
        archive.Add("Interface\\A.txt", "content of a");
        archive.Add("Interface\\B.txt", std::string(5000, 'b'));
        archive.Add("World\\C.bin", std::string(300, 'c'));
        archive.Delete("Gone.txt");
        archive.AddUnlisted("Hidden.txt", "hidden");
        archive.AddClaiming("Claims.bin", "short", 100000);
        return archive;
    }

    /// Asks a mounted chain for everything it shows, and for a few things it may not.
    void ReadEverything(const FileSystem& files) {
        std::vector<std::string> paths;
        files.Enumerate("*", [&](std::string_view path, const FileInfo&) { paths.emplace_back(path); });
        for (const std::string& path : paths) {
            auto data = files.Read(path);
            (void)data;
        }
        for (const char* path : {"interface\\a.txt", "interface\\b.txt", "world\\c.bin", "gone.txt", "hidden.txt",
                                 "claims.bin", "(listfile)", "nowhere.txt", "File00000001.txt"}) {
            (void)files.Exists(path);
            auto data = files.Read(path);
            (void)data;
        }
        for (SourceId id = 0; id < files.Sources().size(); ++id) {
            files.EnumerateSource(id, [&](std::string_view path, const FileInfo&) {
                auto data = files.ReadFromSource(id, path);
                (void)data;
            });
        }
    }

} // namespace

TEST_CASE("an archive changed at random fails its mount or is read without harm") {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("wxl-host-assets-mutated-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::filesystem::path data = root / "Data";
    std::filesystem::create_directories(data / "enUS");
    TinyMpq locale;
    locale.Add("Locale.txt", "locale");
    locale.Write(data / "enUS" / "locale-enUS.MPQ");
    TinyMpq speech;
    speech.Add("Speech.txt", "speech");
    speech.Write(data / "enUS" / "speech-enUS.MPQ");

    const TinyMpq sample = SampleArchive();
    std::mt19937 random(20261111);
    const uint32_t count = FuzzCount(200);
    uint32_t mountedCount = 0;
    for (uint32_t iteration = 0; iteration < count; ++iteration) {
        CAPTURE(iteration);
        const std::filesystem::path common = data / "common.MPQ";
        sample.Write(common, &MutateTables, &random);
        if (random() % 5 == 0) {
            std::filesystem::resize_file(common, random() % std::filesystem::file_size(common));
        }
        MountOptions options;
        options.dataFolder = data;
        options.locale = "enUS";
        auto mounted = FileSystem::Mount(options, 1, {});
        if (mounted) {
            ++mountedCount;
            ReadEverything(*mounted.value());
        }
    }
    MESSAGE(count, " mutated archives, ", mountedCount, " mounted");
    CHECK(mountedCount > 0);

    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}
