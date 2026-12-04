// A loose folder that holds links: one back into itself, one out of the data folder. Neither is
// followed: the scan ends, and no file from outside is served as a game file.

#include "wxl/host/assets/FileSystem.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <vector>

using namespace wxl::host::assets;

namespace {

    void WriteText(const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }

    /// A junction needs no privilege, unlike a symbolic link; the standard library cannot make one.
    bool MakeJunction(const std::filesystem::path& link, const std::filesystem::path& target) {
        const std::string command = "mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul 2>&1";
        return std::system(command.c_str()) == 0;
    }

} // namespace

TEST_CASE("links inside a loose folder are not followed") {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("wxl-host-assets-links-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::filesystem::path data = root / "Data";
    const std::filesystem::path common = data / "common.MPQ";
    std::filesystem::create_directories(data / "enUS" / "locale-enUS.MPQ");
    std::filesystem::create_directories(data / "enUS" / "speech-enUS.MPQ");
    WriteText(common / "Interface" / "Real.txt", "real");
    WriteText(root / "Outside" / "Secret.txt", "secret");
    const bool linked = MakeJunction(common / "Loop", common) && MakeJunction(common / "Out", root / "Outside");

    if (linked) {
        std::vector<std::string> lines;
        wxl::host::assets::core::Logger log(
            [](void* user, wxl::host::assets::core::LogLevel, std::string_view line) {
                static_cast<std::vector<std::string>*>(user)->emplace_back(line);
            },
            &lines);
        MountOptions options;
        options.dataFolder = data;
        options.locale = "enUS";
        auto mounted = FileSystem::Mount(options, 1, log);
        REQUIRE_MESSAGE(mounted, (mounted ? "" : mounted.error().what));
        const FileSystem& files = *mounted.value();

        CHECK(files.FileCount() == 1);
        CHECK(files.Read("interface\\real.txt").value().text() == "real");
        CHECK_FALSE(files.Exists("out\\secret.txt"));
        CHECK_FALSE(files.Exists("loop\\interface\\real.txt"));
        bool warned = false;
        for (const std::string& line : lines) {
            warned = warned || line.find("common.MPQ holds 2 links") != std::string::npos;
        }
        CHECK(warned);
    } else {
        MESSAGE("could not make a junction here: skipped");
    }

    // Remove the links first: a recursive removal must not walk through them.
    std::error_code ignored;
    std::filesystem::remove(common / "Loop", ignored);
    std::filesystem::remove(common / "Out", ignored);
    std::filesystem::remove_all(root, ignored);
}
