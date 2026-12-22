// ClientFiles: the archives the client asks for, opened by the engine; lookups as Wow.exe's FindFile
// 0x00424780 makes them (disk table for flags & 3, the chain by priority, deletion markers, explicit
// archives); and, with WXL_HOST_TEST_DATA, the real chain asked in the client's order and checked against the
// planned mount (FileSystem), file by file.

#include "TinyMpq.hpp"
#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/assets/FileSystem.hpp"

#include <doctest/doctest.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace wxl::host::assets;
using wxl::host::assets::test::TinyMpq;

namespace {

    struct TempGame {
        std::filesystem::path root;
        std::filesystem::path data;

        TempGame() {
            root = std::filesystem::temp_directory_path() /
                   ("wxl-host-assets-client-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            data = root / "Data";
            std::filesystem::create_directories(data / "enUS");
        }
        ~TempGame() {
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }
    };

    void WriteText(const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }

    std::string ReadAll(ClientFiles& files, ArchiveToken archive, std::string_view name, uint32_t flags = 0) {
        auto opened = files.Open(archive, name, flags);
        if (!opened) {
            return "<missing>";
        }
        std::string text(static_cast<size_t>(opened.value().size), '\0');
        auto read = files.Read(opened.value().token, 0, std::as_writable_bytes(std::span(text)));
        CHECK(files.Close(opened.value().token));
        return read && read.value() == text.size() ? text : "<short>";
    }

    void MakeGame(const TempGame& game) {
        TinyMpq common;
        common.Add("A.txt", "common a");
        common.Add("Shared.txt", "common shared");
        common.Add("Gone.txt", "common gone");
        common.Add("Interface\\FrameXML\\FrameXML.toc", "## Interface: 30300 (archive)");
        common.Write(game.data / "common.MPQ");

        TinyMpq locale;
        locale.Add("Locale.txt", "locale");
        locale.Write(game.data / "enUS" / "locale-enUS.MPQ");
        TinyMpq speech;
        speech.Add("Speech.txt", "speech");
        speech.Write(game.data / "enUS" / "speech-enUS.MPQ");

        TinyMpq patch;
        patch.Add("shared.txt", "patch shared");
        patch.Delete("gone.txt");
        patch.Write(game.data / "patch.MPQ");

        TinyMpq patch2;
        patch2.Add("SHARED.TXT", "patch-2 shared");
        patch2.AddUnlisted("Hidden\\Secret.txt", "secret");
        patch2.Write(game.data / "patch-2.MPQ");

        WriteText(game.data / "Patch-Mine.MPQ" / "Mine.txt", "folder mine");
        WriteText(game.data / "Patch-Mine.MPQ" / "A.txt", "folder a");

        // Loose files of the game folder, seen only with flags & 3.
        WriteText(game.root / "Interface" / "FrameXML" / "FrameXML.toc", "## Interface: 30300 (disk)");
        WriteText(game.root / "WTF" / "Account" / "ME" / "AddOns.txt", "MyAddOn: enabled");
        WriteText(game.root / "Data" / "loose.txt", "data loose");
        WriteText(game.data / "enUS" / "realmlist.wtf", "set realmlist localhost");
    }

