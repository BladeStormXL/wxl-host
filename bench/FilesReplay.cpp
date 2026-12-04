// FilesReplay: plays a file trace (protocol/FileTrace.hpp, written by the engine in the game, or made by
// tools/files_trace_synth.py) again through the real terminal link and the real engine, against the game folder in
// read only, outside the game. Compares the engine's file-service settings without asking anyone for a benchmark.
//
//   wxl-host-files-replay-<arch> --engine <wxl-host64.exe> --trace <file> [--game <folder>] [--engine-args "<args>"]
//                          [--timing asap|trace] [--spin none|short|full] [--label <text>] [--out <engine trace>]
//   wxl-host-files-replay-<arch> --analyze <trace>        what a trace holds: calls by kind and thread, waits and services
//
// Replay rules:
// - one replay thread per terminal thread of the trace, each playing its calls in their order; a read or a close
//   waits until the open that gave its token has been answered (as the client cannot read a file it has not opened);
// - asap: each thread issues its next call as soon as its last one is answered; trace: not before its time in the
//   trace either;
// - the terminal's file bridge is emulated where the engine's answer differs from the trace's: when an open now
//   brings fewer first bytes than it did, the bridge reads them with the file's first read (its offset moves back to
//   what the open brought); a file with no read in the trace (the client read the open's bytes from the bridge's
//   window, or nothing) is read then on the opening thread right after its open, a window of up to 256 KiB, and
//   closed by that thread (the bridge's FileClose: the engine kept it open), the worst case for the current way.
// - the spin level defaults to none: in a long frame of the client (a world load) no FrameBegin comes for more than
//   100 ms, so the engine goes to its events (EngineLink, kIdleFrameMs).

#include "wxl/host/protocol/FileTrace.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

using namespace wxl::host;
using namespace wxl::host::transport;
namespace ft = wxl::host::protocol::filetrace;

namespace
{
    constexpr uint32_t kWindow = 256u << 10;  ///< FilesBridge kWindowBytes
    constexpr uint32_t kChunk  = 4u << 20;    ///< FilesBridge kChunkBytes

    struct Rec
    {
        ft::Record  r{};
        std::string name;
    };

