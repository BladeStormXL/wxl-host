// wxl-host-transport-<arch>: the rings, the doorbell, the slots and the arena, in one process (both ends on threads),
// built in x86 and in x64. The cross-process tests are in tests/terminal/LinkTest.cpp.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/host/transport/Endpoint.hpp"
#include "wxl/host/transport/Security.hpp"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

using namespace wxl::host::transport;
namespace protocol = wxl::host::protocol;

namespace
{
    /// A section in this process, with unnamed events, as the terminal would lay it out.
    struct LocalSection
    {
        MappedSection  section;
        SectionHeader* header = nullptr;
        Event          consumers[kConsumerCount];
        Event          slots[kSyncSlots];
        HANDLE         slotHandles[kSyncSlots];

        explicit LocalSection(uint32_t forcedSpin = 0)
        {
            REQUIRE(section.Create(nullptr, nullptr));
            const Layout layout = PlanLayout();
            REQUIRE(section.Commit(layout.committedBytes));
            header = &section.Header();
            InitHeader(*header, layout, GetCurrentProcessId(), 0, forcedSpin, static_cast<uint8_t*>(section.Base()));
            for (auto& e : consumers) e = Event::Local();
            for (uint32_t i = 0; i < kSyncSlots; ++i)
            {
                slots[i]       = Event::Local();
                slotHandles[i] = slots[i].Handle();
            }
        }
        HANDLE ConsumerEvent(Consumer c) { return consumers[static_cast<uint32_t>(c)].Handle(); }
    };

    struct Ring
    {
        std::vector<uint8_t> memory;
        RingWriter           writer;
        RingReader           reader;
        explicit Ring(uint32_t capacity) : memory(sizeof(RingControl) + capacity + 64)
        {
            auto* control = reinterpret_cast<RingControl*>((reinterpret_cast<uintptr_t>(memory.data()) + 63) & ~uintptr_t(63));
            ResetRing(control);
            uint8_t* data = reinterpret_cast<uint8_t*>(control + 1);
            writer        = RingWriter(control, data, capacity);
            reader        = RingReader(control, data, capacity);
        }
    };
}

TEST_CASE("layout: the section plan fits and validates")
{
    const Layout layout = PlanLayout();
    CHECK(layout.committedBytes <= kSectionBytes);
    CHECK(layout.arenaOffset % kArenaPageBytes == 0);
    LocalSection s;
    CHECK(Validate(*s.header, kSectionBytes) == Refuse::None);
    s.header->schemaHash ^= 1;
    CHECK(Validate(*s.header, kSectionBytes) == Refuse::Protocol);
    s.header->schemaHash ^= 1;
    s.header->magic = 0;
    CHECK(Validate(*s.header, kSectionBytes) == Refuse::BadMagic);
    s.header->magic         = kMagic;
    s.header->layoutVersion = 1;
    CHECK(Validate(*s.header, kSectionBytes) == Refuse::LayoutVersion);
    s.header->layoutVersion = kLayoutVersion;
    s.header->arenaOffset += 8;
    CHECK(Validate(*s.header, kSectionBytes) == Refuse::Section);
}

TEST_CASE("ring: records keep their bytes, wrap with padding, refuse when full")
{
    Ring r(4096);
    uint8_t payload[1000];
    for (int i = 0; i < 1000; ++i) payload[i] = static_cast<uint8_t>(i * 7);

    uint32_t written = 0, read = 0;
    for (int round = 0; round < 50; ++round)
    {
        // Three records of 1000 bytes fit (3 x 1008 = 3024), a fourth does not.
        int n = 0;
        while (r.writer.TryWrite(42, payload, 1000)) ++n;
        CHECK(n >= 2);
        written += n;
        RecordView view;
        while (r.reader.Peek(view))
        {
            CHECK(view.id == 42);
            CHECK(view.size == 1000);
            CHECK(std::memcmp(view.payload, payload, 1000) == 0);
            r.reader.Pop();
            ++read;
        }
    }
    CHECK(read == written);
    CHECK(r.writer.Reserve(42, r.writer.MaxPayload() + 1) == nullptr);
    CHECK(r.writer.Reserve(0, 8) == nullptr);  // id 0 is padding
}

