// The general tools of Core.hpp that are not inline: aligned blocks, the process's memory figures and the
// arena's chunks.

#include "wxl/host/assets/Core.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <malloc.h>

namespace wxl::host::assets::core {

    void* AllocateBytes(size_t size, size_t alignment) {
        void* block = _aligned_malloc(size == 0 ? 1 : size, alignment);
        if (block == nullptr) {
            std::abort(); // an exhausted memory is an invariant broken (wxl_docs: host/architecture/design-patterns.md#error-handling)
        }
        return block;
    }

    void FreeBytes(void* pointer) noexcept {
        _aligned_free(pointer);
    }

    MemoryStats GetMemoryStats() noexcept {
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = sizeof(counters);
        if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
            return {};
        }
        return {counters.PagefileUsage, counters.PeakPagefileUsage};
    }

    LinearArena::~LinearArena() {
        while (m_chunk != nullptr) {
            Chunk* previous = m_chunk->previous;
            std::free(m_chunk);
            m_chunk = previous;
        }
    }

    void* LinearArena::AllocateSlow(size_t bytes, size_t alignment) {
        const size_t room = std::max(m_chunkBytes, bytes + alignment);
        auto* chunk = static_cast<Chunk*>(std::malloc(sizeof(Chunk) + room));
        if (chunk == nullptr) {
            std::abort();
        }
        chunk->previous = m_chunk;
        m_chunk = chunk;
        m_reserved += sizeof(Chunk) + room;
        m_cursor = reinterpret_cast<uintptr_t>(chunk + 1);
        m_end = m_cursor + room;
        return Allocate(bytes, alignment);
    }

} // namespace wxl::host::assets::core