    bool LoadTrace(const char* path, ft::Header& header, std::vector<Rec>& out)
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") != 0 || !f) return false;
        bool ok = fread(&header, sizeof(header), 1, f) == 1 && header.magic == ft::kMagic && header.version == ft::kVersion;
        while (ok)
        {
            Rec rec;
            if (fread(&rec.r, sizeof(rec.r), 1, f) != 1) break;
            rec.name.resize(rec.r.nameBytes);
            if (rec.r.nameBytes && fread(rec.name.data(), 1, rec.r.nameBytes, f) != rec.r.nameBytes) break;
            out.push_back(std::move(rec));
        }
        fclose(f);
        return ok;
    }

    double Micros(int64_t ticks, int64_t frequency) { return static_cast<double>(ticks) * 1e6 / static_cast<double>(frequency); }

    struct Stats
    {
        std::vector<double> v;
        void   Add(double x) { v.push_back(x); }
        double Pct(double q)
        {
            if (v.empty()) return 0;
            std::sort(v.begin(), v.end());
            return v[std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size() - 1) + 0.5))];
        }
        double Sum() const
        {
            double s = 0;
            for (double x : v) s += x;
            return s;
        }
    };

    const char* KindName(uint8_t kind)
    {
        switch (static_cast<ft::Kind>(kind))
        {
        case ft::Kind::FilesStart: return "start";
        case ft::Kind::ArchiveOpen: return "archive open";
        case ft::Kind::ArchiveClose: return "archive close";
        case ft::Kind::FileOpen: return "open";
        case ft::Kind::FileRead: return "read";
        case ft::Kind::FileClose: return "close";
        case ft::Kind::FileExists: return "exists";
        }
        return "?";
    }

    int64_t PostedOf(const ft::Record& r) { return r.posted ? r.posted : r.drained; }

    /// The terminal thread with the most opens: the client's main thread in a world load.
    uint32_t MainThread(const std::vector<Rec>& recs)
    {
        std::map<uint32_t, uint32_t> opens;
        for (const Rec& rec : recs)
            if (rec.r.kind == static_cast<uint8_t>(ft::Kind::FileOpen)) ++opens[rec.r.caller];
        uint32_t best = 0, most = 0;
        for (const auto& [thread, n] : opens)
            if (n > most) most = n, best = thread;
        return best;
    }

    int Analyze(const char* path)
    {
        ft::Header       header{};
        std::vector<Rec> recs;
        if (!LoadTrace(path, header, recs))
        {
            std::printf("cannot read the trace %s\n", path);
            return 1;
        }
        const int64_t f    = header.qpcFrequency;
        const uint32_t main = MainThread(recs);
        std::printf("trace %s: %zu records, engine io threads latency %u bulk %u, main thread %u\n", path, recs.size(),
                    header.engineThreadsLatency, header.engineThreadsBulk, main);
        int64_t first = INT64_MAX, last = 0;
        for (const Rec& rec : recs)
            if (rec.r.kind >= static_cast<uint8_t>(ft::Kind::FileOpen))
            {
                first = std::min(first, PostedOf(rec.r));
                last  = std::max(last, rec.r.done);
            }
        if (first != INT64_MAX) std::printf("file calls over %.1f ms\n", Micros(last - first, f) / 1000.0);
        std::printf("\n| thread | kind | lane | calls | wait p50 | wait p99 | service p50 | service p99 | total p50 | total p99 | total sum ms | MiB |\n");
        std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|\n");
        std::map<std::tuple<int, int, int>, std::tuple<Stats, Stats, Stats, double>> groups;
        Stats touches;
        for (const Rec& rec : recs)
        {
            if (rec.r.kind < static_cast<uint8_t>(ft::Kind::FileOpen)) continue;
            const int role = rec.r.caller == main ? 0 : 1;
            auto&     g    = groups[{ role, rec.r.kind, rec.r.lane }];
            const int64_t from = rec.r.posted ? rec.r.posted : rec.r.drained;
            std::get<0>(g).Add(Micros(rec.r.started - from, f));
            std::get<1>(g).Add(Micros(rec.r.done - rec.r.started, f));
            std::get<2>(g).Add(Micros(rec.r.done - from, f));
            if (rec.r.kind == static_cast<uint8_t>(ft::Kind::FileRead)) std::get<3>(g) += rec.r.result / 1048576.0;
            if (rec.r.touchMicros) touches.Add(rec.r.touchMicros);
        }
        static const char* kLanes[] = { "requests", "latency", "bulk" };
        for (auto& [key, g] : groups)
        {
            auto& [wait, service, total, mib] = g;
            std::printf("| %s | %s | %s | %zu | %.0f | %.0f | %.0f | %.0f | %.0f | %.0f | %.1f | %.1f |\n", std::get<0>(key) == 0 ? "main" : "other",
                        KindName(static_cast<uint8_t>(std::get<1>(key))), kLanes[std::get<2>(key) % 3], total.v.size(), wait.Pct(0.5),
                        wait.Pct(0.99), service.Pct(0.5), service.Pct(0.99), total.Pct(0.5), total.Pct(0.99), total.Sum() / 1000.0, mib);
        }
        std::printf("\nfirst touches on disk inside a call: %zu, p50 %.0f us, p99 %.0f us\n", touches.v.size(), touches.Pct(0.5), touches.Pct(0.99));
        // Who reads what the main thread opened.
        std::unordered_map<uint32_t, uint32_t> openerOf;
        uint32_t readBySame = 0, readByOther = 0, opensMain = 0;
        std::unordered_map<uint32_t, bool> read;
        for (const Rec& rec : recs)
        {
            if (rec.r.kind == static_cast<uint8_t>(ft::Kind::FileOpen) && rec.r.result)
            {
                openerOf[rec.r.result] = rec.r.caller;
                if (rec.r.caller == main) ++opensMain;
            }
            else if (rec.r.kind == static_cast<uint8_t>(ft::Kind::FileRead))
            {
                auto it = openerOf.find(rec.r.a);
                if (it != openerOf.end() && it->second == main && !read[rec.r.a])
                {
                    read[rec.r.a] = true;
                    (rec.r.caller == main ? readBySame : readByOther)++;
                }
            }
        }
        std::printf("opens of the main thread with a token %u: first read by the main thread %u, by another thread %u, no read %u\n", opensMain,
                    readBySame, readByOther, opensMain - readBySame - readByOther);
        return 0;
    }

    // ---- Replay ------------------------------------------------------------------------------------------------
    terminal::TerminalLink g_link;

    template <class Fixed, class OnReply>
    CallStatus Call(protocol::MessageId kind, const Fixed& fixed, std::string_view tail, OnReply&& onReply)
    {
        uint8_t request[kSlotPayload];
        std::memcpy(request, &fixed, sizeof(Fixed));
        if (!tail.empty()) std::memcpy(request + sizeof(Fixed), tail.data(), tail.size());
        return g_link.Call(static_cast<uint32_t>(kind), request, static_cast<uint32_t>(sizeof(Fixed) + tail.size()), onReply, 120000);
    }

    struct Step
    {
        uint32_t rec;          ///< index in the trace
        int32_t  dependsOn;    ///< the open whose token it uses, -1 none
    };

    struct OpenState
    {
        std::atomic<uint32_t> token{ 0xFFFFFFFFu };  ///< the replay's token, 0xFFFFFFFF until answered
        std::atomic<uint32_t> data{ 0 };            ///< first bytes the replay's open brought
        std::atomic<bool>     firstReadDone{ false };
        uint32_t              origData = 0;
        bool                  hasRead  = false;      ///< the trace reads this token
        bool                  hasClose = false;
    };

    struct Result
    {
        Stats    lat[8];  ///< by kind, microseconds
        Stats    emulated;
        uint64_t bytes = 0;
    };
}

