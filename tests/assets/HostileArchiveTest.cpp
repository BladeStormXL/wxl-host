// Archives as someone could edit them (TinyMpq.hpp): sizes the block table makes up, a name list that
// is too large, too long or not this archive's, names that are not names, and over-long requests. None
// of them may cost memory or time out of proportion, or reach a file by anything but its name.

#include "wxl/host/assets/FileSystem.hpp"

#include "wxl/host/assets/Core.hpp"
#include "TinyMpq.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <ostream>
#include <string>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    constexpr int64_t kNotFound = 2;
    constexpr int64_t kTooLarge = 223;
    constexpr uint32_t kHugeClaim = 0xF0000000u; // 3.75 GiB
    constexpr size_t kGiB = size_t{1} << 30;

    /// A data folder with the three required archives; the test fills common.MPQ.
    struct HostileData {
        std::filesystem::path root;
        std::filesystem::path data;

        HostileData() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-hostile-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
            TinyMpq locale;
            locale.Add("Locale.txt", "locale");
            locale.Write(data / "enUS" / "locale-enUS.MPQ");
            TinyMpq speech;
            speech.Add("Speech.txt", "speech");
            speech.Write(data / "enUS" / "speech-enUS.MPQ");
        }
        ~HostileData() {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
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

    const SourceInfo& Common(const FileSystem& files) {
        for (const SourceInfo& source : files.Sources()) {
            if (source.relativePath == "common.MPQ") {
                return source;
            }
        }
        FAIL("no common.MPQ in the chain");
        return files.Sources()[0];
    }

    SourceId CommonId(const FileSystem& files) {
        return static_cast<SourceId>(&Common(files) - files.Sources().data());
    }

} // namespace

TEST_CASE("a file announced larger than the limit is seen but never read, and costs no memory") {
    HostileData temp;
    TinyMpq common;
    common.Add("Small.txt", "small");
    common.AddClaiming("Huge.bin", "not that many bytes", kHugeClaim);
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();

    // It is there, and it hides the same path of any lower source.
    CHECK(files->Exists("huge.bin"));
    CHECK(files->Info("huge.bin").value().size == kHugeClaim);

    const size_t before = wxl::host::assets::core::GetMemoryStats().peakCommit;
    auto read = files->Read("huge.bin");
    REQUIRE_FALSE(read);
    CHECK(read.error().code == kTooLarge);
    auto fromSource = files->ReadFromSource(CommonId(*files), "huge.bin");
    REQUIRE_FALSE(fromSource);
    CHECK(fromSource.error().code == kTooLarge);
    std::vector<std::byte> buffer(16);
    auto into = files->ReadInto("huge.bin", buffer);
    REQUIRE_FALSE(into);
    CHECK(into.error().code == kTooLarge);
    CHECK(wxl::host::assets::core::GetMemoryStats().peakCommit - before < kGiB);

    CHECK(files->Read("small.txt").value().text() == "small");
}

TEST_CASE("a name list announced larger than the limit is no list: its files are found by hash") {
    HostileData temp;
    TinyMpq common;
    common.Add("Named.txt", "named");
    common.ClaimListSize(kHugeClaim);
    common.Write(temp.data / "common.MPQ");

    const size_t before = wxl::host::assets::core::GetMemoryStats().peakCommit;
    const auto files = temp.Mount();
    CHECK(wxl::host::assets::core::GetMemoryStats().peakCommit - before < kGiB);

    CHECK(Common(*files).fileCount == 1); // the list itself, known by its fixed name
    CHECK(Common(*files).unlistedCount == 1);
    CHECK(files->Read("named.txt").value().text() == "named");
}

TEST_CASE("a file is reached by the hash of its name only, never by its number in the archive") {
    HostileData temp;
    TinyMpq common;
    common.Add("First.txt", "first");
    common.AddUnlisted("Hidden\\Secret.txt", "secret");
    // A list line can ask for an entry by number too: it must not name anything.
    common.AddListLine("File00000001.txt");
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();

    CHECK(Common(*files).unlistedCount == 1);
    CHECK(files->Read("hidden/secret.txt").value().text() == "secret");
    for (const char* numbered : {"File00000000.txt", "file00000001.txt", "FILE00000001.xyz", "File00000002.txt"}) {
        CAPTURE(numbered);
        CHECK_FALSE(files->Exists(numbered));
        auto read = files->Read(numbered);
        REQUIRE_FALSE(read);
        CHECK(read.error().code == kNotFound);
        CHECK_FALSE(files->ReadFromSource(CommonId(*files), numbered));
    }
    size_t numberedNames = 0;
    files->Enumerate("file0*", [&](std::string_view, const FileInfo&) { ++numberedNames; });
    CHECK(numberedNames == 0);
}