    /// The client's InitializeWowConfig order for this data: patches from 64 up, the highest name last
    /// (OpenArchives 0x00405DD0 walks the sorted list backwards), then the base archives from 63 down.
    std::vector<ArchiveToken> AskLikeTheClient(ClientFiles& files) {
        std::vector<ArchiveToken> tokens;
        int32_t priority = 64;
        for (const char* patch : {"Data\\patch.MPQ", "Data\\patch-2.MPQ", "Data\\Patch-Mine.MPQ"}) {
            auto token = files.OpenArchive(patch, priority++, 0xC00);
            REQUIRE_MESSAGE(token, patch);
            tokens.push_back(token.value());
        }
        int32_t base = 63 - 16; // common.MPQ is entry 17 of s_archives 0x00AB6168, one below per entry from 63
        for (const char* archive : {"Data\\common.MPQ", "Data\\common-2.MPQ", "Data\\enUS\\locale-enUS.MPQ", "Data\\enUS\\speech-enUS.MPQ"}) {
            auto token = files.OpenArchive(archive, base--, 0);
            if (token) {
                tokens.push_back(token.value());
            } else {
                CHECK(token.error().code == error::kFileNotFound); // common-2 is absent here, as it is optional
            }
        }
        return tokens;
    }

} // namespace

TEST_CASE("the client's archives open in the engine, and a file resolves as FindFile resolves it") {
    TempGame game;
    MakeGame(game);
    ClientFilesOptions options;
    options.basePath = game.root;
    options.locale = "enUS";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();
    CHECK(files.OpenArchiveCount() == 0); // opened ahead, but in the chain only on request

    const std::vector<ArchiveToken> tokens = AskLikeTheClient(files);
    CHECK(files.OpenArchiveCount() == 6);
    const std::vector<ChainArchive> chain = files.Chain();
    REQUIRE(chain.size() == 6);
    CHECK(chain.front().requested == "Data\\Patch-Mine.MPQ");
    CHECK(chain.front().folder);
    CHECK(chain.front().prefetched);
    CHECK(chain.back().requested == "Data\\enUS\\speech-enUS.MPQ");

    // The highest priority wins; a deletion marker hides the file below it; unnamed files are found.
    CHECK(ReadAll(files, 0, "a.txt") == "folder a");
    CHECK(ReadAll(files, 0, "Shared.txt") == "patch-2 shared");
    CHECK(ReadAll(files, 0, "gone.txt") == "<missing>");
    CHECK_FALSE(files.Exists("gone.txt", 0));
    CHECK(ReadAll(files, 0, "hidden/secret.txt") == "secret");
    CHECK(ReadAll(files, 0, "Locale.txt") == "locale");

    // The chain's paths under a folder, in any spelling, as the merged index names them; a deletion marker is not
    // listed.
    const std::vector<std::string> listed = files.List("");
    const auto listedHas = [&](const char* path) { return std::find(listed.begin(), listed.end(), path) != listed.end(); };
    CHECK(listedHas("a.txt"));
    CHECK(listedHas("shared.txt"));
    CHECK_FALSE(listedHas("gone.txt"));
    CHECK(files.List("NOTHING/HERE/").empty());

    // An explicit archive: that archive only.
    CHECK(ReadAll(files, tokens[0], "shared.txt") == "patch shared");
    CHECK(ReadAll(files, tokens[1], "shared.txt") == "patch-2 shared");
    CHECK(ReadAll(files, tokens[1], "a.txt") == "<missing>");
    CHECK(ReadAll(files, tokens[3], "Gone.txt") == "common gone");

    // flags & 3: the loose files of the game folder first, then the chain.
    CHECK(ReadAll(files, 0, "Interface\\FrameXML\\FrameXML.toc") == "## Interface: 30300 (archive)");
    CHECK(ReadAll(files, 0, "Interface\\FrameXML\\FrameXML.toc", 1) == "## Interface: 30300 (disk)");
    CHECK(ReadAll(files, 0, "WTF\\Account\\me\\AddOns.txt", 1) == "MyAddOn: enabled");
    CHECK(ReadAll(files, 0, "WTF\\Account\\me\\AddOns.txt", 0) == "<missing>");
    CHECK(ReadAll(files, 0, "loose.txt", 1) == "data loose"); // the data folder is scanned on its own
    CHECK(ReadAll(files, 0, "a.txt", 1) == "folder a");       // not on disk at either root: the chain
    CHECK(files.Exists("patch", 1));                           // "patch.MPQ" keyed without extension...
    CHECK_FALSE(files.Open(0, "patch", 1));                    // ...and refused by OpenEx

    // The second data path, set by SetDataPathAlternate after the startup stage, then RebuildHash: its loose files
    // are keyed from it ("realmlist.wtf" for Data\enUS\realmlist.wtf).
    CHECK(ReadAll(files, 0, "realmlist.wtf", 1) == "<missing>");
    files.SetDataPath2("Data\\enUS");
    CHECK(ReadAll(files, 0, "realmlist.wtf", 1) == "set realmlist localhost");

    // Absolute names go through OldFindFile, which puts the base path in front (SetPaths 0x00402B20 sets it
    // to the game folder): an absolute name is not found on disk, as in the client. The old lookup itself
    // finds base path + name.
    const std::string absolute = (game.root / "WTF" / "Account" / "ME" / "AddOns.txt").string();
    CHECK(ReadAll(files, 0, absolute) == "<missing>");
    CHECK(ReadAll(files, 0, "WTF\\Account\\ME\\AddOns.txt", lookup::kOldFindFile) == "MyAddOn: enabled");
    CHECK(ReadAll(files, 0, "loose.txt", lookup::kOldFindFile) == "data loose"); // base + data path + name

    // SFile::FileExistsInArchives 0x00421FC0 (the loading screens): the chain alone, never the disk.
    CHECK(files.Exists("a.txt", lookup::kChainOnly));
    CHECK(files.Exists("hidden\\secret.txt", lookup::kChainOnly));
    CHECK_FALSE(files.Exists("gone.txt", lookup::kChainOnly));
    CHECK_FALSE(files.Exists("WTF\\Account\\ME\\AddOns.txt", lookup::kChainOnly | 1));
    CHECK_FALSE(files.Exists(absolute, lookup::kChainOnly));

    // A range, and a read past the end.
    auto opened = files.Open(0, "Shared.txt", 0);
    REQUIRE(opened);
    char part[5] = {};
    auto read = files.Read(opened.value().token, 8, std::as_writable_bytes(std::span(part, 5)));
    REQUIRE(read);
    CHECK(read.value() == 5);
    CHECK(std::string(part, 5) == "share");
    auto tail = files.Read(opened.value().token, 12, std::as_writable_bytes(std::span(part, 5)));
    REQUIRE(tail);
    CHECK(tail.value() == 2);
    CHECK(files.Close(opened.value().token));
    CHECK_FALSE(files.Close(opened.value().token));
    CHECK_FALSE(files.Read(opened.value().token, 0, std::as_writable_bytes(std::span(part, 5))));

    // Closing an archive takes it out of the chain; the next lookup sees the one below.
    REQUIRE(files.CloseArchive(tokens[2]));
    CHECK(ReadAll(files, 0, "a.txt") == "common a");
    CHECK(files.OpenArchiveCount() == 5);

    // An archive that is not there fails as the client's open fails.
    auto missing = files.OpenArchive("Data\\patch-9.MPQ", 70, 0);
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code == error::kFileNotFound);
}