int main(int argc, char** argv)
{
    std::wstring engine;
    const char*  tracePath = nullptr;
    std::string  game, engineArgs, label = "replay", outTrace;
    bool         timed = false;
    uint32_t     spin  = 3;  // forcedSpin: SpinLevel + 1 (None = 2 -> 3)
    for (int i = 1; i < argc; ++i)
    {
        const auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (std::strcmp(argv[i], "--analyze") == 0) return Analyze(next());
        if (std::strcmp(argv[i], "--engine") == 0)
        {
            const std::string e = next();
            engine.assign(e.begin(), e.end());
        }
        else if (std::strcmp(argv[i], "--trace") == 0) tracePath = next();
        else if (std::strcmp(argv[i], "--game") == 0) game = next();
        else if (std::strcmp(argv[i], "--engine-args") == 0) engineArgs = next();
        else if (std::strcmp(argv[i], "--label") == 0) label = next();
        else if (std::strcmp(argv[i], "--out") == 0) outTrace = next();
        else if (std::strcmp(argv[i], "--timing") == 0) timed = std::strcmp(next(), "trace") == 0;
        else if (std::strcmp(argv[i], "--spin") == 0)
        {
            const std::string s = next();
            spin = s == "full" ? 1 : s == "short" ? 2 : s == "auto" ? 0 : 3;
        }
    }
    if (engine.empty() || !tracePath)
    {
        std::printf("usage: wxl-host-files-replay --engine <exe> --trace <file> [--game <folder>] [--engine-args \"...\"] [--timing asap|trace] "
                    "[--spin none|short|full|auto] [--label <text>] [--out <engine trace>]\n       wxl-host-files-replay --analyze <trace>\n");
        return 2;
    }
    ft::Header       header{};
    std::vector<Rec> recs;
    if (!LoadTrace(tracePath, header, recs))
    {
        std::printf("cannot read the trace %s\n", tracePath);
        return 1;
    }
    const uint32_t mainThread = MainThread(recs);

    // The start, the archives in the order the client asked for them, then the file calls by posted time.
    const Rec*            start = nullptr;
    std::vector<uint32_t> archives, calls;
    for (uint32_t i = 0; i < recs.size(); ++i)
    {
        const auto kind = static_cast<ft::Kind>(recs[i].r.kind);
        if (kind == ft::Kind::FilesStart && !start) start = &recs[i];
        else if (kind == ft::Kind::ArchiveOpen) archives.push_back(i);
        else if (kind >= ft::Kind::FileOpen) calls.push_back(i);
    }
    const auto byPosted = [&](uint32_t a, uint32_t b) { return PostedOf(recs[a].r) < PostedOf(recs[b].r); };
    std::stable_sort(archives.begin(), archives.end(), byPosted);
    std::stable_sort(calls.begin(), calls.end(), byPosted);
    if (!start)
    {
        std::printf("the trace has no FilesStart\n");
        return 1;
    }

    // Steps per thread, and the open each read or close depends on.
    std::vector<OpenState>                    opens(recs.size());
    std::unordered_map<uint32_t, uint32_t>    openOfToken;  // trace token -> open record
    std::map<uint32_t, std::vector<Step>>     threads;
    for (uint32_t i : calls)
    {
        const ft::Record& r    = recs[i].r;
        const auto        kind = static_cast<ft::Kind>(r.kind);
        int32_t           dep  = -1;
        if (kind == ft::Kind::FileOpen)
        {
            opens[i].origData = r.dataBytes;
            if (r.result) openOfToken[r.result] = i;
        }
        else if (kind == ft::Kind::FileRead || kind == ft::Kind::FileClose)
        {
            auto it = openOfToken.find(r.a);
            if (it != openOfToken.end())
            {
                dep = static_cast<int32_t>(it->second);
                (kind == ft::Kind::FileRead ? opens[it->second].hasRead : opens[it->second].hasClose) = true;
                if (kind == ft::Kind::FileClose) openOfToken.erase(it);
            }
        }
        threads[r.caller].push_back({ i, dep });
    }

    terminal::StartOptions options;
    wchar_t                temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    options.enginePath     = engine;
    options.logPath        = std::wstring(temp) + L"wxl-host-files-replay-engine.log";
    std::string extra      = engineArgs + (outTrace.empty() ? " --file-trace off" : " --file-trace \"" + outTrace + "\" --file-trace-mib 512");
    options.extraArguments = std::wstring(extra.begin(), extra.end());
    options.forcedSpin     = spin;
    g_link.OnFatal([](const char* reason) {
        std::printf("FATAL: %s\n", reason);
        ExitProcess(3);
    });
    std::string error;
    if (!g_link.Start(options, error))
    {
        std::printf("engine did not start: %s\n", error.c_str());
        return 1;
    }
    g_link.SetActivity(Activity::Active);

    // FilesStart: base path (from --game or the trace), data path, data path 2, locale.
    {
        const ft::Record& r    = start->r;
        std::string       base = start->name.substr(0, static_cast<size_t>(r.size));
        std::string       rest = start->name.substr(static_cast<size_t>(r.size));
        if (!game.empty()) base = game.back() == '\\' ? game : game + "\\";
        protocol::FilesStart s{ static_cast<uint32_t>(base.size()), r.a, r.b, static_cast<uint32_t>(r.c) };
        protocol::FilesStartReply reply{};
        Call(protocol::MessageId::FilesStart, s, base + rest, [&](const CallReply& c) { std::memcpy(&reply, c.inlineData, sizeof(reply)); });
        if (reply.error)
        {
            std::printf("FilesStart refused: %u\n", reply.error);
            return 1;
        }
    }
    std::unordered_map<uint32_t, uint32_t> archiveToken;  // trace token -> replay token
    for (uint32_t i : archives)
    {
        const ft::Record&          r = recs[i].r;
        const uint32_t             parent = r.a ? archiveToken[r.a] : 0;
        protocol::ArchiveOpen      open{ static_cast<int32_t>(r.c), r.b, parent, static_cast<uint32_t>(recs[i].name.size()) };
        protocol::ArchiveOpenReply reply{};
        Call(protocol::MessageId::ArchiveOpen, open, recs[i].name, [&](const CallReply& c) { std::memcpy(&reply, c.inlineData, sizeof(reply)); });
        if (r.result) archiveToken[r.result] = reply.token;
    }
    protocol::FilesReport report{ static_cast<uint32_t>(archives.size()), 0, 0, 0 };
    Call(protocol::MessageId::FilesReport, report, {}, [](const CallReply&) {});

    // The file calls.
    const int64_t      frequency  = Clock::Frequency();
    const int64_t      traceStart = calls.empty() ? 0 : PostedOf(recs[calls.front()].r);
    std::vector<Result> results(threads.size());
    std::atomic<bool>  go{ false };
    std::vector<std::thread> workers;
    uint32_t           index = 0;
    std::vector<uint32_t> ids;
    int64_t            replayStart = 0;
    for (auto& [caller, steps] : threads)
    {
        ids.push_back(caller);
        Result* result = &results[index++];
        workers.emplace_back([&, result, steps = &steps] {
            std::vector<uint8_t> sink(kChunk + kWindow);
            while (!go.load(std::memory_order_acquire)) CpuRelax();
            const auto timedCall = [&](int kind, auto&& body) {
                const int64_t t0 = Clock::Now();
                body();
                result->lat[kind].Add(Micros(Clock::Now() - t0, frequency));
            };
            const auto read = [&](uint32_t token, uint64_t offset, uint32_t bytes, bool emulated) {
                protocol::FileRead ask{ token, bytes, offset };
                const int64_t      t0 = Clock::Now();
                Call(protocol::MessageId::FileRead, ask, {}, [&](const CallReply& c) {
                    protocol::FileReadReply h{};
                    std::memcpy(&h, c.inlineData, sizeof(h));
                    const uint8_t* data = c.data ? c.data : c.inlineData + sizeof(h);
                    const uint32_t n    = std::min<uint32_t>(h.bytes, static_cast<uint32_t>(sink.size()));
                    if (n) std::memcpy(sink.data(), data, n);  // the bridge copies into the client's buffer
                    result->bytes += n;
                });
                (emulated ? result->emulated : result->lat[static_cast<int>(ft::Kind::FileRead)]).Add(Micros(Clock::Now() - t0, frequency));
            };
            for (const Step& step : *steps)
            {
                const Rec& rec = recs[step.rec];
                if (timed)
                {
                    const int64_t due = replayStart + (PostedOf(rec.r) - traceStart) * frequency / header.qpcFrequency;
                    while (Clock::Now() < due) CpuRelax();
                }
                uint32_t token = 0;
                if (step.dependsOn >= 0)
                {
                    OpenState& o = opens[step.dependsOn];
                    while ((token = o.token.load(std::memory_order_acquire)) == 0xFFFFFFFFu) SwitchToThread();
                    if (token == 0) continue;  // the replay's open failed or came whole: nothing to read or close
                }
                switch (static_cast<ft::Kind>(rec.r.kind))
                {
                case ft::Kind::FileOpen:
                {
                    protocol::FileOpen      ask{ rec.r.a ? archiveToken[rec.r.a] : 0, rec.r.b, static_cast<uint32_t>(rec.name.size()),
                                                 static_cast<uint32_t>(rec.r.c) };
                    protocol::FileOpenReply h{};
                    timedCall(static_cast<int>(ft::Kind::FileOpen), [&] {
                        Call(protocol::MessageId::FileOpen, ask, rec.name, [&](const CallReply& c) {
                            std::memcpy(&h, c.inlineData, sizeof(h));
                            const uint8_t* data = c.data ? c.data : c.inlineData + sizeof(h);
                            const uint32_t n    = std::min<uint32_t>(h.dataBytes, static_cast<uint32_t>(sink.size()));
                            if (n) std::memcpy(sink.data(), data, n);
                        });
                    });
                    OpenState& o = opens[step.rec];
                    o.data.store(h.dataBytes, std::memory_order_relaxed);
                    o.token.store(h.error ? 0 : h.file, std::memory_order_release);
                    // The bridge's own reads when the open brought fewer bytes than it did in the trace, and nothing
                    // in the trace reads the file: the client read them at once (worst case), then closed it.
                    if (!h.error && h.file && h.dataBytes < o.origData && !o.hasRead)
                    {
                        read(h.file, 0, static_cast<uint32_t>(std::min<uint64_t>(kWindow, h.size)), true);
                        if (!o.hasClose)
                        {
                            protocol::FileClose close{ h.file, 0 };
                            Call(protocol::MessageId::FileClose, close, {}, [](const CallReply&) {});
                        }
                    }
                    else if (!h.error && h.file && rec.r.result == 0 && !o.hasClose)
                    {
                        // Whole in the trace (the engine closed it), kept open now: the bridge closes it.
                        protocol::FileClose close{ h.file, 0 };
                        Call(protocol::MessageId::FileClose, close, {}, [](const CallReply&) {});
                    }
                    break;
                }
                case ft::Kind::FileRead:
                {
                    uint64_t offset = rec.r.c;
                    uint32_t bytes  = rec.r.b;
                    if (step.dependsOn >= 0)
                    {
                        OpenState&     o    = opens[step.dependsOn];
                        const uint32_t have = o.data.load(std::memory_order_relaxed);
                        if (have < o.origData && offset == o.origData && !o.firstReadDone.exchange(true))
                        {
                            offset = have;
                            bytes += o.origData - have;
                        }
                    }
                    read(token, offset, bytes, false);
                    break;
                }
                case ft::Kind::FileClose:
                {
                    protocol::FileClose close{ token, 0 };
                    timedCall(static_cast<int>(ft::Kind::FileClose),
                              [&] { Call(protocol::MessageId::FileClose, close, {}, [](const CallReply&) {}); });
                    break;
                }
                case ft::Kind::FileExists:
                {
                    protocol::FileExists ask{ rec.r.b, static_cast<uint32_t>(rec.name.size()) };
                    timedCall(static_cast<int>(ft::Kind::FileExists),
                              [&] { Call(protocol::MessageId::FileExists, ask, rec.name, [](const CallReply&) {}); });
                    break;
                }
                default: break;
                }
            }
        });
    }
    replayStart = Clock::Now();
    go.store(true, std::memory_order_release);
    for (std::thread& t : workers) t.join();
    const double wallMs = Micros(Clock::Now() - replayStart, frequency) / 1000.0;
    g_link.Stop();

    // Report: one Markdown row per (role, kind).
    std::printf("\n### %s (%s, %zu file calls, %zu threads, spin %s, timing %s)\n\n", label.c_str(), engineArgs.empty() ? "defaults" : engineArgs.c_str(),
                calls.size(), threads.size(), spin == 1 ? "full" : spin == 2 ? "short" : spin == 3 ? "none" : "auto", timed ? "trace" : "asap");
    std::printf("| thread | call | n | p50 us | p99 us | sum ms |\n|---|---|---|---|---|---|\n");
    double mainBlocked = 0, mainOpens = 0;
    uint64_t bytes = 0;
    for (size_t t = 0; t < results.size(); ++t)
    {
        const bool main = ids[t] == mainThread;
        bytes += results[t].bytes;
        for (int k = static_cast<int>(ft::Kind::FileOpen); k <= static_cast<int>(ft::Kind::FileExists); ++k)
        {
            Stats& s = results[t].lat[k];
            if (s.v.empty()) continue;
            if (main) mainBlocked += s.Sum();
            if (main && k == static_cast<int>(ft::Kind::FileOpen)) mainOpens = s.Sum();
            std::printf("| %s %u | %s | %zu | %.0f | %.0f | %.1f |\n", main ? "main" : "thread", ids[t], KindName(static_cast<uint8_t>(k)), s.v.size(),
                        s.Pct(0.5), s.Pct(0.99), s.Sum() / 1000.0);
        }
        if (!results[t].emulated.v.empty())
        {
            if (main) mainBlocked += results[t].emulated.Sum();
            std::printf("| %s %u | read (bridge, emulated) | %zu | %.0f | %.0f | %.1f |\n", main ? "main" : "thread", ids[t],
                        results[t].emulated.v.size(), results[t].emulated.Pct(0.5), results[t].emulated.Pct(0.99),
                        results[t].emulated.Sum() / 1000.0);
        }
    }
    std::printf("\nwall %.1f ms; %.1f MiB read; main thread blocked in file calls %.1f ms (opens %.1f ms) = %.1f frames of 16.7 ms\n", wallMs,
                static_cast<double>(bytes) / 1048576.0, mainBlocked / 1000.0, mainOpens / 1000.0, mainBlocked / 16666.7);
    return 0;
}
