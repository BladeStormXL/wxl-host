// wxl-host-files-link-<arch>: the file calls through the real link and the real engine, without Wow.exe, on the
// game data named by WXL_HOST_TEST_GAME (the game folder, the one that holds Data\; read only). Skipped without it.
//   wxl-host-files-link-<arch> --engine <path to wxl-host64.exe>

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "wxl/host/terminal/TerminalLink.hpp"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace wxl::host;
using namespace wxl::host::transport;

namespace
{
    std::wstring g_engine;

    std::string Env(const char* name)
    {
        char*  value  = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, name) != 0 || !value) return {};
        std::string text(value);
        std::free(value);
        return text;
    }

    template <class Fixed, class OnReply>
    CallStatus Call(terminal::TerminalLink& link, protocol::MessageId kind, const Fixed& fixed, std::string_view tail, OnReply&& onReply)
    {
        std::vector<uint8_t> request(sizeof(Fixed) + tail.size());
        std::memcpy(request.data(), &fixed, sizeof(Fixed));
        if (!tail.empty()) std::memcpy(request.data() + sizeof(Fixed), tail.data(), tail.size());
        return link.Call(static_cast<uint32_t>(kind), request.data(), static_cast<uint32_t>(request.size()), onReply, 120000);
    }

    uint32_t OpenArchive(terminal::TerminalLink& link, const char* path, int32_t priority)
    {
        protocol::ArchiveOpen      open{ priority, 0, 0, static_cast<uint32_t>(std::strlen(path)) };
        protocol::ArchiveOpenReply answer{};
        CHECK(Call(link, protocol::MessageId::ArchiveOpen, open, path,
                   [&](const CallReply& r) { std::memcpy(&answer, r.inlineData, sizeof(answer)); }) == CallStatus::Ok);
        return answer.token;
    }

    struct Opened
    {
        protocol::FileOpenReply header{};
        std::vector<uint8_t>    data;
    };

    Opened OpenFile(terminal::TerminalLink& link, const char* name, uint32_t flags, uint32_t prefetch, uint32_t archive = 0)
    {
        Opened                 out;
        protocol::FileOpen     open{ archive, flags, static_cast<uint32_t>(std::strlen(name)), prefetch };
        CHECK(Call(link, protocol::MessageId::FileOpen, open, name, [&](const CallReply& r) {
                  std::memcpy(&out.header, r.inlineData, sizeof(out.header));
                  const uint8_t* data = r.data ? r.data : r.inlineData + sizeof(out.header);
                  out.data.assign(data, data + out.header.dataBytes);
              }) == CallStatus::Ok);
        return out;
    }
}