TEST_CASE("a loose file made or removed after the first lookup is seen once the table is asked again") {
    TempGame game;
    WriteText(game.root / "WTF" / "Account" / "ME" / "AddOns.txt", "MyAddOn: enabled");
    ClientFilesOptions options;
    options.basePath = game.root;
    options.dataPath = "Data\\";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();

    const char* saved = "WTF\\Account\\ME\\SavedVariables\\MyAddOn.lua";
    const std::filesystem::path savedOnDisk = game.root / "WTF" / "Account" / "ME" / "SavedVariables" / "MyAddOn.lua";

    // The first lookup lists the folders: the file is not there yet.
    CHECK(ReadAll(files, 0, "WTF\\Account\\ME\\AddOns.txt", 1) == "MyAddOn: enabled");
    CHECK_FALSE(files.Exists(saved, 1));

    // The client writes it (CGGameUI::SaveSavedVariables 0x00527130, UnloadAddOns 0x005F5620). The table is the one
    // listed before, as the client's own until SFile::RebuildHash 0x00423D70: the file is not found.
    WriteText(savedOnDisk, "MyAddOnDB = 1");
    CHECK_FALSE(files.Exists(saved, 1));
    CHECK(ReadAll(files, 0, saved, 1) == "<missing>");

    // RebuildHash: the next lookup lists again, and reads what the disk holds.
    files.RefreshLooseFiles();
    CHECK(files.Exists(saved, 1));
    CHECK(ReadAll(files, 0, saved, 1) == "MyAddOnDB = 1");
    CHECK(ReadAll(files, 0, "WTF\\Account\\ME\\AddOns.txt", 1) == "MyAddOn: enabled");

    // Written again under the same name (no RebuildHash in the client then): the size is the disk's at each open.
    WriteText(savedOnDisk, "MyAddOnDB = 12345");
    CHECK(ReadAll(files, 0, saved, 1) == "MyAddOnDB = 12345");

    // A file held open across the refresh still reads: it keeps what it was opened with.
    auto held = files.Open(0, saved, 1);
    REQUIRE(held);
    files.RefreshLooseFiles();
    char first[9] = {};
    auto read = files.Read(held.value().token, 0, std::as_writable_bytes(std::span(first, 9)));
    REQUIRE(read);
    CHECK(std::string(first, read.value()) == "MyAddOnDB");
    CHECK(files.Close(held.value().token));

    // Removed (UnloadAddOns deletes the file of an addon that saves nothing), then RebuildHash: not found any more.
    CHECK(files.Exists(saved, 1));
    std::filesystem::remove(savedOnDisk);
    files.RefreshLooseFiles();
    CHECK_FALSE(files.Exists(saved, 1));
    CHECK(ReadAll(files, 0, saved, 1) == "<missing>");
    CHECK(ReadAll(files, 0, "WTF\\Account\\ME\\AddOns.txt", 1) == "MyAddOn: enabled");
}

