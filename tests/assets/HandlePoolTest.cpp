// The handle pool on its own, with handles that are plain numbers: growth up to the limit, waiting past
// it, and the case of an open that fails while another thread gives its handle back.

#include "Internal/HandlePool.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <ostream>
#include <thread>

using wxl::host::assets::internal::HandlePool;

namespace {

    void* Number(uintptr_t value) {
        return reinterpret_cast<void*>(value);
    }

    struct Opener {
        std::atomic<uintptr_t> next{2};

        static void* Open(void* user) {
            return Number(static_cast<Opener*>(user)->next++);
        }
    };

    std::atomic<uint32_t> g_closed{0};

    void CountClose(void*) {
        ++g_closed;
    }

} // namespace

TEST_CASE("a pool grows on demand up to its limit, and closes every handle") {
    g_closed = 0;
    Opener opener;
    {
        HandlePool pool(Number(1), 3, &Opener::Open, &CountClose, &opener);
        void* a = pool.Acquire();
        void* b = pool.Acquire();
        void* c = pool.Acquire();
        CHECK(a == Number(1));
        CHECK(b != a);
        CHECK(c != b);
        CHECK(pool.Count() == 3);

        // At the limit: a fourth borrower waits until a handle comes back, and gets that one.
        auto fourth = std::async(std::launch::async, [&] { return pool.Acquire(); });
        CHECK(fourth.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
        pool.Release(b);
        REQUIRE(fourth.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        CHECK(fourth.get() == b);
        CHECK(pool.Count() == 3);
        pool.Release(a);
        pool.Release(b);
        pool.Release(c);
    }
    CHECK(g_closed.load() == 3);
}

TEST_CASE("an open that fails does not strand its thread when a handle came back meanwhile") {
    // The only handle is borrowed; a second thread tries to open one more. While its open runs (and
    // fails), the first handle is given back: the wake-up of that release reaches nobody, so the
    // second thread must look at the free handles again instead of waiting for another release.
    struct FailingOpen {
        HandlePool* pool = nullptr;
        void* borrowed = nullptr;

        static void* Open(void* user) {
            auto* self = static_cast<FailingOpen*>(user);
            self->pool->Release(self->borrowed);
            return nullptr;
        }
    };
    FailingOpen state;
    HandlePool pool(Number(1), 2, &FailingOpen::Open, &CountClose, &state);
    state.pool = &pool;
    state.borrowed = pool.Acquire();

    auto second = std::async(std::launch::async, [&] { return pool.Acquire(); });
    const bool served = second.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    CHECK(served);
    if (!served) {
        pool.Release(Number(1)); // unblocks the stranded thread so that the test can end
    }
    CHECK(second.get() == Number(1));
    CHECK(pool.Count() == 1); // the pool stopped growing
    pool.Release(Number(1));
}