TEST_CASE("files: the chain asked through the link, tables and large files read through it")
{
    const std::string game = Env("WXL_HOST_TEST_GAME");
    if (game.empty())
    {
        MESSAGE("WXL_HOST_TEST_GAME is not set: skipped");
        return;
    }
    terminal::TerminalLink link;
    link.OnFatal([](const char* reason) { FAIL(reason); });
    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath = g_engine;
    options.logPath    = std::wstring(temp) + L"wxl-host-files-link-engine.log";
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);

    // FilesStart, as the terminal sends it: the client's base path, data paths and locale.
    const std::string base   = game.back() == '\\' ? game : game + "\\";
    const std::string tail   = base + "Data\\" + "frFR";
    protocol::FilesStart start{ static_cast<uint32_t>(base.size()), 5, 0, 4 };
    protocol::FilesStartReply started{};
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(Call(link, protocol::MessageId::FilesStart, start, tail,
                 [&](const CallReply& r) { std::memcpy(&started, r.inlineData, sizeof(started)); }) == CallStatus::Ok);
    MESSAGE("FilesStart: ", started.archives, " archives planned, ",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms");
    CHECK(started.error == 0);

    // A few archives in the client's way (patches from 64 up, base from 49 down).
    CHECK(OpenArchive(link, "Data\\patch.MPQ", 64) != 0);
    CHECK(OpenArchive(link, "Data\\patch-2.MPQ", 65) != 0);
    CHECK(OpenArchive(link, "Data\\expansion.MPQ", 49) != 0);
    CHECK(OpenArchive(link, "Data\\lichking.MPQ", 48) != 0);
    CHECK(OpenArchive(link, "Data\\common.MPQ", 47) != 0);
    CHECK(OpenArchive(link, "Data\\common-2.MPQ", 46) != 0);
    const uint32_t locale = OpenArchive(link, "Data\\frFR\\locale-frFR.MPQ", 45);
    CHECK(locale != 0);
    CHECK(OpenArchive(link, "Data\\patch-9.MPQ", 66) == 0); // not there: refused, as the client's open fails

    // An archive's own name list, opened on that archive only: what SFile::List reads (the terminal's ListDetour), so
    // that InitializeAddOns finds the Blizzard addons of the locale archive without an Interface\AddOns folder on disk.
    Opened names = OpenFile(link, "(listfile)", 0, 16u << 20, locale);
    REQUIRE(names.header.error == 0);
    CHECK(names.data.size() == names.header.size);
    std::string listed(names.data.begin(), names.data.end());
    for (char& c : listed) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    CHECK(listed.find("interface\\addons\\blizzard_achievementui\\blizzard_achievementui.toc") != std::string::npos);

    // A small table whole with the open; Map.dbc starts with its signature.
    Opened map = OpenFile(link, "DBFilesClient\\Map.dbc", 0, 16u << 20);
    REQUIRE(map.header.error == 0);
    CHECK(map.header.file == 0); // whole: closed by the engine
    CHECK(map.data.size() == map.header.size);
    CHECK(std::memcmp(map.data.data(), "WDBC", 4) == 0);

    // The largest table by 4 MiB reads through arena leases.
    Opened spell = OpenFile(link, "DBFilesClient\\Spell.dbc", 0, 0);
    REQUIRE(spell.header.error == 0);
    REQUIRE(spell.header.file != 0);
    uint64_t   total = 0;
    std::vector<uint8_t> first;
    const auto t1 = std::chrono::steady_clock::now();
    for (uint64_t offset = 0; offset < spell.header.size; offset += 4u << 20)
    {
        protocol::FileRead      read{ spell.header.file, 4u << 20, offset };
        protocol::FileReadReply answer{};
        CHECK(Call(link, protocol::MessageId::FileRead, read, {}, [&](const CallReply& r) {
                  std::memcpy(&answer, r.inlineData, sizeof(answer));
                  if (offset == 0 && r.data) first.assign(r.data, r.data + 4);
              }) == CallStatus::Ok);
        CHECK(answer.error == 0);
        total += answer.bytes;
    }
    const double spellMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    MESSAGE("Spell.dbc: ", spell.header.size, " bytes read through the link in ", spellMs, " ms");
    CHECK(total == spell.header.size);
    REQUIRE(first.size() == 4);
    CHECK(std::memcmp(first.data(), "WDBC", 4) == 0);
    protocol::FileClose close{ spell.header.file, 0 };
    CHECK(Call(link, protocol::MessageId::FileClose, close, {}, [](const CallReply&) {}) == CallStatus::Ok);

    // An open's round trip, the cost the client's main thread pays per file.
    const auto t2 = std::chrono::steady_clock::now();
    for (int i = 0; i < 2000; ++i)
    {
        Opened small = OpenFile(link, "DBFilesClient\\Map.dbc", 0, 0);
        protocol::FileClose shut{ small.header.file, 0 };
        Call(link, protocol::MessageId::FileClose, shut, {}, [](const CallReply&) {});
    }
    MESSAGE("open + close round trips: ", std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t2).count() / 2000.0,
            " us each");

    // Flags & 1: the loose files of the game folder (the disk table).
    protocol::FileExists      ask{ 1, 11 };
    protocol::FileExistsReply found{};
    CHECK(Call(link, protocol::MessageId::FileExists, ask, "Wow.exe.bad", [&](const CallReply& r) {
              std::memcpy(&found, r.inlineData, sizeof(found));
          }) == CallStatus::Ok);
    CHECK(found.found == 0);
    link.Stop();
}