TEST_CASE("ring: one producer thread, one consumer thread, nothing lost or reordered")
{
    Ring                  r(1 << 16);
    constexpr uint32_t    kCount = 2'000'000;
    std::thread producer([&] {
        for (uint32_t i = 0; i < kCount;)
        {
            const uint32_t size = 4 + (i % 61) * 4;
            uint8_t*       at   = r.writer.Reserve(7, size);
            if (!at)
            {
                CpuRelax();
                continue;
            }
            std::memcpy(at, &i, 4);
            for (uint32_t k = 4; k < size; ++k) at[k] = static_cast<uint8_t>(i + k);
            r.writer.Commit();
            ++i;
        }
    });
    uint32_t expected = 0;
    bool     ok       = true;
    while (expected < kCount)
    {
        RecordView view;
        if (!r.reader.Peek(view)) continue;
        uint32_t value;
        std::memcpy(&value, view.payload, 4);
        const uint32_t size = 4 + (expected % 61) * 4;
        ok = ok && value == expected && view.size >= size && (size == 4 || view.payload[size - 1] == static_cast<uint8_t>(expected + size - 1));
        r.reader.Pop();
        ++expected;
    }
    producer.join();
    CHECK(ok);
}

TEST_CASE("outbox/inbox: several producer threads, doorbell, event wake-ups")
{
    // Spin level none: every wait goes through the event, the path a lost wake-up would hang.
    LocalSection s(1 + static_cast<uint32_t>(SpinLevel::None));
    Outbox       out;
    Inbox        in;
    out.Init(s.section.Base(), *s.header, kTerminalFirstRing, kTerminalRingCount, BellOf(*s.header, Consumer::EngineIngest),
             s.ConsumerEvent(Consumer::EngineIngest), nullptr);
    in.Init(s.section.Base(), *s.header, kTerminalFirstRing, kTerminalRingCount, BellOf(*s.header, Consumer::EngineIngest),
            s.ConsumerEvent(Consumer::EngineIngest), nullptr);

    constexpr uint32_t kThreads = 12;  // more than the 7 dedicated rings: some share the locked ring
    constexpr uint32_t kEach    = 50'000;
    std::vector<std::thread> producers;
    for (uint32_t t = 0; t < kThreads; ++t)
    {
        producers.emplace_back([&, t] {
            for (uint32_t i = 0; i < kEach; ++i)
            {
                protocol::BenchData data{};
                data.seq  = i;
                data.pad0 = t;
                CHECK(out.Post(data));
                if ((i & 1023) == 0) Sleep(0);
            }
        });
    }
    std::vector<uint32_t> next(kThreads, 0);
    uint32_t              total = 0, disorder = 0;
    SpinBudget            budget;
    budget.SetLevel(SpinLevel::None);
    while (total < kThreads * kEach)
    {
        const uint32_t n = in.Drain([&](const RecordView& record) {
            const auto* data = record.As<protocol::BenchData>();
            if (!data || data->pad0 >= kThreads) return;
            // Per producer, order is kept even on the shared ring (one lock holder at a time).
            if (data->seq != next[data->pad0]) ++disorder;
            next[data->pad0] = data->seq + 1;
            ++total;
        });
        if (!n) REQUIRE(in.Wait(budget, 5000) != WaitOutcome::TimedOut);
    }
    for (auto& p : producers) p.join();
    CHECK(total == kThreads * kEach);
    CHECK(disorder == 0);
    CHECK(BellOf(*s.header, Consumer::EngineIngest).sleeps > 0);
}