namespace {

    std::string Encode(std::wstring_view text, unsigned codePage) {
        std::string out(text.size() * 4, '\0');
        const int n = WideCharToMultiByte(codePage, 0, text.data(), static_cast<int>(text.size()), out.data(),
                                          static_cast<int>(out.size()), nullptr, nullptr);
        out.resize(n > 0 ? static_cast<size_t>(n) : 0);
        return out;
    }

    /// Whether the ANSI code page of this machine holds @p text: there and back unchanged, no best fit.
    bool AnsiHolds(std::wstring_view text) {
        if (GetACP() == CP_UTF8) {
            return true;
        }
        char narrow[64];
        BOOL lost = FALSE;
        const int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.data(), static_cast<int>(text.size()), narrow,
                                          sizeof narrow, nullptr, &lost);
        if (n <= 0 || lost) {
            return false;
        }
        wchar_t back[64];
        const int m = MultiByteToWideChar(CP_ACP, 0, narrow, n, back, 64);
        return m > 0 && std::wstring_view(back, static_cast<size_t>(m)) == text;
    }

} // namespace

TEST_CASE("a loose file whose name is outside ASCII is found by the UTF-8 name the client gives, and by no other") {
    // The client's names are UTF-8 (System_File::FromNativeName 0x00433590 on what its scan finds), its file calls
    // turn them into the ANSI code page (ToNative 0x00433650). What that code page holds depends on the machine.
    const std::wstring folder = L"D\u00E9mo";      // e acute
    const std::wstring file = L"\u00C9cran.lua";   // E acute
    if (!AnsiHolds(folder + file)) {
        MESSAGE("the ANSI code page of this machine (", GetACP(), ") does not hold U+00E9 and U+00C9: skipped");
        return;
    }
    TempGame game;
    WriteText(game.root / "WTF" / "Account" / "ME" / folder / file, "Saved = 1");
    ClientFilesOptions options;
    options.basePath = game.root;
    options.dataPath = "Data\\";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();

    const std::string utf8 = "WTF\\Account\\ME\\D\xC3\xA9mo\\\xC3\x89" "cran.lua";
    CHECK(files.Exists(utf8, 1));
    CHECK(ReadAll(files, 0, utf8, 1) == "Saved = 1");
    CHECK(ReadAll(files, 0, utf8, lookup::kOldFindFile) == "Saved = 1"); // base path + name, probed on disk
    // The base path the client sends is UTF-8 too (GetModuleFileNameUTF8).
    CHECK(ClientPath("C:\\Game\\D\xC3\xA9mo\\").native() == L"C:\\Game\\D\u00E9mo\\");

    // Names compare as _stricmp compares their bytes (FileHashCompare 0x00430580): the ASCII letters without case,
    // the others as they are. "e acute" for "E acute" is another name.
    CHECK(ReadAll(files, 0, "wtf\\account\\me\\D\xC3\xA9MO\\\xC3\x89" "CRAN.LUA", 1) == "Saved = 1");
    CHECK_FALSE(files.Exists("WTF\\Account\\ME\\D\xC3\xA9mo\\\xC3\xA9" "cran.lua", 1));

    // The same name written in the ANSI code page is not the client's name for that file.
    if (GetACP() != CP_UTF8) {
        const std::string ansi = "WTF\\Account\\ME\\" + Encode(folder, CP_ACP) + "\\" + Encode(file, CP_ACP);
        CHECK_FALSE(files.Exists(ansi, 1));
        CHECK(ReadAll(files, 0, ansi, 1) == "<missing>");
        CHECK(ReadAll(files, 0, ansi, lookup::kOldFindFile) == "<missing>");
    }

    // A name the ANSI code page cannot hold: the client's scan (FindFirstFileA) gets it changed and its file calls
    // cannot reach the file, so the client does not find it under its real name; neither does the engine.
    const wchar_t* outside = nullptr;
    for (const wchar_t* candidate : {L"\u4E2D", L"\u0416", L"\u03A9"}) {
        if (!AnsiHolds(candidate)) {
            outside = candidate;
            break;
        }
    }
    if (outside == nullptr) {
        MESSAGE("the ANSI code page of this machine (", GetACP(), ") holds every candidate: the unreachable name is not checked");
        return;
    }
    WriteText(game.root / "WTF" / (std::wstring(outside) + L".lua"), "unreachable");
    WriteText(game.root / "WTF" / (std::wstring(outside) + L"-folder") / "inside.lua", "unreachable");
    files.RefreshLooseFiles();
    const std::string real = "WTF\\" + Encode(outside, CP_UTF8) + ".lua";
    const std::string inside = "WTF\\" + Encode(outside, CP_UTF8) + "-folder\\inside.lua";
    CHECK(ReadAll(files, 0, real, 1) == "<missing>");
    CHECK(ReadAll(files, 0, real, lookup::kOldFindFile) == "<missing>");
    CHECK_FALSE(files.Exists(inside, 1));
    CHECK(ReadAll(files, 0, inside, lookup::kOldFindFile) == "<missing>");
    CHECK(ReadAll(files, 0, utf8, 1) == "Saved = 1"); // the rest of the table is whole
}

