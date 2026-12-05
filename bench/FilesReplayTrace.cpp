// SPDX-License-Identifier: GPL-3.0-or-later
// The file trace's reading for FilesReplay (FilesReplayTrace.hpp): the loader, the records' kind names, posted times
// and main thread, and the --analyze summary: calls by kind and thread, their waits and services, who reads what the
// main thread opened.

#include "FilesReplayTrace.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace filesreplay
{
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
}
