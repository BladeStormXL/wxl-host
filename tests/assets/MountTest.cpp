// A data folder made in the test (TinyMpq.hpp), mounted: resolution through the chain, deletion markers,
// loose folders, unnamed files, case, absent files, enumeration, and reads from several threads. The
// mount on the job scheduler gives the chain the mount on the calling thread gives.

#include "wxl/host/assets/FileSystem.hpp"

#include "TinyMpq.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    struct TempData {
        std::filesystem::path root;
        std::filesystem::path data;

        TempData() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
        }
        ~TempData() {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }
    };

    void WriteText(const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }

    std::string ReadText(const FileSystem& files, std::string_view path) {
        auto data = files.Read(path);
        return data ? std::string(data.value().text()) : std::string("<missing>");
    }

    void MakeData(const std::filesystem::path& data) {
        TinyMpq common;
        common.Add("A.txt", "common a");
        common.Add("Shared.txt", "common shared");
        common.Add("Gone.txt", "common gone");
        common.Add("Shaders\\Pixel\\ps_3_0\\Model.bls", "ps");
        common.Add("Shaders\\Vertex\\vs_3_0\\Model.bls", "vs");
        common.Add("Shaders\\Pixel\\ps_2_0\\Model.bls", "old ps");
        common.Write(data / "common.MPQ");

        TinyMpq locale;
        locale.Add("Locale.txt", "locale");
        locale.Write(data / "enUS" / "locale-enUS.MPQ");
        TinyMpq speech;
        speech.Add("Speech.txt", "speech");
        speech.Write(data / "enUS" / "speech-enUS.MPQ");

        TinyMpq patch;
        patch.Add("shared.txt", "patch shared");
        patch.Delete("gone.txt");
        patch.Write(data / "patch.MPQ");

        TinyMpq patch2;
        patch2.Add("SHARED.TXT", "patch-2 shared");
        patch2.AddUnlisted("Hidden\\Secret.txt", "secret");
        patch2.Write(data / "patch-2.MPQ");

        TinyMpq localePatch;
        localePatch.Add("Locale.txt", "patched locale");
        localePatch.Write(data / "enUS" / "patch-enUS-2.MPQ");

        // A loose folder named like an archive, above patch-2 ('m' > '2').
        WriteText(data / "patch-M.MPQ" / "Shared.txt", "loose shared");
        WriteText(data / "patch-M.MPQ" / "Interface" / "Loose.txt", "loose file");
    }

} // namespace

