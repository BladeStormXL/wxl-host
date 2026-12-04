// The handle pool (HandlePool.hpp).

#include "Internal/HandlePool.hpp"

#include <algorithm>

namespace wxl::host::assets::internal {

    HandlePool::HandlePool(void* first, uint32_t limit, OpenFunction open, CloseFunction close, void* user)
        : m_open(open), m_close(close), m_user(user), m_limit(std::max<uint32_t>(1, limit)) {
        m_free.push_back(first);
        m_all.push_back(first);
    }

    HandlePool::~HandlePool() {
        for (void* handle : m_all) {
            m_close(handle);
        }
    }

    void* HandlePool::Acquire() {
        std::unique_lock lock(m_mutex);
        for (;;) {
            if (!m_free.empty()) {
                void* handle = m_free.back();
                m_free.pop_back();
                return handle;
            }
            if (m_all.size() + m_opening >= m_limit) {
                m_released.wait(lock);
                continue;
            }
            ++m_opening;
            lock.unlock();
            void* handle = m_open(m_user);
            lock.lock();
            --m_opening;
            if (handle != nullptr) {
                m_all.push_back(handle);
                return handle;
            }
            // One more cannot be opened: the pool stops growing. Go around rather than wait here: a
            // handle may have come back while the lock was released, and its wake-up was for nobody.
            m_limit = static_cast<uint32_t>(m_all.size());
        }
    }

    void HandlePool::Release(void* handle) {
        {
            std::lock_guard lock(m_mutex);
            m_free.push_back(handle);
        }
        m_released.notify_one();
    }

    uint32_t HandlePool::Count() const {
        std::lock_guard lock(m_mutex);
        return static_cast<uint32_t>(m_all.size());
    }

} // namespace wxl::host::assets::internal