TEST_CASE("files: a burst of whole opens from many threads, as a world load makes them")
{
    // Regression of an engine crash at world entry: a whole open whose data takes an arena lease is read on an I/O
    // thread after the call handler returned; the handler's reply step reached ClientFiles::Close through a reference
    // to one of its locals.
    const std::string game = Env("WXL_HOST_TEST_GAME");
    if (game.empty())
    {
        MESSAGE("WXL_HOST_TEST_GAME is not set: skipped");
        return;
    }
    terminal::TerminalLink link;
    link.OnFatal([](const char* reason) { FAIL(reason); });
    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath = g_engine;
    options.logPath    = std::wstring(temp) + L"wxl-host-files-link-burst-engine.log";
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);
    const std::string base = game.back() == '\\' ? game : game + "\\";
    const std::string tail = base + "Data\\" + "frFR";
    protocol::FilesStart start{ static_cast<uint32_t>(base.size()), 5, 0, 4 };
    REQUIRE(Call(link, protocol::MessageId::FilesStart, start, tail, [](const CallReply&) {}) == CallStatus::Ok);
    for (const auto& [path, priority] : { std::pair{ "Data\\patch.MPQ", 64 }, std::pair{ "Data\\patch-2.MPQ", 65 },
                                          std::pair{ "Data\\patch-3.MPQ", 66 }, std::pair{ "Data\\common.MPQ", 47 },
                                          std::pair{ "Data\\common-2.MPQ", 46 }, std::pair{ "Data\\expansion.MPQ", 49 },
                                          std::pair{ "Data\\lichking.MPQ", 48 }, std::pair{ "Data\\frFR\\locale-frFR.MPQ", 45 } })
        CHECK(OpenArchive(link, path, priority) != 0);

    // Tables larger than a slot's inline reply: each whole open takes an arena lease, so its read goes to an I/O
    // thread. 16 threads (the client's main, async and sound threads, and the extensions') at once.
    const char* tables[] = { "DBFilesClient\\Map.dbc", "DBFilesClient\\AreaTable.dbc", "DBFilesClient\\ChrRaces.dbc",
                             "DBFilesClient\\CreatureDisplayInfo.dbc", "DBFilesClient\\ItemDisplayInfo.dbc",
                             "DBFilesClient\\SpellIcon.dbc", "DBFilesClient\\Faction.dbc", "DBFilesClient\\Light.dbc" };
    std::atomic<uint32_t> bad{ 0 }, done{ 0 };
    std::vector<std::thread> threads;
    for (int t = 0; t < 16; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 250; ++i)
            {
                // Between the whole opens, the other calls of a world load (a lookup, a small open, a read, a close), as
                // in the game: their handlers reuse the stack the whole open's handler left.
                if (t % 2)
                {
                    protocol::FileExists      ask{ 0, 21 };
                    protocol::FileExistsReply found{};
                    Call(link, protocol::MessageId::FileExists, ask, "DBFilesClient\\Map.dbc",
                         [&](const CallReply& r) { std::memcpy(&found, r.inlineData, sizeof(found)); });
                    if (!found.found) ++bad;
                    Opened small = OpenFile(link, tables[i % 8], 0, 0);
                    protocol::FileRead      read{ small.header.file, 64u << 10, 0 };
                    Call(link, protocol::MessageId::FileRead, read, {}, [](const CallReply&) {});
                    protocol::FileClose close{ small.header.file, 0 };
                    Call(link, protocol::MessageId::FileClose, close, {}, [](const CallReply&) {});
                }
                Opened file = OpenFile(link, tables[(t + i) % 8], 0x20000, 16u << 20);
                const bool ok = file.header.error == 0 && file.header.file == 0 && file.data.size() == file.header.size &&
                                file.data.size() > 2000 && std::memcmp(file.data.data(), "WDBC", 4) == 0;
                if (!ok) ++bad;
                ++done;
            }
        });
    for (std::thread& thread : threads) thread.join();
    MESSAGE(done.load(), " whole opens on 16 threads, ", bad.load(), " wrong");
    CHECK(done == 4000);
    CHECK(bad == 0);
    link.Stop();
}