TEST_CASE("a folder whose name the ANSI code page turns into \"..\" is skipped, not listed as the parent") {
    // System_File::ProcessDirFast 0x00454B50 skips "." and ".." on the name FindFirstFileA gave it. Two fullwidth
    // full stops (U+FF0E) become ".." where the code page maps them by best fit.
    const std::wstring dots = L"\uFF0E\uFF0E";
    char narrow[8] = {};
    const int n = WideCharToMultiByte(CP_ACP, 0, dots.data(), static_cast<int>(dots.size()), narrow, sizeof narrow, nullptr, nullptr);
    if (GetACP() == CP_UTF8 || std::string_view(narrow, n > 0 ? static_cast<size_t>(n) : 0) != "..") {
        MESSAGE("the ANSI code page of this machine (", GetACP(), ") does not turn U+FF0E U+FF0E into \"..\": skipped");
        return;
    }
    // The folder sits one level below the game folder: listed as "..", it leads back to the game folder only.
    TempGame game;
    WriteText(game.root / "marker.lua", "marker");
    WriteText(game.root / "WTF" / dots / "inside.lua", "inside");
    ClientFilesOptions options;
    options.basePath = game.root;
    options.dataPath = "Data\\";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();

    CHECK(ReadAll(files, 0, "marker.lua", 1) == "marker");
    CHECK_FALSE(files.Exists("WTF\\..\\marker.lua", 1));
    CHECK_FALSE(files.Exists("WTF\\..\\WTF\\..\\marker.lua", 1));
    CHECK_FALSE(files.Exists("WTF\\..\\inside.lua", 1));
    CHECK_FALSE(files.Exists("WTF\\" + Encode(dots, CP_UTF8) + "\\inside.lua", 1));
}

