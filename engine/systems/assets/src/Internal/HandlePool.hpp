// A pool of handles on one resource, for a library whose handles serve one thread at a time. A thread
// borrows a handle for the length of a call; when all are borrowed the pool opens one more, up to a
// limit, and past the limit a thread waits for a handle to come back.
//
// Who writes what: every member is read and written under m_mutex, by whichever thread borrows or gives
// back. The slow part (opening a handle) runs outside the lock, so that a thread giving a handle back
// never waits for an open.

#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

namespace wxl::host::assets::internal {

    class HandlePool {
        public:
        /// Opens one more handle; null when it cannot (out of system handles or memory).
        using OpenFunction = void* (*)(void* user);
        using CloseFunction = void (*)(void* handle);

        /// @p first is a handle already open: the pool never holds fewer than one. @p limit bounds the
        /// handles open at once (at least 1).
        HandlePool(void* first, uint32_t limit, OpenFunction open, CloseFunction close, void* user);
        ~HandlePool();
        HandlePool(const HandlePool&) = delete;
        HandlePool& operator=(const HandlePool&) = delete;

        /// A handle no other thread holds; waits when the pool is at its limit and all are borrowed.
        [[nodiscard]] void* Acquire();
        void Release(void* handle);

        /// Handles opened so far.
        [[nodiscard]] uint32_t Count() const;

        /// A handle borrowed for the lifetime of this object.
        class Lease {
            public:
            explicit Lease(HandlePool& pool) : m_pool(pool), m_handle(pool.Acquire()) {
            }
            ~Lease() {
                m_pool.Release(m_handle);
            }
            Lease(const Lease&) = delete;
            Lease& operator=(const Lease&) = delete;

            [[nodiscard]] void* get() const noexcept {
                return m_handle;
            }

            private:
            HandlePool& m_pool;
            void* m_handle;
        };

        private:
        OpenFunction m_open;
        CloseFunction m_close;
        void* m_user;
        mutable std::mutex m_mutex;
        std::condition_variable m_released;
        std::vector<void*> m_free;
        std::vector<void*> m_all;
        uint32_t m_limit;
        uint32_t m_opening = 0; ///< opens in progress, outside the lock: they count against the limit
    };

} // namespace wxl::host::assets::internal