TEST_CASE("files: loose files of a patch folder, opened without their first bytes, read right from several threads")
{
    // An open of an untouched loose file is answered from the index (no data), the engine touches the file
    // on its latency lane meanwhile, and the reads that follow (a window, pieces, from the opener or another thread)
    // must give the file's bytes, as the disk holds them.
    const std::string game = Env("WXL_HOST_TEST_GAME");
    if (game.empty())
    {
        MESSAGE("WXL_HOST_TEST_GAME is not set: skipped");
        return;
    }
    // Loose files of the highest folder of the chain (nothing shadows them), read on disk for the comparison.
    const std::string base   = game.back() == '\\' ? game : game + "\\";
    const std::string folder = "Data\\Patch-Trials.MPQ";
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    {
        std::vector<std::string> pending{ "" };
        while (!pending.empty() && files.size() < 64)
        {
            const std::string rel = pending.back();
            pending.pop_back();
            WIN32_FIND_DATAA find{};
            HANDLE           h = FindFirstFileA((base + folder + "\\" + rel + "*").c_str(), &find);
            if (h == INVALID_HANDLE_VALUE) continue;
            do
            {
                const std::string name = find.cFileName;
                if (name == "." || name == "..") continue;
                if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) pending.push_back(rel + name + "\\");
                else if (find.nFileSizeLow > 4096 && find.nFileSizeLow < (8u << 20) && files.size() < 64)
                {
                    FILE* f = nullptr;
                    if (fopen_s(&f, (base + folder + "\\" + rel + name).c_str(), "rb") != 0 || !f) continue;
                    std::vector<uint8_t> bytes(find.nFileSizeLow);
                    const size_t         n = fread(bytes.data(), 1, bytes.size(), f);
                    fclose(f);
                    if (n == bytes.size()) files.emplace_back(rel + name, std::move(bytes));
                }
            } while (FindNextFileA(h, &find));
            FindClose(h);
        }
    }
    if (files.empty())
    {
        MESSAGE("no loose file in ", folder, ": skipped");
        return;
    }
    terminal::TerminalLink link;
    link.OnFatal([](const char* reason) { FAIL(reason); });
    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath = g_engine;
    options.logPath    = std::wstring(temp) + L"wxl-host-files-link-loose-engine.log";
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);
    const std::string tail = base + "Data\\" + "frFR";
    protocol::FilesStart start{ static_cast<uint32_t>(base.size()), 5, 0, 4 };
    REQUIRE(Call(link, protocol::MessageId::FilesStart, start, tail, [](const CallReply&) {}) == CallStatus::Ok);
    CHECK(OpenArchive(link, "Data\\Patch-Trials.MPQ", 94) != 0);

    std::atomic<uint32_t> bad{ 0 }, checked{ 0 };
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (size_t i = t; i < files.size(); i += 4)
            {
                const auto& [name, bytes] = files[i];
                Opened open = OpenFile(link, name.c_str(), 0, 1960);  // the bridge's open (kOpenPrefetch)
                if (open.header.error || open.header.size != bytes.size())
                {
                    ++bad;
                    continue;
                }
                std::vector<uint8_t> got(open.data);
                // The rest as the bridge reads it: 256 KiB windows below 64 KiB, else 4 MiB pieces.
                while (got.size() < bytes.size() && open.header.file)
                {
                    const uint32_t left = static_cast<uint32_t>(bytes.size() - got.size());
                    const uint32_t ask  = left >= (64u << 10) ? std::min(left, 4u << 20) : std::min(left, 256u << 10);
                    protocol::FileRead      read{ open.header.file, ask, got.size() };
                    protocol::FileReadReply answer{};
                    Call(link, protocol::MessageId::FileRead, read, {}, [&](const CallReply& r) {
                        std::memcpy(&answer, r.inlineData, sizeof(answer));
                        const uint8_t* data = r.data ? r.data : r.inlineData + sizeof(answer);
                        got.insert(got.end(), data, data + answer.bytes);
                    });
                    if (answer.error || answer.bytes == 0) break;
                }
                if (got != bytes) ++bad;
                if (open.header.file)
                {
                    protocol::FileClose close{ open.header.file, 0 };
                    Call(link, protocol::MessageId::FileClose, close, {}, [](const CallReply&) {});
                }
                ++checked;
            }
        });
    for (std::thread& thread : threads) thread.join();
    MESSAGE(checked.load(), " loose files of ", folder, " compared with the disk, ", bad.load(), " wrong");
    CHECK(checked == files.size());
    CHECK(bad == 0);
    link.Stop();
}

