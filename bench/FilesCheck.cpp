// FilesCheck: the engine's file lookups against the way Wow.exe's own Storm made them, outside the game,
// on the game folder in read only. The chain is opened in the order and at the priorities a game session asked for
// (the "archive '...' priority N asked by the client -> token" lines of Logs\wxl-host.log).
//
//   wxl-host-files-check --game <folder> --chain-log <wxl-host.log> --all [--threads <n>]
//       every name the chain holds (each archive's own (listfile), each patch folder's files on disk): the engine's
//       lookup (ClientFiles::Open) and Storm's (ClientFiles::Diagnose, source by source, no merged index) must agree;
//       prints the count of names and of disagreements, and the first 20 of each kind.
//   wxl-host-files-check --game <folder> --chain-log <log> --names <file>
//       the names of a file (one per line, or the journal of missing names: its "name" and "flags" columns), each
//       with the engine's answer and its diagnosis, as tab-separated lines.
//   wxl-host-files-check --game <folder> --chain-log <log> --trace <wxl-host.files.trace>
//       the opens and existence tests of a file trace (protocol/FileTrace.hpp) that found nothing, once per
//       name with their count, each diagnosed as the engine's journal does (Logs\wxl-host.missing.tsv);
//       the counts by class on stderr. The trace has no caller: the journal has.

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/protocol/FileTrace.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

using namespace wxl::host;

namespace
{
    const wchar_t* Arg(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (wcscmp(argv[i], name) == 0) return argv[i + 1];
        return nullptr;
    }

    bool Flag(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i < argc; ++i)
            if (wcscmp(argv[i], name) == 0) return true;
        return false;
    }

    std::string Ansi(const std::wstring& text)
    {
        if (text.empty()) return {};
        const int   n = WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
        return out;
    }

    void Sink(void*, assets::core::LogLevel, std::string_view line) { std::fprintf(stderr, "%.*s\n", static_cast<int>(line.size()), line.data()); }

    struct Asked
    {
        std::string path;
        int32_t     priority = 0;
    };

    /// The archives a session opened, in its order (refused ones left out).
    std::vector<Asked> ChainFromLog(const std::filesystem::path& log)
    {
        std::vector<Asked> out;
        std::ifstream      in(log);
        const std::regex   line(R"(assets: archive '([^']+)' priority (-?\d+) asked by the client -> token \d+)");
        std::string        text;
        std::smatch        m;
        while (std::getline(in, text))
        {
            if (std::regex_search(text, m, line)) out.push_back({ m[1].str(), std::stoi(m[2].str()) });
            // a second session in the same log starts again
            if (text.find(" starting (build ") != std::string::npos) out.clear();
        }
        return out;
    }

    bool HostFinds(assets::ClientFiles& files, const std::string& name, uint32_t flags)
    {
        auto opened = files.Open(0, name, flags);
        if (!opened) return false;
        files.Close(opened.value().token);
        return true;
    }

    /// Every name of an open archive's own (listfile), read through the explicit archive (by hash).
    std::vector<std::string> ListedNames(assets::ClientFiles& files, assets::ArchiveToken token)
    {
        std::vector<std::string> names;
        auto                     opened = files.Open(token, "(listfile)", 0);
        if (!opened) return names;
        std::string list(static_cast<size_t>(opened.value().size), '\0');
        auto        read = files.Read(opened.value().token, 0, std::as_writable_bytes(std::span(list)));
        files.Close(opened.value().token);
        if (!read) return names;
        list.resize(read.value());
        for (size_t at = 0; at < list.size();)
        {
            const size_t end  = std::min(list.find_first_of("\r\n;", at), list.size());
            std::string  name = list.substr(at, end - at);
            while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
            if (!name.empty()) names.push_back(std::move(name));
            at = end + 1;
        }
        return names;
    }

    std::vector<std::string> FolderNames(const std::filesystem::path& root)
    {
        std::vector<std::string> names;
        std::error_code          ec;
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec); !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec)) names.push_back(Ansi(std::filesystem::relative(it->path(), root, ec).native()));
        return names;
    }
}

