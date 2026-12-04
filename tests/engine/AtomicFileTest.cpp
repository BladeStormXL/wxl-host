// wxl-host-foundation-tests: a file written by foundation::WriteFileAtomically holds the new bytes whole, a failed
// write leaves the old content and no temporary file, and writers on several threads leave one of their contents, never
// a mix.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/host/foundation/AtomicFile.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace
{
    struct Folder
    {
        std::filesystem::path path = std::filesystem::temp_directory_path() /
                                     ("wxl-host-atomic-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Folder() { std::filesystem::create_directories(path); }
        ~Folder()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    };

    std::string Content(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    size_t Entries(const std::filesystem::path& folder)
    {
        return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()));
    }
}

TEST_CASE("a file written atomically holds the new bytes, and nothing else is left in its folder")
{
    Folder folder;
    const std::filesystem::path file = folder.path / "journal.tsv";
    CHECK(wxl::host::foundation::WriteFileAtomically(file, std::string_view("first\n")));
    CHECK(Content(file) == "first\n");
    std::string large(3u << 20, 'x');
    large.back() = 'y';
    CHECK(wxl::host::foundation::WriteFileAtomically(file, large));
    CHECK(Content(file) == large);
    CHECK(wxl::host::foundation::WriteFileAtomically(file, std::string_view()));
    CHECK(Content(file).empty());
    CHECK(Entries(folder.path) == 1);
}

TEST_CASE("a write that cannot be made leaves the old content and no temporary file")
{
    Folder folder;
    const std::filesystem::path file = folder.path / "cache.bin";
    REQUIRE(wxl::host::foundation::WriteFileAtomically(file, std::string_view("old")));
    // The file held open without sharing: the move over it is refused.
    const HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    CHECK_FALSE(wxl::host::foundation::WriteFileAtomically(file, std::string_view("new")));
    CloseHandle(held);
    CHECK(Content(file) == "old");
    CHECK(Entries(folder.path) == 1);
    CHECK_FALSE(wxl::host::foundation::WriteFileAtomically(folder.path / "no such folder" / "file", std::string_view("x")));
}

TEST_CASE("writers on several threads leave one whole content")
{
    Folder folder;
    const std::filesystem::path file = folder.path / "shared.bin";
    std::vector<std::string> contents;
    for (int t = 0; t < 8; ++t) contents.push_back(std::string(64 << 10, static_cast<char>('a' + t)));
    {
        std::vector<std::jthread> writers;
        for (int t = 0; t < 8; ++t)
            writers.emplace_back([&, t] {
                for (int i = 0; i < 20; ++i) (void)wxl::host::foundation::WriteFileAtomically(file, contents[t]);
            });
    }
    const std::string last = Content(file);
    bool whole = false;
    for (const std::string& c : contents) whole = whole || last == c;
    CHECK(whole);
    CHECK(Entries(folder.path) == 1);
}