namespace
{
    void PostMissing(terminal::TerminalLink& link, uint32_t entry, uint32_t flags, const std::string& name)
    {
        std::vector<uint8_t>  buffer(sizeof(protocol::FileMissing) + name.size());
        protocol::FileMissing missing{ entry, flags, 0, 0x00424E80, 0x00812530, static_cast<uint32_t>(name.size()) };
        std::memcpy(buffer.data(), &missing, sizeof(missing));
        std::memcpy(buffer.data() + sizeof(missing), name.data(), name.size());
        CHECK(link.Post(static_cast<uint16_t>(protocol::MessageId::FileMissing), buffer.data(), static_cast<uint32_t>(buffer.size())));
    }
}

TEST_CASE("files: names not found, posted by the terminal, are kept by the engine with what each is")
{
    const std::string game = Env("WXL_HOST_TEST_GAME");
    if (game.empty())
    {
        MESSAGE("WXL_HOST_TEST_GAME is not set: skipped");
        return;
    }
    // A file of a patch folder, to ask under forms the engine's index does not hold.
    const std::filesystem::path folder = std::filesystem::path(game) / "Data" / "Patch-Deploy-world.MPQ";
    std::string                 inFolder;
    std::error_code             ec;
    for (auto it = std::filesystem::recursive_directory_iterator(folder, ec); !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == ".blp")
        {
            inFolder = std::filesystem::relative(it->path(), folder, ec).string();
            break;
        }
    if (inFolder.empty())
    {
        MESSAGE("no .blp under Data/Patch-Deploy-world.MPQ: skipped");
        return;
    }

    terminal::TerminalLink link;
    link.OnFatal([](const char* reason) { FAIL(reason); });
    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath = g_engine;
    options.logPath    = std::wstring(temp) + L"wxl-host-files-link-missing-engine.log";
    const std::filesystem::path journal = std::wstring(temp) + L"wxl-host-files-link-missing-engine.missing.tsv";
    std::filesystem::remove(journal, ec);
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);
    const std::string    base = game.back() == '\\' ? game : game + "\\";
    const std::string    tail = base + "Data\\" + "frFR";
    protocol::FilesStart start{ static_cast<uint32_t>(base.size()), 5, 0, 4 };
    REQUIRE(Call(link, protocol::MessageId::FilesStart, start, tail, [](const CallReply&) {}) == CallStatus::Ok);
    CHECK(OpenArchive(link, "Data\\Patch-Deploy-world.MPQ", 88) != 0);
    CHECK(OpenArchive(link, "Data\\common.MPQ", 47) != 0);

    const std::string stem = inFolder.substr(0, inFolder.size() - 4);
    PostMissing(link, 1, 0, inFolder + ".");                // Windows drops the dot: Storm finds it, the index does not
    PostMissing(link, 1, 0, inFolder + ".");                // counted twice, one line
    PostMissing(link, 1, 0, stem + "_zz_s.blp");            // nothing of it anywhere
    PostMissing(link, 3, 0, "Nowhere\\Nothing.blp");        // an existence probe
    PostMissing(link, 1, 0, "Data\\" + inFolder);           // another form: the prefix

    // SFile::FileExistsInArchives as the bridge asks it (lookup::kChainOnly), for the loading screen of map 0
    // and of map 2706 (Map.dbc LoadingScreenID 4 and 198 -> LoadingScreens.dbc), "Wide" form first.
    CHECK(OpenArchive(link, "Data\\frFR\\locale-frFR.MPQ", 45) != 0);
    for (const char* screen : { "Interface\\Glues\\LoadingScreens\\LoadScreenEasternKingdom.blp",
                                "Interface\\Glues\\LoadingScreens\\LoadScreenOutland.blp" })
    {
        protocol::FileExists      ask{ 0x40000000u, static_cast<uint32_t>(std::strlen(screen)) };
        protocol::FileExistsReply found{};
        CHECK(Call(link, protocol::MessageId::FileExists, ask, screen, [&](const CallReply& r) {
                  std::memcpy(&found, r.inlineData, sizeof(found));
              }) == CallStatus::Ok);
        CHECK_MESSAGE(found.found == 1, screen);
    }
    link.Stop();

    std::ifstream            in(journal);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    REQUIRE(lines.size() == 5);
    CHECK(lines[0].starts_with("class\tcount"));
    const auto row = [&](std::string_view klass, std::string_view count) {
        for (const std::string& line : lines)
            if (line.starts_with(std::string(klass) + "\t" + std::string(count) + "\t")) return line;
        return std::string();
    };
    const std::string engine = row("a-engine", "2");
    CHECK_MESSAGE(!engine.empty(), lines[1]);
    CHECK(engine.find("Data\\Patch-Deploy-world.MPQ") != std::string::npos);
    CHECK(engine.find("trimmed: ") != std::string::npos);
    CHECK(engine.find("\tOpenEx\t") != std::string::npos);
    CHECK(engine.find("0x00424E80\t0x00812530") != std::string::npos);
    CHECK(!row("a-form", "1").empty());
    CHECK(!row("b-exists", "1").empty());
    CHECK(!row("c-absent", "1").empty());
}