TEST_CASE("a name the ANSI code page turns into one with a path separator is not listed, nor what it leads to") {
    // Fullwidth full stops, reverse solidus and solidus (U+FF0E, U+FF3C, U+FF0F) are legal in a name of the disk
    // and become "..\.." and "../.." where the code page maps them by best fit: a path of two folders up.
    const std::wstring back = L"\uFF0E\uFF0E\uFF3C\uFF0E\uFF0E";
    const std::wstring forward = L"\uFF0E\uFF0E\uFF0F\uFF0E\uFF0E";
    char narrow[24] = {};
    const std::wstring both = back + forward;
    const int n = WideCharToMultiByte(CP_ACP, 0, both.data(), static_cast<int>(both.size()), narrow, sizeof narrow, nullptr, nullptr);
    if (GetACP() == CP_UTF8 || std::string_view(narrow, n > 0 ? static_cast<size_t>(n) : 0) != "..\\..../..") {
        MESSAGE("the ANSI code page of this machine (", GetACP(), ") does not turn U+FF3C and U+FF0F into separators: skipped");
        return;
    }
    // The game folder sits two levels below the temporary folder, so that two folders up from "WTF" is a folder
    // of this test, with the marker files, and not the machine's temporary folder.
    TempGame outer;
    const std::filesystem::path root = outer.root / "Game";
    WriteText(outer.root / "outside.lua", "outside");
    WriteText(root / "marker.lua", "marker");
    WriteText(root / "WTF" / back / "inside.lua", "inside");
    WriteText(root / "WTF" / forward / "inside.lua", "inside");
    WriteText(root / "WTF" / (back + L"\uFF3Coutside.lua"), "a file whose own name leads out");
    WriteText(root / "WTF" / (forward + L"\uFF0Foutside.lua"), "a file whose own name leads out");
    WriteText(root / "WTF" / "kept.lua", "kept");
    ClientFilesOptions options;
    options.basePath = root;
    options.dataPath = "Data\\";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();

    CHECK(ReadAll(files, 0, "marker.lua", 1) == "marker");
    CHECK(ReadAll(files, 0, "WTF\\kept.lua", 1) == "kept"); // the folder that holds such names is still listed
    // Outside of the game folder: the marker beside it, and the game folder seen again from there.
    for (const char* name : {"WTF\\..\\..\\outside.lua", "WTF\\../..\\outside.lua", "WTF\\../../outside.lua", "WTF\\..\\..\\Game\\marker.lua",
                             "WTF\\../..\\Game\\marker.lua", "WTF\\..\\..\\Game\\WTF\\kept.lua", "WTF\\../..\\Game\\WTF\\kept.lua"}) {
        CHECK_FALSE_MESSAGE(files.Exists(name, 1), std::string(name));
        CHECK_MESSAGE(ReadAll(files, 0, name, 1) == "<missing>", std::string(name));
    }
    // Nor under the names of the disk.
    CHECK_FALSE(files.Exists("WTF\\" + Encode(back, CP_UTF8) + "\\inside.lua", 1));
    CHECK_FALSE(files.Exists("WTF\\" + Encode(forward, CP_UTF8) + "\\inside.lua", 1));
}