TEST_CASE("slots: concurrent calls from many threads, inline replies and arena data")
{
    LocalSection   s(1 + static_cast<uint32_t>(SpinLevel::Short));
    SlotClient     client;
    SlotServer     server;
    ArenaAllocator arena;
    void*          base = s.section.Base();
    client.Init(base, *s.header, s.ConsumerEvent(Consumer::EngineRequests), s.slotHandles, nullptr);
    server.Init(base, *s.header, s.ConsumerEvent(Consumer::EngineRequests), s.slotHandles, nullptr);
    arena.Init(static_cast<uint8_t*>(base), s.header->arenaOffset, s.header->arenaBytes, ReleaseTable(base, *s.header));

    std::atomic<bool> stop{ false };
    std::thread       serverThread([&] {
        SpinBudget budget;
        budget.SetLevel(SpinLevel::Short);
        while (!stop.load())
        {
            const uint32_t n = server.Drain([&](const SlotRequest& request) {
                uint32_t value = 0;
                std::memcpy(&value, request.payload, 4);
                const uint32_t bytes = value % 200'000;  // 0 to ~200 KB of data
                Lease          lease{};
                uint8_t*       at = nullptr;
                if (bytes)
                {
                    while (!arena.TryAllocate(bytes, lease, at)) SwitchToThread();
                    for (uint32_t k = 0; k < bytes; k += 4096) at[k] = static_cast<uint8_t>(value + k);
                }
                const uint32_t reply = value * 3;
                server.Complete(request, 0, &reply, 4, lease);
            });
            if (!n) server.Wait(budget, 50);
        }
    });

    constexpr uint32_t       kThreads = 40;  // more callers than slots (32)
    constexpr uint32_t       kCalls   = 2000;
    std::atomic<uint32_t>    failures{ 0 };
    std::vector<std::thread> callers;
    for (uint32_t t = 0; t < kThreads; ++t)
    {
        callers.emplace_back([&, t] {
            for (uint32_t i = 0; i < kCalls; ++i)
            {
                const uint32_t value  = t * 100'003 + i * 7919;
                const CallStatus status = client.Call(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &value, 4, [&](const CallReply& r) {
                    uint32_t reply = 0;
                    std::memcpy(&reply, r.inlineData, 4);
                    const uint32_t bytes = value % 200'000;
                    bool ok = r.inlineSize == 4 && reply == value * 3 && r.dataBytes == bytes;
                    for (uint32_t k = 0; ok && k < bytes; k += 4096) ok = r.data[k] == static_cast<uint8_t>(value + k);
                    if (!ok) failures.fetch_add(1);
                });
                if (status != CallStatus::Ok) failures.fetch_add(1);
            }
        });
    }
    for (auto& c : callers) c.join();
    stop = true;
    server.Interrupt();
    serverThread.join();
    CHECK(failures.load() == 0);
    // Every lease went back: one more allocation reclaims them all.
    Lease    lease{};
    uint8_t* at = nullptr;
    REQUIRE(arena.TryAllocate(1, lease, at));
    arena.Cancel(lease);
    CHECK(arena.GetStats().usedPages == 0);
}

TEST_CASE("arena: allocation, release by tag, reclaim, full")
{
    LocalSection   s;
    ArenaAllocator arena;
    void*          base = s.section.Base();
    arena.Init(static_cast<uint8_t*>(base), s.header->arenaOffset, s.header->arenaBytes, ReleaseTable(base, *s.header));
    uint32_t* release = ReleaseTable(base, *s.header);

    std::vector<Lease> leases;
    Lease              lease;
    uint8_t*           at = nullptr;
    while (arena.TryAllocate(3 * kArenaPageBytes - 100, lease, at)) leases.push_back(lease);
    CHECK(leases.size() == arena.PageCount() / 3);
    CHECK(arena.GetStats().fullTries == 1);
    CHECK_FALSE(arena.TryAllocate(arena.MaxLeaseBytes() + 1, lease, at));

    // Release every other lease: holes of 3 pages; a 4-page lease does not fit, a 3-page one does.
    for (size_t i = 0; i < leases.size(); i += 2) ReleaseLease(release, s.header->arenaOffset, leases[i]);
    CHECK_FALSE(arena.TryAllocate(4 * kArenaPageBytes, lease, at));
    CHECK(arena.TryAllocate(3 * kArenaPageBytes, lease, at));
    for (size_t i = 1; i < leases.size(); i += 2) ReleaseLease(release, s.header->arenaOffset, leases[i]);
    ReleaseLease(release, s.header->arenaOffset, lease);
    CHECK(arena.TryAllocate(arena.MaxLeaseBytes(), lease, at));  // the whole arena, contiguous again
}