TEST_CASE("a mounted chain resolves every path to its highest source") {
    TempData temp;
    MakeData(temp.data);
    std::vector<std::string> lines;
    wxl::host::assets::core::Logger log(
        [](void* user, wxl::host::assets::core::LogLevel, std::string_view line) {
            static_cast<std::vector<std::string>*>(user)->emplace_back(line);
        },
        &lines);

    MountOptions options;
    options.dataFolder = temp.data;
    options.locale = "enUS";
    auto mounted = FileSystem::Mount(options, 1, log);
    REQUIRE_MESSAGE(mounted, (mounted ? "" : mounted.error().what));
    const FileSystem& files = *mounted.value();

    // The order: the folder, patch-2, the locale patch, patch, then the base.
    const auto sources = files.Sources();
    REQUIRE(sources.size() == 7);
    CHECK(sources[0].relativePath == "patch-M.MPQ");
    CHECK(sources[0].kind == SourceKind::LooseFolder);
    CHECK(sources[1].relativePath == "patch-2.MPQ");
    CHECK(sources[1].unlistedCount == 1);
    CHECK(sources[2].relativePath == "enUS\\patch-enUS-2.MPQ");
    CHECK(sources[3].relativePath == "patch.MPQ");
    CHECK(sources[3].deletedCount == 1);
    CHECK(sources[4].relativePath == "common.MPQ");

    SUBCASE("the highest source wins, whatever the case and separators") {
        CHECK(ReadText(files, "shared.txt") == "loose shared");
        CHECK(ReadText(files, "SHARED.txt") == "loose shared");
        CHECK(ReadText(files, "interface/loose.TXT") == "loose file");
        CHECK(ReadText(files, "/A.txt") == "common a");
        CHECK(ReadText(files, "locale.txt") == "patched locale");
        CHECK(ReadText(files, "speech.txt") == "speech");
        CHECK(files.Info("shared.txt").value().source == 0);
        CHECK(files.Info("a.txt").value().size == 8);
    }

    SUBCASE("a deletion marker hides the file of every source below it") {
        CHECK_FALSE(files.Exists("gone.txt"));
        CHECK_FALSE(files.Read("gone.txt"));
        // Still there for a tool that asks the base archive itself.
        auto base = files.ReadFromSource(4, "gone.txt");
        REQUIRE(base);
        CHECK(base.value().text() == "common gone");
    }

    SUBCASE("a file without a name in the list is still found by its hash") {
        CHECK(files.Exists("hidden\\secret.txt"));
        CHECK(ReadText(files, "Hidden/Secret.txt") == "secret");
        CHECK(files.Info("hidden\\secret.txt").value().source == 1);
    }

    SUBCASE("an absent file is an error, not an exception") {
        CHECK_FALSE(files.Exists("nowhere.txt"));
        auto missing = files.Read("nowhere.txt");
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code == 2);
        CHECK_FALSE(files.Info("nowhere.txt"));
    }

    SUBCASE("ReadInto checks the buffer and fills it") {
        std::vector<std::byte> small(3);
        CHECK_FALSE(files.ReadInto("a.txt", small));
        std::vector<std::byte> big(64);
        auto read = files.ReadInto("a.txt", big);
        REQUIRE(read);
        CHECK(read.value() == 8);
        CHECK(std::string(reinterpret_cast<const char*>(big.data()), 8) == "common a");
    }

    SUBCASE("the shader programs of shader model 3 are enumerated by pattern") {
        std::set<std::string> found;
        files.Enumerate("Shaders\\Vertex\\vs_3_0\\*.bls", [&](std::string_view path, const FileInfo&) { found.emplace(path); });
        files.Enumerate("Shaders\\Pixel\\ps_3_0\\*.bls", [&](std::string_view path, const FileInfo&) { found.emplace(path); });
        const std::set<std::string> expected = {"shaders\\pixel\\ps_3_0\\model.bls", "shaders\\vertex\\vs_3_0\\model.bls"};
        CHECK(found == expected);
        size_t all = 0;
        files.Enumerate("*", [&](std::string_view, const FileInfo&) { ++all; });
        CHECK(all == files.FileCount());
        CHECK_FALSE(found.count("gone.txt"));
    }

    SUBCASE("the mount writes its line") {
        REQUIRE_FALSE(lines.empty());
        const std::string& line = lines.back();
        CHECK(line.find("filesystem: mounted") == 0);
        CHECK(line.find("locale enUS") != std::string::npos);
        CHECK(line.find("[patch-M.MPQ (folder), patch-2.MPQ, enUS\\patch-enUS-2.MPQ, patch.MPQ, common.MPQ") !=
              std::string::npos);
    }
}

