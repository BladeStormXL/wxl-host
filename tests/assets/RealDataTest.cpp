// Mounts the data folders listed in the WXL_HOST_TEST_DATA environment variable (separated by ';'), when
// it is set: a player's own 3.3.5a data, read only. Without it, the test only says it was skipped: no
// test needs game data to pass (wxl_docs: host/architecture/design-decisions.md#decisions).

#include "wxl/host/assets/FileSystem.hpp"


#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ostream>
#include <string>
#include <vector>

using namespace wxl::host::assets;

namespace {

    std::vector<std::string> DataFolders() {
        std::vector<std::string> out;
        char* value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "WXL_HOST_TEST_DATA") != 0 || value == nullptr) {
            return out;
        }
        std::string text(value);
        std::free(value);
        size_t start = 0;
        while (start <= text.size()) {
            const size_t end = text.find(';', start);
            std::string item = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!item.empty()) {
                out.push_back(item);
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
        return out;
    }

} // namespace

TEST_CASE("the player's data folders mount, and their tables and shaders read") {
    const std::vector<std::string> folders = DataFolders();
    if (folders.empty()) {
        MESSAGE("WXL_HOST_TEST_DATA is not set: skipped");
        return;
    }
    for (const std::string& folder : folders) {
        std::vector<std::string> lines;
        wxl::host::assets::core::Logger log(
            [](void* user, wxl::host::assets::core::LogLevel, std::string_view line) {
                static_cast<std::vector<std::string>*>(user)->emplace_back(line);
            },
            &lines);
        MountOptions options;
        options.dataFolder = std::filesystem::path(std::u8string(folder.begin(), folder.end()));
        auto mounted = FileSystem::Mount(options, 8, log);
        REQUIRE_MESSAGE(mounted, folder);
        for (const std::string& line : lines) {
            MESSAGE(line);
        }
        const FileSystem& files = *mounted.value();
        CHECK(files.FileCount() > 100000);

        // Every client table starts with its signature.
        auto map = files.Read("DBFilesClient\\Map.dbc");
        REQUIRE(map);
        CHECK(map.value().text().substr(0, 4) == "WDBC");

        // The programs the renderer will translate: every one reads, none is empty.
        size_t shaders = 0;
        size_t empty = 0;
        for (const char* pattern : {"shaders\\vertex\\vs_3_0\\*.bls", "shaders\\pixel\\ps_3_0\\*.bls"}) {
            files.Enumerate(pattern, [&](std::string_view path, const FileInfo&) {
                auto data = files.Read(path);
                ++shaders;
                empty += (!data || data.value().empty()) ? 1 : 0;
            });
        }
        MESSAGE("shader model 3 programs: ", shaders);
        CHECK(shaders > 0);
        CHECK(empty == 0);
    }
}

TEST_CASE("the player's files read by ranges are the bytes they read whole") {
    const std::vector<std::string> folders = DataFolders();
    if (folders.empty()) {
        MESSAGE("WXL_HOST_TEST_DATA is not set: skipped");
        return;
    }
    for (const std::string& folder : folders) {
        MountOptions options;
        options.dataFolder = std::filesystem::path(std::u8string(folder.begin(), folder.end()));
        auto mounted = FileSystem::Mount(options, 1, {});
        REQUIRE_MESSAGE(mounted, folder);
        const FileSystem& files = *mounted.value();

        // One file in 97 in path order, and the largest table: enough to meet every archive and
        // every way a file is stored, in a few seconds.
        std::vector<std::string> paths;
        files.Enumerate("*", [&](std::string_view path, const FileInfo&) { paths.emplace_back(path); });
        std::sort(paths.begin(), paths.end());
        std::vector<std::string> sample = {"dbfilesclient\\spell.dbc"};
        for (size_t i = 0; i < paths.size(); i += 97) {
            sample.push_back(paths[i]);
        }

        uint64_t bytes = 0;
        size_t different = 0;
        std::vector<std::byte> ranged;
        for (const std::string& path : sample) {
            auto whole = files.Read(path);
            REQUIRE_MESSAGE(whole, path);
            const size_t size = whole.value().size();
            const FileInfo info = files.Info(path).value();
            // Three ranges cut on sector boundaries, then one that starts and ends inside a sector.
            const size_t sector = std::max<uint32_t>(1, info.sectorBytes);
            const size_t rangeBytes = std::max(sector, (size / 3 + sector - 1) / sector * sector);
            ranged.assign(size, std::byte{0});
            bool read = true;
            for (size_t offset = 0; offset < size; offset += rangeBytes) {
                const size_t count = std::min(rangeBytes, size - offset);
                read = read && files.ReadRangeInto(path, offset, std::span(ranged).subspan(offset, count));
            }
            if (size > 8) {
                std::fill(ranged.begin() + static_cast<std::ptrdiff_t>(size / 3), ranged.begin() + static_cast<std::ptrdiff_t>(size / 3 * 2),
                          std::byte{0});
                read = read && files.ReadRangeInto(path, size / 3, std::span(ranged).subspan(size / 3, size / 3 * 2 - size / 3));
            }
            different += (read && std::memcmp(ranged.data(), whole.value().data(), size) == 0) ? 0 : 1;
            bytes += size;
        }
        MESSAGE(sample.size(), " files, ", bytes >> 20, " MiB read whole and by ranges, ", different, " different");
        CHECK(different == 0);
    }
}
