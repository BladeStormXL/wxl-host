// SPDX-License-Identifier: GPL-3.0-or-later
// A file trace (protocol/FileTrace.hpp) as FilesReplay reads it: its records with their names, the loader, the
// percentiles of a sample, the records' kind names, posted times and main thread, and the --analyze summary. Defined in
// FilesReplayTrace.cpp.

#pragma once

#include "wxl/host/protocol/FileTrace.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace filesreplay
{
    namespace ft = wxl::host::protocol::filetrace;

    struct Rec
    {
        ft::Record  r{};
        std::string name;
    };

    bool LoadTrace(const char* path, ft::Header& header, std::vector<Rec>& out);

    double Micros(int64_t ticks, int64_t frequency);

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

    const char* KindName(uint8_t kind);

    int64_t PostedOf(const ft::Record& r);

    uint32_t MainThread(const std::vector<Rec>& recs);

    /// --analyze: what the trace at @p path holds, printed; 1 when it cannot be read.
    int Analyze(const char* path);
}
