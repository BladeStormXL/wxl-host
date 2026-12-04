// The bytes of a file read whole: one block from the program's allocator (Core/Memory.hpp), owned and
// freed by this object. One zero byte follows the data (not counted in size()), so a text parser can
// stop on it without a copy.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <cstddef>
#include <span>
#include <string_view>
#include <utility>

namespace wxl::host::assets {

    class FileData {
        public:
        FileData() = default;

        /// Allocates @p size bytes plus the trailing zero; the content is left to the caller.
        [[nodiscard]] static FileData Allocate(size_t size) {
            FileData data;
            data.m_bytes = static_cast<std::byte*>(core::AllocateBytes(size + 1, 16));
            data.m_bytes[size] = std::byte{0};
            data.m_size = size;
            return data;
        }

        ~FileData() {
            core::FreeBytes(m_bytes);
        }

        FileData(const FileData&) = delete;
        FileData& operator=(const FileData&) = delete;

        FileData(FileData&& other) noexcept
            : m_bytes(std::exchange(other.m_bytes, nullptr)), m_size(std::exchange(other.m_size, 0)) {
        }

        FileData& operator=(FileData&& other) noexcept {
            if (this != &other) {
                core::FreeBytes(m_bytes);
                m_bytes = std::exchange(other.m_bytes, nullptr);
                m_size = std::exchange(other.m_size, 0);
            }
            return *this;
        }

        [[nodiscard]] std::byte* data() noexcept {
            return m_bytes;
        }

        [[nodiscard]] const std::byte* data() const noexcept {
            return m_bytes;
        }

        [[nodiscard]] size_t size() const noexcept {
            return m_size;
        }

        [[nodiscard]] bool empty() const noexcept {
            return m_size == 0;
        }

        [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
            return {m_bytes, m_size};
        }

        [[nodiscard]] std::string_view text() const noexcept {
            return {reinterpret_cast<const char*>(m_bytes), m_size};
        }

        /// Gives the size back after a short read (never grows).
        void Shrink(size_t size) noexcept {
            if (size < m_size) {
                m_size = size;
                m_bytes[size] = std::byte{0};
            }
        }

        private:
        std::byte* m_bytes = nullptr;
        size_t m_size = 0;
    };

} // namespace wxl::host::assets