int wmain(int argc, wchar_t** argv)
{
    const wchar_t* game     = Arg(argc, argv, L"--game");
    const wchar_t* chainLog = Arg(argc, argv, L"--chain-log");
    const wchar_t* namesArg = Arg(argc, argv, L"--names");
    const wchar_t* traceArg = Arg(argc, argv, L"--trace");
    const bool     all      = Flag(argc, argv, L"--all");
    if (!game || !chainLog || (!all && !namesArg && !traceArg))
    {
        std::fprintf(stderr, "usage: wxl-host-files-check --game <folder> --chain-log <wxl-host.log> (--all | --names <file>) [--threads n]\n");
        return 2;
    }
    const std::vector<Asked> chain = ChainFromLog(chainLog);
    if (chain.empty())
    {
        std::fprintf(stderr, "no archive asked by the client in that log\n");
        return 2;
    }
    assets::ClientFilesOptions options;
    options.basePath  = game;
    options.dataPath  = "Data\\";
    options.dataPath2 = "Data\\frFR\\";
    auto started      = assets::ClientFiles::Start(options, assets::core::Logger(&Sink, nullptr));
    if (!started)
    {
        std::fprintf(stderr, "the file service did not start: %s\n", started.error().what.c_str());
        return 3;
    }
    assets::ClientFiles& files = *started.value();
    struct Opened
    {
        Asked                asked;
        assets::ArchiveToken token;
    };
    std::vector<Opened> opened;
    for (const Asked& asked : chain)
    {
        auto token = files.OpenArchive((std::filesystem::path(game) / asked.path).string(), asked.priority, 0);
        if (!token) std::fprintf(stderr, "archive %s: %s\n", asked.path.c_str(), token.error().what.c_str());
        else opened.push_back({ asked, token.value() });
    }
    std::fprintf(stderr, "%zu archives of %zu opened\n", opened.size(), chain.size());

    if (traceArg)
    {
        namespace ft = protocol::filetrace;
        std::ifstream in(std::filesystem::path(traceArg), std::ios::binary);
        ft::Header    header{};
        if (!in.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.magic != ft::kMagic)
        {
            std::fprintf(stderr, "not a file trace\n");
            return 2;
        }
        struct Miss
        {
            std::string name;
            uint32_t    flags = 0, archive = 0;
            bool        exists = false;
            uint64_t    count = 0;
        };
        std::map<std::string, Miss> misses;
        uint64_t                    opens = 0, missingOpens = 0, existsCalls = 0, existsMissing = 0;
        ft::Record                  record{};
        std::string                 name;
        while (in.read(reinterpret_cast<char*>(&record), sizeof(record)))
        {
            name.resize(record.nameBytes);
            if (record.nameBytes && !in.read(name.data(), record.nameBytes)) break;
            if (record.bytes > sizeof(record) + record.nameBytes) in.seekg(record.bytes - sizeof(record) - record.nameBytes, std::ios::cur);
            const auto kind = static_cast<ft::Kind>(record.kind);
            bool       miss = false, exists = false;
            if (kind == ft::Kind::FileOpen)
            {
                ++opens;
                miss = record.error != 0;
                missingOpens += miss;
            }
            else if (kind == ft::Kind::FileExists)
            {
                ++existsCalls;
                miss   = record.result == 0;
                exists = true;
                existsMissing += miss;
            }
            if (!miss) continue;
            std::string key = name;
            for (char& c : key) c = static_cast<char>(c == '/' ? '\\' : std::tolower(static_cast<unsigned char>(c)));
            key += std::format("|{}|{:X}|{}", exists ? 1 : 0, record.b, kind == ft::Kind::FileOpen ? record.a : 0);
            Miss& m = misses[key];
            if (m.count++ == 0) m = { name, record.b, kind == ft::Kind::FileOpen ? record.a : 0u, exists, 1 };
        }
        std::fprintf(stderr, "trace: opens %llu (not found %llu), exists %llu (not found %llu), %zu distinct names not found\n",
                     static_cast<unsigned long long>(opens), static_cast<unsigned long long>(missingOpens),
                     static_cast<unsigned long long>(existsCalls), static_cast<unsigned long long>(existsMissing), misses.size());
        std::map<std::string, uint64_t> classes, classCalls;
        std::printf("class\tcount\tcall\tflags\tarchive\tengine\tstorm\tstorm source\tvariant\tname\n");
        for (const auto& [key, m] : misses)
        {
            const bool  host = m.archive == 0 && HostFinds(files, m.name, m.flags);
            const auto  d    = files.Diagnose(m.name, m.flags);
            const char* klass = m.archive != 0                 ? "b-archive"
                                : d.stormFound || host          ? "a-engine"
                                : d.variantKind == "form"       ? "a-form"
                                : d.variantKind == "companion"  ? "b-companion"
                                : d.variantKind == "elsewhere"  ? "b-elsewhere"
                                : m.exists                      ? "b-exists"
                                                                : "c-absent";
            ++classes[klass];
            classCalls[klass] += m.count;
            std::printf("%s\t%llu\t%s\t0x%X\t%u\t%s\t%s\t%s\t%s\t%s\n", klass, static_cast<unsigned long long>(m.count),
                        m.exists ? "exists" : "open", m.flags, m.archive, host ? "found" : "missing",
                        d.stormFound ? "found" : d.stormDeleted ? "deleted" : "missing", d.stormSource.c_str(), d.variant.c_str(), m.name.c_str());
        }
        for (const auto& [klass, n] : classes)
            std::fprintf(stderr, "%s: %llu names, %llu calls\n", klass.c_str(), static_cast<unsigned long long>(n),
                         static_cast<unsigned long long>(classCalls[klass]));
        return 0;
    }

    if (namesArg)
    {
        std::ifstream in{ std::filesystem::path(namesArg) };
        std::string   line;
        size_t        nameColumn = 0, flagsColumn = SIZE_MAX;
        bool          first      = true;
        std::printf("name\tflags\tengine\tstorm\tstorm source\tfound now\tvariant kind\tvariant\n");
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::vector<std::string> cells;
            for (size_t at = 0; at <= line.size();)
            {
                const size_t end = std::min(line.find('\t', at), line.size());
                cells.push_back(line.substr(at, end - at));
                at = end + 1;
            }
            if (first)
            {
                first = false;
                const auto name = std::find(cells.begin(), cells.end(), "name");
                if (name != cells.end())
                {
                    nameColumn = static_cast<size_t>(name - cells.begin());
                    if (auto f = std::find(cells.begin(), cells.end(), "flags"); f != cells.end()) flagsColumn = static_cast<size_t>(f - cells.begin());
                    continue;
                }
            }
            if (nameColumn >= cells.size() || cells[nameColumn].empty() || line[0] == '#') continue;
            const std::string& name  = cells[nameColumn];
            const uint32_t     flags = flagsColumn < cells.size() ? static_cast<uint32_t>(std::stoul(cells[flagsColumn], nullptr, 0)) : 0;
            const bool         host  = HostFinds(files, name, flags);
            const auto         d     = files.Diagnose(name, flags);
            std::printf("%s\t0x%X\t%s\t%s\t%s\t%s\t%s\t%s\n", name.c_str(), flags, host ? "found" : "missing",
                        d.stormFound ? "found" : d.stormDeleted ? "deleted" : "missing", d.stormSource.c_str(), d.foundNow ? "yes" : "no",
                        d.variantKind.c_str(), d.variant.c_str());
        }
        return 0;
    }

    // --all: every name the chain holds, the engine against Storm.
    std::vector<std::string> names;
    for (const Opened& o : opened)
    {
        const std::filesystem::path disk = std::filesystem::path(game) / o.asked.path;
        std::vector<std::string>    more = std::filesystem::is_directory(disk) ? FolderNames(disk) : ListedNames(files, o.token);
        std::fprintf(stderr, "%s: %zu names\n", o.asked.path.c_str(), more.size());
        names.insert(names.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    }
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
    names.erase(std::unique(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }),
                names.end());
    const wchar_t* threadsArg = Arg(argc, argv, L"--threads");
    const unsigned threads    = threadsArg ? static_cast<unsigned>(std::wcstoul(threadsArg, nullptr, 10)) : 8;
    std::atomic<size_t>      next{ 0 }, agree{ 0 }, hostOnly{ 0 }, stormOnly{ 0 };
    std::mutex               lock;
    std::vector<std::string> hostOnlyNames, stormOnlyNames;
    const auto               t0 = GetTickCount64();
    {
        std::vector<std::jthread> pool;
        for (unsigned t = 0; t < std::max(1u, threads); ++t)
            pool.emplace_back([&] {
                for (size_t i = next++; i < names.size(); i = next++)
                {
                    const bool host  = HostFinds(files, names[i], 0);
                    const bool storm = files.Diagnose(names[i], 0, false).stormFound;
                    if (host == storm)
                    {
                        ++agree;
                        continue;
                    }
                    std::lock_guard guard(lock);
                    (host ? hostOnly : stormOnly)++;
                    auto& list = host ? hostOnlyNames : stormOnlyNames;
                    if (list.size() < 20) list.push_back(names[i]);
                }
            });
    }
    std::printf("names %zu, agree %zu, engine only %zu, storm only %zu, %.1f s\n", names.size(), agree.load(), hostOnly.load(), stormOnly.load(),
                (GetTickCount64() - t0) / 1000.0);
    for (const auto& n : stormOnlyNames) std::printf("storm only: %s\n", n.c_str());
    for (const auto& n : hostOnlyNames) std::printf("engine only: %s\n", n.c_str());
    return stormOnly == 0 ? 0 : 1;
}
