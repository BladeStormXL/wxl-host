// wxl-host-task-table: the runtime scheduler's task-set table (Scheduler::Table, HostPluginApi.h): a set runs each item
// once on thread indices below GetThreadCount, a thread the scheduler does not know registers on first use, the table
// refuses work outside Start and Stop, and DrainTaskSets waits for the sets of one body only.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/HostPluginApi.h"
#include "wxl/host/runtime/Scheduler.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using namespace wxl::host::runtime;

namespace
{
    struct Count
    {
        std::atomic<uint32_t> items{ 0 };
        std::atomic<uint32_t> badIndex{ 0 };
        uint32_t              threadCount = 0;
    };

    void __cdecl CountBody(void* user, uint32_t start, uint32_t end, uint32_t threadIndex)
    {
        auto* count = static_cast<Count*>(user);
        if (threadIndex >= count->threadCount) count->badIndex.fetch_add(1u, std::memory_order_relaxed);
        count->items.fetch_add(end - start, std::memory_order_relaxed);
    }

    void __cdecl OtherBody(void* user, uint32_t start, uint32_t end, uint32_t)
    {
        static_cast<Count*>(user)->items.fetch_add(end - start, std::memory_order_relaxed);
    }

    void __cdecl SlowBody(void* user, uint32_t start, uint32_t end, uint32_t)
    {
        auto* count = static_cast<Count*>(user);
        for (volatile uint32_t spin = 0; spin < 20000u; spin = spin + 1u)
        {
        }
        count->items.fetch_add(end - start, std::memory_order_relaxed);
    }

    void StartScheduler(Scheduler& scheduler, uint32_t workers, uint32_t externalThreads)
    {
        ThreadPlan plan;
        plan.workers = workers;
        scheduler.Start(plan, IoPlan{}, externalThreads);
    }
}

TEST_CASE("a task set runs every item once, on thread indices below GetThreadCount")
{
    Scheduler scheduler;
    StartScheduler(scheduler, 3u, 0u);
    const WXL_HostSchedulerApi* table = scheduler.Table();
    REQUIRE(table != nullptr);
    CHECK(table->structSize == sizeof(WXL_HostSchedulerApi));
    CHECK(table->apiVersion == WXL_HOST_SCHEDULER_API_VERSION);
    CHECK(table->GetWorkerCount() == 3u);
    CHECK(table->GetThreadCount() >= 4u);

    Count count;
    count.threadCount = table->GetThreadCount();
    for (int round = 0; round < 20; ++round)
    {
        WXL_HostTaskSet* set = table->Submit(&CountBody, &count, 5000u, 16u);
        REQUIRE(set != nullptr);
        table->Wait(set);
    }
    CHECK(count.items.load() == 20u * 5000u);
    CHECK(count.badIndex.load() == 0u);

    WXL_HostTaskSet* set = table->Submit(&CountBody, &count, 1u, 0u);
    REQUIRE(set != nullptr);
    while (!table->IsComplete(set)) std::this_thread::yield();
    table->Wait(set);
}

TEST_CASE("Submit refuses a null body and an empty set, and any set outside Start and Stop")
{
    Scheduler scheduler;
    const WXL_HostSchedulerApi* table = scheduler.Table();
    REQUIRE(table != nullptr);
    Count count;
    CHECK(table->GetWorkerCount() == 0u);
    CHECK(table->Submit(&CountBody, &count, 10u, 1u) == nullptr);  // not started

    StartScheduler(scheduler, 2u, 0u);
    CHECK(table->Submit(nullptr, &count, 10u, 1u) == nullptr);
    CHECK(table->Submit(&CountBody, &count, 0u, 1u) == nullptr);

    scheduler.Stop();
    CHECK(table->GetWorkerCount() == 0u);
    CHECK(table->Submit(&CountBody, &count, 10u, 1u) == nullptr);  // stopped
    CHECK(count.items.load() == 0u);
}

TEST_CASE("a thread the scheduler does not know registers on first use and completes its sets")
{
    Scheduler scheduler;
    StartScheduler(scheduler, 2u, 2u);
    const WXL_HostSchedulerApi* table = scheduler.Table();

    Count count;
    count.threadCount = table->GetThreadCount();
    std::atomic<bool> ok{ false };
    std::thread       other([&] {
        WXL_HostTaskSet* set = table->Submit(&CountBody, &count, 3000u, 8u);
        if (set)
        {
            table->Wait(set);
            ok.store(true, std::memory_order_release);
        }
    });
    other.join();
    CHECK(ok.load(std::memory_order_acquire));
    CHECK(count.items.load() == 3000u);
    CHECK(count.badIndex.load() == 0u);
}

TEST_CASE("DrainTaskSets waits for the sets of the bodies asked for and leaves the others to their submitters")
{
    Scheduler scheduler;
    StartScheduler(scheduler, 2u, 0u);
    const WXL_HostSchedulerApi* table = scheduler.Table();

    Count mine, others;
    mine.threadCount   = table->GetThreadCount();
    others.threadCount = table->GetThreadCount();
    WXL_HostTaskSet* leftBehind = table->Submit(&SlowBody, &mine, 400u, 4u);
    WXL_HostTaskSet* kept       = table->Submit(&OtherBody, &others, 400u, 4u);
    REQUIRE(leftBehind != nullptr);
    REQUIRE(kept != nullptr);

    scheduler.DrainTaskSets([](WXL_HostTaskFn fn) { return fn == &SlowBody; });
    CHECK(mine.items.load() == 400u);  // the drained set ran to its end, and its handle is released

    table->Wait(kept);  // still the submitter's: waited on and released here
    CHECK(others.items.load() == 400u);
}
