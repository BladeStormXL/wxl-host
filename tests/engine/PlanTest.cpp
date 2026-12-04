// wxl-host-engine-plan: the thread rule (wxl_docs: host/architecture/threading.md#the-rule) gives the expected
// table on its five machine profiles, and the spin level follows power and activity (wxl_docs: host/architecture/adaptive-spin.md).
// Also prints what this machine detects.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/host/runtime/Storage.hpp"
#include "wxl/host/runtime/Topology.hpp"

#include <windows.h>

#include <cstdio>

using namespace wxl::host::runtime;
using wxl::host::transport::SpinLevel;

namespace
{
    Topology Profile(uint32_t p, uint32_t t, uint32_t e)
    {
        Topology topology;
        topology.pCores   = p;
        topology.pThreads = t;
        topology.eCores   = e;
        topology.hybrid   = e > 0;
        return topology;
    }
}

TEST_CASE("thread plan: the profiles of the thread rule")
{
    struct Row
    {
        uint32_t p, t, e, reserve, requests, workers, background;
    };
    const Row rows[] = {
        { 16, 2, 0, 2, 1, 26, 0 },  // desktop 16 cores, SMT
        { 8, 2, 0, 2, 1, 10, 0 },    // laptop 8 cores, SMT
        { 6, 2, 8, 2, 0, 7, 8 },     // hybrid 6P + 8E
        { 4, 1, 0, 1, 0, 2, 0 },     // 4 cores, no SMT
        { 4, 2, 0, 1, 0, 5, 0 },     // 4 cores, SMT
    };
    for (const Row& row : rows)
    {
        const ThreadPlan plan = PlanThreads(Profile(row.p, row.t, row.e), Power{});
        CAPTURE(row.p);
        CAPTURE(row.e);
        CHECK(plan.reserve == row.reserve);
        CHECK(plan.requests == row.requests);
        CHECK(plan.workers == row.workers);
        CHECK(plan.background == row.background);
    }
    // On battery, the hybrid's background threads are halved.
    CHECK(PlanThreads(Profile(6, 2, 8), Power{ true, false }).background == 4);
    // Overrides win.
    CHECK(PlanThreads(Profile(16, 2, 0), Power{}, PlanOverrides{ 3, 0, 0 }).workers == 3);
}

TEST_CASE("io plan: the drive, the logical processors and the power")
{
    struct Row
    {
        uint32_t    p, t, e;
        StorageKind kind;
        bool        battery;
        uint32_t    latency, bulk;
    };
    const Row rows[] = {
        { 16, 2, 0, StorageKind::Nvme, false, 16, 4 },  // 16-core desktop, NVMe
        { 8, 2, 0, StorageKind::Nvme, false, 8, 4 },    // 8-core laptop, NVMe, on mains
        { 8, 2, 0, StorageKind::Nvme, true, 4, 2 },     // the same on battery
        { 6, 2, 8, StorageKind::Nvme, false, 10, 4 },   // hybrid 6P + 8E (20 logical)
        { 4, 2, 0, StorageKind::Ssd, false, 2, 2 },     // 4 cores SMT, SATA SSD
        { 16, 2, 0, StorageKind::Ssd, false, 8, 2 },    // 16 cores, SATA SSD
        { 4, 2, 0, StorageKind::Hdd, false, 2, 1 },     // HDD
        { 4, 1, 0, StorageKind::Unknown, false, 2, 2 }, // a drive that does not say: as a SATA SSD
    };
    for (const Row& row : rows)
    {
        Topology topology = Profile(row.p, row.t, row.e);
        topology.logical  = row.p * row.t + row.e;
        Storage storage;
        storage.kind     = row.kind;
        const IoPlan io  = PlanIo(topology, Power{ row.battery, false }, storage);
        CAPTURE(row.p);
        CAPTURE(static_cast<int>(row.kind));
        CHECK(io.latency == row.latency);
        CHECK(io.bulk == row.bulk);
        CHECK(io.largeBytes == (1u << 20));
    }
    Storage nvme;
    nvme.kind = StorageKind::Nvme;
    CHECK(PlanIo(Profile(16, 2, 0), Power{}, nvme, IoOverrides{ 3, 1, 0 }).latency == 3);
}

TEST_CASE("spin level: power, spare cores, activity")
{
    const ThreadPlan desktop = PlanThreads(Profile(16, 2, 0), Power{});
    const ThreadPlan hybrid  = PlanThreads(Profile(6, 2, 8), Power{});
    const ThreadPlan small   = PlanThreads(Profile(2, 2, 0), Power{});
    CHECK(ChooseSpinLevel(desktop, Power{}, true) == SpinLevel::Full);
    CHECK(ChooseSpinLevel(desktop, Power{}, false) == SpinLevel::None);
    CHECK(ChooseSpinLevel(desktop, Power{ true, false }, true) == SpinLevel::Short);
    CHECK(ChooseSpinLevel(desktop, Power{ true, true }, true) == SpinLevel::None);
    CHECK(ChooseSpinLevel(hybrid, Power{}, true) == SpinLevel::Short);
    CHECK(ChooseSpinLevel(small, Power{}, true) == SpinLevel::None);
}

TEST_CASE("this machine")
{
    const Topology   topology = DetectTopology();
    const Power      power    = DetectPower();
    const ThreadPlan plan     = PlanThreads(topology, power);
    wchar_t here[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, here);
    const Storage storage = DetectStorage(here);
    const IoPlan  io      = PlanIo(topology, power, storage);
    std::printf("cpu %s: P %u x%u, E %u, L3 %u, groups %u, logical %u, avx2 %d -> workers %u, request thread %s\n",
                topology.cpu.brand, topology.pCores, topology.pThreads, topology.eCores, topology.l3Domains, topology.groups,
                topology.logical, topology.cpu.avx2, plan.workers, plan.requests ? "spin" : "event");
    std::printf("storage %s: %s (bus %s, seek penalty %d, product %s, %s) -> io latency %u, bulk %u, large from %u KiB (%s)\n",
                storage.volume.c_str(), StorageKindName(storage.kind), storage.bus.c_str(), storage.seekPenalty, storage.product.c_str(),
                storage.how.c_str(), io.latency, io.bulk, io.largeBytes >> 10, io.reason.c_str());
    CHECK(topology.logical >= topology.pCores);
    CHECK(topology.cpu.sse42);
}