TEST_CASE("files: a loose file made after the first lookup is found once the terminal says the client cleared its table")
{
    // A game folder of its own (no game data needed): the terminal's calls as the bridge makes them, FilesRefresh
    // being what its detour of SFile::RebuildHash 0x00423D70 sends.
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("wxl-host-files-link-refresh-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "Data");
    std::filesystem::create_directories(root / "WTF" / "Account" / "ME");
    const std::filesystem::path saved = root / "WTF" / "Account" / "ME" / "SavedVariables.lua";
    const char*                 name  = "WTF\\Account\\ME\\SavedVariables.lua";

    terminal::TerminalLink link;
    link.OnFatal([](const char* reason) { FAIL(reason); });
    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath = g_engine;
    options.logPath    = std::wstring(temp) + L"wxl-host-files-link-refresh-engine.log";
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);

    const auto refresh = [&] {
        protocol::FilesRefresh ask{ 0, 0 };
        return Call(link, protocol::MessageId::FilesRefresh, ask, {}, [](const CallReply&) {});
    };
    const auto exists = [&] {
        protocol::FileExists      ask{ 1, static_cast<uint32_t>(std::strlen(name)) };
        protocol::FileExistsReply found{};
        CHECK(Call(link, protocol::MessageId::FileExists, ask, name, [&](const CallReply& r) {
                  std::memcpy(&found, r.inlineData, sizeof(found));
              }) == CallStatus::Ok);
        return found;
    };

    // Before the service starts there is no table: answered, nothing done.
    CHECK(refresh() == CallStatus::Ok);

    const std::u8string  utf8 = root.u8string(); // the client's base path is UTF-8
    const std::string    base = std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()) + "\\";
    const std::string    tail = base + "Data\\";
    protocol::FilesStart start{ static_cast<uint32_t>(base.size()), 5, 0, 0 };
    REQUIRE(Call(link, protocol::MessageId::FilesStart, start, tail, [](const CallReply&) {}) == CallStatus::Ok);

    CHECK(exists().found == 0); // the first lookup lists the folders
    std::ofstream(saved, std::ios::binary) << "Saved = 1\r\n";
    CHECK(exists().found == 0); // the table of before, as the client's own until RebuildHash

    CHECK(refresh() == CallStatus::Ok);
    const protocol::FileExistsReply found = exists();
    CHECK(found.found == 1);
    CHECK(found.size == 11);
    Opened opened = OpenFile(link, name, 1, 16u << 20);
    CHECK(opened.header.error == 0);
    CHECK(std::string(opened.data.begin(), opened.data.end()) == "Saved = 1\r\n");
    if (opened.header.file != 0)
    {
        protocol::FileClose close{ opened.header.file, 0 };
        CHECK(Call(link, protocol::MessageId::FileClose, close, {}, [](const CallReply&) {}) == CallStatus::Ok);
    }

    std::filesystem::remove(saved);
    CHECK(refresh() == CallStatus::Ok);
    CHECK(exists().found == 0);

    link.Stop();
    std::filesystem::remove_all(root, ec);
}

int main(int argc, char** argv)
{
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--engine") == 0)
        {
            const std::string path(argv[i + 1]);
            g_engine.assign(path.begin(), path.end());
        }
    doctest::Context context;
    context.applyCommandLine(argc, argv);
    return context.run();
}