TEST_CASE("reads from many threads at once return the right bytes") {
    TempData temp;
    MakeData(temp.data);
    MountOptions options;
    options.dataFolder = temp.data;
    options.locale = "enUS";
    options.handlesPerArchive = 3; // fewer handles than threads: some wait for one
    auto mounted = FileSystem::Mount(options, 1, {});
    REQUIRE(mounted);
    const FileSystem& files = *mounted.value();
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 500; ++i) {
                if (ReadText(files, "a.txt") != "common a" || ReadText(files, "shaders/pixel/ps_3_0/model.bls") != "ps" ||
                    ReadText(files, "locale.txt") != "patched locale" || ReadText(files, "hidden/secret.txt") != "secret") {
                    ++wrong;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(wrong.load() == 0);
}

TEST_CASE("a missing data folder or locale fails the mount") {
    MountOptions options;
    options.dataFolder = std::filesystem::temp_directory_path() / "wxl-host-assets-no-such-folder";
    CHECK_FALSE(FileSystem::Mount(options, 1, {}));
    TempData temp;
    MakeData(temp.data);
    options.dataFolder = temp.data;
    options.locale = "frFR"; // not there: falls back to enUS
    auto mounted = FileSystem::Mount(options, 1, {});
    REQUIRE(mounted);
    CHECK(mounted.value()->Locale() == "enUS");
}

TEST_CASE("the mount on the scheduler gives the chain the mount on the calling thread gives") {
    TempData temp;
    MakeData(temp.data);

    struct Mounted {
        std::unique_ptr<FileSystem> files;
        std::vector<std::string> lines;
    };
    const auto mountOn = [&](uint32_t threads) {
        Mounted out;
        wxl::host::assets::core::Logger log(
            [](void* user, wxl::host::assets::core::LogLevel, std::string_view line) {
                static_cast<std::vector<std::string>*>(user)->emplace_back(line);
            },
            &out.lines);
        MountOptions options;
        options.dataFolder = temp.data;
        options.locale = "enUS";
        auto mounted = FileSystem::Mount(options, threads, log);
        REQUIRE_MESSAGE(mounted, (mounted ? "" : mounted.error().what));
        out.files = std::move(mounted).value();
        return out;
    };
    const Mounted serial = mountOn(1);
    const Mounted parallel = mountOn(4);

    // The same sources in the same order, and the same answer for every path.
    REQUIRE(parallel.files->Sources().size() == serial.files->Sources().size());
    for (size_t i = 0; i < serial.files->Sources().size(); ++i) {
        CAPTURE(i);
        CHECK(parallel.files->Sources()[i].relativePath == serial.files->Sources()[i].relativePath);
        CHECK(parallel.files->Sources()[i].kind == serial.files->Sources()[i].kind);
        CHECK(parallel.files->Sources()[i].fileCount == serial.files->Sources()[i].fileCount);
        CHECK(parallel.files->Sources()[i].deletedCount == serial.files->Sources()[i].deletedCount);
        CHECK(parallel.files->Sources()[i].unlistedCount == serial.files->Sources()[i].unlistedCount);
    }
    CHECK(parallel.files->FileCount() == serial.files->FileCount());
    std::set<std::string> paths;
    serial.files->Enumerate("*", [&](std::string_view path, const FileInfo&) { paths.emplace(path); });
    size_t visited = 0;
    parallel.files->Enumerate("*", [&](std::string_view path, const FileInfo& info) {
        ++visited;
        CHECK(paths.contains(std::string(path)));
        CHECK(info.source == serial.files->Info(path).value().source);
        CHECK(ReadText(*parallel.files, path) == ReadText(*serial.files, path));
    });
    CHECK(visited == paths.size());
    CHECK(ReadText(*parallel.files, "hidden/secret.txt") == "secret");
    CHECK_FALSE(parallel.files->Exists("gone.txt"));

    // The mount line says how the sources were opened.
    REQUIRE_FALSE(serial.lines.empty());
    REQUIRE_FALSE(parallel.lines.empty());
    CHECK_MESSAGE(serial.lines.back().find(" on 1 thread, index ") != std::string::npos, serial.lines.back());
    CHECK_MESSAGE(parallel.lines.back().find(" threads, index ") != std::string::npos, parallel.lines.back());

    // A mount that fails on the scheduler fails as it does on the calling thread: no job is left behind.
    MountOptions missing;
    missing.dataFolder = temp.root / "Nowhere";
    CHECK_FALSE(FileSystem::Mount(missing, 4, {}));
}