TEST_CASE("a name not found is diagnosed: Storm's own lookup replayed, and the other forms of the name") {
    TempGame game;
    MakeGame(game);
    WriteText(game.data / "Patch-Mine.MPQ" / "World" / "Tex.blp", "folder texture");
    WriteText(game.data / "Patch-Mine.MPQ" / "World" / "Model.m2", "folder model");
    WriteText(game.data / "Patch-Mine.MPQ" / "World" / "Deep" / "Only.blp", "deep");
    ClientFilesOptions options;
    options.basePath = game.root;
    options.locale = "enUS";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();
    AskLikeTheClient(files);

    // Found: nothing to say but that.
    MissingDiagnosis found = files.Diagnose("world\\tex.blp", 0);
    CHECK(found.foundNow);
    CHECK(found.stormFound);
    CHECK(found.stormSource == "Data\\Patch-Mine.MPQ");

    // A deletion marker ends Storm's lookup as it ends the engine's.
    MissingDiagnosis gone = files.Diagnose("Gone.txt", 0);
    CHECK_FALSE(gone.foundNow);
    CHECK_FALSE(gone.stormFound);
    CHECK(gone.stormDeleted);
    CHECK(gone.stormSource == "Data\\patch.MPQ");

    // An unnamed file of an archive: Storm finds it by its hash, so does the engine.
    CHECK(files.Diagnose("Hidden/Secret.txt", 0).stormFound);
    CHECK(files.Diagnose("Hidden/Secret.txt", 0).foundNow);

    // What Windows makes of a name in a patch folder: a trailing dot is dropped, a doubled separator is one, "." is
    // nothing. Storm probes the disk there and finds the file; the engine's index does not. A known difference, left
    // as it is until the game asks such a name: the journal then shows it first, as "a-engine".
    for (const char* odd : {"World\\Tex.blp.", "World\\\\Tex.blp", "World\\.\\Tex.blp"}) {
        const MissingDiagnosis d = files.Diagnose(odd, 0);
        CHECK_MESSAGE(d.stormFound, odd);
        CHECK_FALSE_MESSAGE(d.foundNow, odd);
        CHECK_MESSAGE(d.variant == "trimmed: world\\tex.blp", odd);
    }

    // Absent everywhere, with another form: the companion of a file that exists, another extension, the same file
    // name elsewhere.
    MissingDiagnosis specular = files.Diagnose("World\\Tex_s.blp", 0);
    CHECK_FALSE(specular.stormFound);
    CHECK(specular.variantKind == "companion");
    CHECK(specular.variant == "companion of: world\\tex.blp");
    CHECK(files.Diagnose("World\\Model0001-00.anim", 0).variant == "companion of: world\\model.m2");
    CHECK(files.Diagnose("World\\Model00.skin", 0).variant == "companion of: world\\model.m2");
    CHECK(files.Diagnose("World\\Model.mdx", 0).variant == "extension: world\\model.m2");
    CHECK(files.Diagnose("Data\\World\\Model.m2", 0).variant == "prefix: world\\model.m2");
    CHECK(files.Diagnose("Elsewhere\\Only.blp", 0).variant == "same file name at: world\\deep\\only.blp");
    CHECK(files.Diagnose("Elsewhere\\Only.blp", 0).variantKind == "elsewhere");
    MissingDiagnosis absent = files.Diagnose("Nowhere\\Nothing.blp", 0);
    CHECK_FALSE(absent.stormFound);
    CHECK_FALSE(absent.foundNow);
    CHECK(absent.variant.empty());
}

TEST_CASE("the diagnosis names a file of the game folder in UTF-8, the folder's own name included") {
    // The answer goes beside the client's names, which are UTF-8. The game folder is a path of the disk: its
    // name is given as it is there, whatever the ANSI code page of this machine holds.
    TempGame outer;
    const std::filesystem::path root = outer.root / L"Jeu d'\u00E9t\u00E9"; // e acute, twice
    WriteText(root / "Loose" / "Only.txt", "loose");
    ClientFilesOptions options;
    options.basePath = root;
    options.dataPath = "Data\\";
    auto started = ClientFiles::Start(options, {});
    REQUIRE(started);
    ClientFiles& files = *started.value();

    const MissingDiagnosis d = files.Diagnose("Loose/Only.txt", 0);
    CHECK_FALSE(d.stormFound);
    CHECK(d.variantKind == "form");
    CHECK(d.variant == "disk: " + Encode(root.native(), CP_UTF8) + "\\Loose\\Only.txt");
    CHECK(d.variant.ends_with("\\Jeu d'\xC3\xA9t\xC3\xA9\\Loose\\Only.txt"));
    CHECK(PathText(root) == Encode(root.native(), CP_UTF8));
    CHECK(PathText({}).empty());
}

namespace {

    std::string TestData() {
        char* value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "WXL_HOST_TEST_DATA") != 0 || value == nullptr) {
            return {};
        }
        std::string text(value);
        std::free(value);
        return text.substr(0, text.find(';'));
    }

} // namespace

