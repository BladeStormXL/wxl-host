// SPDX-License-Identifier: GPL-3.0-or-later
// The sample x64 host plugin's files checks (SampleHostPluginInternal.hpp): the chain-ready callbacks, the reads,
// ranges, loose files and listings of the fixture files, and the stamp query.

#include "SampleHostPluginInternal.hpp"
#include "SamplePluginProtocol.hpp"
#include "wxl/HostPluginApi.h"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace
{
    using namespace sample;
    using namespace sample::detail;

    void __cdecl OnLateChainReady(void* user)
    {
        static_cast<PluginState*>(user)->lateChainReadyCalls.fetch_add(1u, std::memory_order_acq_rel);
    }

    struct ListSink
    {
        uint32_t count     = 0;
        uint32_t stopAfter = 0;
        char     first[128]{};
    };

    int __cdecl OnListed(void* user, const char* path)
    {
        auto* sink = static_cast<ListSink*>(user);
        if (sink->count == 0) std::strncpy(sink->first, path, sizeof(sink->first) - 1);
        ++sink->count;
        return sink->stopAfter && sink->count >= sink->stopAfter ? 1 : 0;
    }

    bool PatternOk(const uint8_t* data, uint32_t offset, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
            if (data[i] != FixtureByte(offset + i)) return false;
        return true;
    }

    uint32_t ListCount(const WXL_HostFilesApi& files, const char* prefix, const char* extension, uint32_t stopAfter, ListSink* out)
    {
        ListSink sink;
        sink.stopAfter   = stopAfter;
        const uint32_t n = files.List(prefix, extension, &OnListed, &sink);
        if (out) *out = sink;
        return n;
    }
}

namespace sample::detail
{
    void __cdecl OnChainReady(void* user)
    {
        static_cast<PluginState*>(user)->chainReadyCalls.fetch_add(1u, std::memory_order_acq_rel);
    }

    void __cdecl OnFilesCheckCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call) return;
        if (!s->files)
        {
            s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        const WXL_HostFilesApi& f = *s->files;
        FilesReply              r{};
        r.chainReady = f.IsChainReady() ? 1u : 0u;

        // A callback registered once the chain is ready runs before the registration returns.
        const uint32_t lateBefore = s->lateChainReadyCalls.load(std::memory_order_acquire);
        r.lateRegistered          = f.OnChainReady(&OnLateChainReady, s) ? 1u : 0u;
        r.lateCalledAtOnce        = s->lateChainReadyCalls.load(std::memory_order_acquire) - lateBefore;

        uint8_t  buf[512] = {};
        uint32_t got      = 0;
        uint64_t size     = 0;
        r.sizeOk              = f.GetFileSize(kFixtureA, &size) && size == kFixtureASize ? 1u : 0u;
        r.fullReadOk          = f.ReadFile(kFixtureA, buf, sizeof(buf), &got) && got == kFixtureASize && PatternOk(buf, 0, got) ? 1u : 0u;
        got                   = 0;
        r.tooSmallReportsSize = !f.ReadFile(kFixtureA, buf, 100, &got) && got == kFixtureASize ? 1u : 0u;

        std::memset(buf, 0, sizeof(buf));
        got                 = 0;
        r.rangeOk           = f.ReadRange(kFixtureA, 100, buf, 50, &got) && got == 50 && PatternOk(buf, 100, 50) ? 1u : 0u;
        got                 = 0;
        const int clamped   = f.ReadRange(kFixtureA, 290, buf, 50, &got);
        r.rangeClampedBytes = clamped && PatternOk(buf, 290, got) ? got : 0xFFFFFFFFu;
        got                 = 99;
        r.rangeAtEndOk      = f.ReadRange(kFixtureA, kFixtureASize, buf, 10, &got) && got == 0 ? 1u : 0u;
        r.rangePastEndFails = !f.ReadRange(kFixtureA, kFixtureASize + 1, buf, 10, &got) ? 1u : 0u;
        r.missingFails      = !f.ReadRange(kFixtureMissing, 0, buf, 10, &got) ? 1u : 0u;

        char              path[WXL_HOST_FILES_PATH_BYTES] = {};
        WXL_HostFileStamp stamp{};
        r.looseOk = f.GetLoose(kFixtureA, path, sizeof(path), &stamp) && path[0] != '\0' && std::strstr(path, "wxltest_a.bls") &&
                            stamp.size == kFixtureASize && stamp.writeTime != 0
                        ? 1u
                        : 0u;
        WXL_HostFileStamp onlyStamp{};
        r.looseStampOnlyOk   = f.GetLoose(kFixtureA, nullptr, 0, &onlyStamp) && onlyStamp.size == kFixtureASize ? 1u : 0u;
        r.looseTooSmallFails = !f.GetLoose(kFixtureA, path, 4, nullptr) ? 1u : 0u;
        r.looseMissingFails  = !f.GetLoose(kFixtureMissing, path, sizeof(path), nullptr) ? 1u : 0u;

        ListSink first;
        r.listCount       = ListCount(f, "shaders\\", ".bls", 0, &first);
        r.listFirstOk     = std::strcmp(first.first, kFixtureAListed) == 0 ? 1u : 0u;
        r.listNoDotCount  = ListCount(f, "Shaders/", "BLS", 0, nullptr);
        r.listPrefixCount = ListCount(f, "shaders\\pixel", nullptr, 0, nullptr);
        r.listStopCount   = ListCount(f, "shaders\\", ".bls", 1, nullptr);
        r.listNoneCount   = ListCount(f, "shaders\\", ".nope", 0, nullptr);
        r.listNullFails   = f.List("shaders\\", ".bls", nullptr, nullptr) == WXL_HOST_FILES_LIST_FAILED ? 1u : 0u;
        s->host->CompleteCall(call, 0u, &r, sizeof(r));
    }

    void __cdecl OnStampQueryCall(void* user, const WXL_HostCallContext* call)
    {
        auto* s = static_cast<PluginState*>(user);
        if (!s || !s->host || !call || !s->files)
        {
            if (s && s->host && call) s->host->CompleteCall(call, 1u, nullptr, 0u);
            return;
        }
        StampReply        reply{};
        WXL_HostFileStamp stamp{};
        reply.ok        = s->files->GetLoose(kFixtureB, nullptr, 0, &stamp) ? 1u : 0u;
        reply.size      = stamp.size;
        reply.writeTime = stamp.writeTime;
        s->host->CompleteCall(call, 0u, &reply, sizeof(reply));
    }
}