TEST_CASE("names and requests longer than a path can be are absent") {
    const std::string longName = "long\\" + std::string(600, 'a') + ".txt";
    HostileData temp;
    TinyMpq common;
    common.Add("Short.txt", "short");
    common.Add(longName, "long");
    // Stored under a name that starts with a separator: no request can spell it, so it is not listed.
    common.Add("\\Lead.txt", "lead");
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();

    CHECK(Common(*files).fileCount == 2); // Short.txt and the list
    CHECK(Common(*files).unlistedCount == 2);
    CHECK_FALSE(files->Exists(longName));
    CHECK_FALSE(files->Read(longName));
    CHECK_FALSE(files->ReadFromSource(CommonId(*files), longName));
    CHECK_FALSE(files->Exists("lead.txt"));
    CHECK_FALSE(files->Exists("\\lead.txt"));

    // A request of any length is answered without copying it.
    const std::string enormous(4 * 1024 * 1024, 'x');
    CHECK_FALSE(files->Exists(enormous));
    auto read = files->Read(enormous);
    REQUIRE_FALSE(read);
    CHECK(read.error().code == kNotFound);
    CHECK(read.error().what.size() < 1024);
    CHECK(files->Read("short.txt").value().text() == "short");
}

TEST_CASE("a name list that is not this archive's stops being tried") {
    HostileData temp;
    TinyMpq common;
    // More lines than a list of this archive could have, none of them a file of it; the real name
    // comes after them.
    for (int i = 0; i < 6000; ++i) {
        common.AddListLine("Nowhere\\File" + std::to_string(i) + ".blp");
    }
    common.Add("Real.txt", "real");
    common.Write(temp.data / "common.MPQ");
    const auto files = temp.Mount();

    CHECK(Common(*files).unlistedCount == 1);
    CHECK(files->Read("real.txt").value().text() == "real"); // still found, by hash
}

TEST_CASE("an archive whose header announces more entries than its file can hold is refused, at no cost") {
    struct Case {
        size_t word; ///< of the header: 6 is the hash table's entry count, 7 the block table's
        const char* expected;
    };
    static const Case cases[] = {
        {6, "hash table of 4294967280 entries"},
        {7, "block table of 4294967280 entries"},
    };
    for (const Case& c : cases) {
        HostileData temp;
        TinyMpq common;
        common.Add("A.txt", "a");
        size_t word = c.word;
        common.Write(
            temp.data / "common.MPQ",
            [](TinyMpq::PlainTables tables, void* user) { tables.header[*static_cast<size_t*>(user)] = 0xFFFFFFF0u; }, &word);

        const size_t before = wxl::host::assets::core::GetMemoryStats().peakCommit;
        MountOptions options;
        options.dataFolder = temp.data;
        options.locale = "enUS";
        auto mounted = FileSystem::Mount(options, 1, {});
        REQUIRE_FALSE(mounted);
        CHECK_MESSAGE(mounted.error().what.find(c.expected) != std::string::npos, mounted.error().what);
        CHECK(wxl::host::assets::core::GetMemoryStats().peakCommit - before < kGiB);
    }
}

TEST_CASE("the bounds are the mount's options: lowered they refuse more, raised they allow more") {
    const std::string longName = "long\\" + std::string(600, 'a') + ".txt";
    HostileData temp;
    TinyMpq common;
    common.Add("A.txt", "a");
    common.Add("Short.txt", "short");
    common.Add("Medium.bin", std::string(3000, 'm'));
    common.Add(longName, "long");
    common.Write(temp.data / "common.MPQ");

    {
        MountLimits limits;
        limits.maxFileBytes = 1000;
        limits.maxPathBytes = 1024;
        const auto files = temp.Mount(limits);
        CHECK(files->Limits().maxFileBytes == 1000);
        CHECK(files->Limits().maxPathBytes == 1024);
        // A file the default lets through is now above the limit: seen, never read.
        CHECK(files->Exists("medium.bin"));
        auto medium = files->Read("medium.bin");
        REQUIRE_FALSE(medium);
        CHECK(medium.error().code == kTooLarge);
        CHECK(files->Read("short.txt").value().text() == "short");
        // A name the default refuses is now a name.
        CHECK(Common(*files).unlistedCount == 0);
        CHECK(files->Read(longName).value().text() == "long");
    }
    {
        MountLimits limits;
        limits.maxPathBytes = 8;
        const auto files = temp.Mount(limits);
        CHECK(files->Exists("a.txt"));
        CHECK_FALSE(files->Exists("short.txt")); // nine bytes
        CHECK_FALSE(files->Read("medium.bin"));
    }
    {
        // Above what the code can honour, a limit is brought back to it.
        MountLimits limits;
        limits.maxPathBytes = 0xFFFFFFFFu;
        limits.maxFileBytes = 0xFFFFFFFFFFFFFFFFull;
        const auto files = temp.Mount(limits);
        CHECK(files->Limits().maxPathBytes == MountLimits::kPathBytesCeiling);
        CHECK(files->Limits().maxFileBytes == MountLimits::kFileBytesCeiling);
        CHECK(files->Read(longName).value().text() == "long");
        CHECK_FALSE(files->Exists(std::string(MountLimits::kPathBytesCeiling + 1, 'x')));
        CHECK_FALSE(files->Read(std::string(64 * 1024, 'x')));
    }
    {
        // A listing that may try two names only: the list itself and one more. The files are
        // unnamed, and still found by the hash of their name.
        MountLimits limits;
        limits.namesTriedPerEntry = 0;
        limits.minNamesTried = 2;
        const auto files = temp.Mount(limits);
        CHECK(Common(*files).fileCount == 1);
        CHECK(Common(*files).unlistedCount == 4);
        CHECK(files->Read("short.txt").value().text() == "short");
    }
}