TEST_CASE("the real chain, asked in the client's order, resolves every path as the planned mount does") {
    const std::string folder = TestData();
    if (folder.empty()) {
        MESSAGE("WXL_HOST_TEST_DATA is not set: skipped");
        return;
    }
    const std::filesystem::path data(std::u8string(folder.begin(), folder.end()));
    std::vector<std::string> lines;
    wxl::host::assets::core::Logger log(
        [](void* user, wxl::host::assets::core::LogLevel, std::string_view line) {
            static_cast<std::vector<std::string>*>(user)->emplace_back(line);
        },
        &lines);

    MountOptions mountOptions;
    mountOptions.dataFolder = data;
    mountOptions.locale = "frFR";
    auto mounted = FileSystem::Mount(mountOptions, 0, log);
    REQUIRE(mounted);
    const FileSystem& planned = *mounted.value();

    ClientFilesOptions options;
    options.basePath = data.parent_path();
    options.locale = planned.Locale();
    auto started = ClientFiles::Start(options, log);
    REQUIRE(started);
    ClientFiles& files = *started.value();

    // The client asks: patches from 64 up in reverse sorted order, base archives from 63 down. The plan is
    // highest first, so the patches are asked from its last patch to its first.
    std::vector<const SourceInfo*> patches;
    std::vector<const SourceInfo*> bases;
    for (const SourceInfo& source : planned.Sources()) {
        (source.tier == SourceTier::Base ? bases : patches).push_back(&source);
    }
    int32_t priority = 64;
    for (auto it = patches.rbegin(); it != patches.rend(); ++it) {
        auto token = files.OpenArchive("Data\\" + (*it)->relativePath, priority++, 0xC00);
        REQUIRE_MESSAGE(token, (*it)->relativePath);
    }
    int32_t base = 49;
    for (const SourceInfo* source : bases) {
        auto token = files.OpenArchive("Data\\" + source->relativePath, base--, 0);
        REQUIRE_MESSAGE(token, source->relativePath);
    }
    const auto chainStarted = std::chrono::steady_clock::now();
    const std::vector<ChainArchive> chain = files.Chain();
    MESSAGE("first lookup after the requests: ",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - chainStarted).count(), " ms");
    for (const std::string& line : lines) {
        MESSAGE(line);
    }
    REQUIRE(chain.size() == planned.Sources().size());
    size_t prefetched = 0;
    for (size_t i = 0; i < chain.size(); ++i) {
        CAPTURE(i);
        CHECK(chain[i].requested == "Data\\" + planned.Sources()[i].relativePath);
        prefetched += chain[i].prefetched ? 1 : 0;
    }
    CHECK(prefetched == chain.size());

    // Every visible path: found by both, of the same size; one in 211 read and compared byte for byte.
    size_t paths = 0;
    size_t sizeDifferent = 0;
    size_t compared = 0;
    size_t bytesDifferent = 0;
    std::vector<std::byte> mine;
    planned.Enumerate("*", [&](std::string_view path, const FileInfo& info) {
        ++paths;
        auto opened = files.Open(0, path, 0);
        if (!opened || opened.value().size != info.size) {
            ++sizeDifferent;
            if (opened) {
                CHECK(files.Close(opened.value().token));
            }
            return;
        }
        if (paths % 211 == 0) {
            ++compared;
            auto theirs = planned.Read(path);
            mine.resize(static_cast<size_t>(info.size));
            auto read = files.Read(opened.value().token, 0, mine);
            bytesDifferent += (theirs && read && read.value() == mine.size() &&
                               std::memcmp(theirs.value().data(), mine.data(), mine.size()) == 0)
                                  ? 0
                                  : 1;
        }
        CHECK(files.Close(opened.value().token));
    });
    MESSAGE(paths, " paths, ", sizeDifferent, " not found or of another size; ", compared, " read, ", bytesDifferent, " different");
    CHECK(paths == planned.FileCount());
    CHECK(sizeDifferent == 0);
    CHECK(bytesDifferent == 0);
    CHECK(files.OpenFileCount() == 0);
}
