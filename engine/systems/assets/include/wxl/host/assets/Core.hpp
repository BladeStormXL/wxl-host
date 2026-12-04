// The few general tools the asset files need: an expected failure (Result), a log handle (Logger), a hash
// map, an arena for names, aligned blocks and ASCII case folding.
//
// They are kept in one header until the engine's foundation layer offers its own; then this header becomes
// a set of aliases.

#pragma once

#include <ankerl/unordered_dense.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace wxl::host::assets::core {

    // ---- Result --------------------------------------------------------------------------------------

    struct Error {
        std::string what;
        int64_t code = 0; ///< the system's or the library's own code, when there is one; else 0
    };

    /// A value, or the reason there is none. Same member names as std::expected (has_value, value,
    /// error), so that the code reads as it would with std::expected.
    template <class T>
    class [[nodiscard]] Result {
        public:
        Result(T value) : m_state(std::in_place_index<0>, std::move(value)) {
        }

        Result(Error error) : m_state(std::in_place_index<1>, std::move(error)) {
        }

        [[nodiscard]] bool has_value() const noexcept {
            return m_state.index() == 0;
        }

        explicit operator bool() const noexcept {
            return has_value();
        }

        [[nodiscard]] T& value() & {
            return std::get<0>(m_state);
        }

        [[nodiscard]] const T& value() const& {
            return std::get<0>(m_state);
        }

        [[nodiscard]] T&& value() && {
            return std::get<0>(std::move(m_state));
        }

        [[nodiscard]] const Error& error() const& {
            return std::get<1>(m_state);
        }

        private:
        std::variant<T, Error> m_state;
    };

    template <>
    class [[nodiscard]] Result<void> {
        public:
        Result() = default;

        Result(Error error) : m_error(std::move(error)), m_failed(true) {
        }

        [[nodiscard]] bool has_value() const noexcept {
            return !m_failed;
        }

        explicit operator bool() const noexcept {
            return has_value();
        }

        [[nodiscard]] const Error& error() const& {
            return m_error;
        }

        private:
        Error m_error;
        bool m_failed = false;
    };

    // ---- Logger --------------------------------------------------------------------------------------

    enum class LogLevel {
        Info,
        Warning,
        Error,
    };

    using LogSinkFunction = void (*)(void* user, LogLevel level, std::string_view line);

    /// A cheap, copyable handle to a sink chosen by the application. A default Logger drops every line.
    class Logger {
        public:
        Logger() = default;

        Logger(LogSinkFunction sink, void* user) noexcept : m_sink(sink), m_user(user) {
        }

        [[nodiscard]] bool IsEnabled() const noexcept {
            return m_sink != nullptr;
        }

        void Write(LogLevel level, std::string_view line) const {
            if (m_sink) {
                m_sink(m_user, level, line);
            }
        }

        template <class... Args>
        void Info(std::format_string<Args...> format, Args&&... args) const {
            Emit(LogLevel::Info, format, std::forward<Args>(args)...);
        }

        template <class... Args>
        void Warning(std::format_string<Args...> format, Args&&... args) const {
            Emit(LogLevel::Warning, format, std::forward<Args>(args)...);
        }

        template <class... Args>
        void Error(std::format_string<Args...> format, Args&&... args) const {
            Emit(LogLevel::Error, format, std::forward<Args>(args)...);
        }

        private:
        template <class... Args>
        void Emit(LogLevel level, std::format_string<Args...> format, Args&&... args) const {
            if (m_sink) {
                m_sink(m_user, level, std::format(format, std::forward<Args>(args)...));
            }
        }

        LogSinkFunction m_sink = nullptr;
        void* m_user = nullptr;
    };

    // ---- Hash maps -----------------------------------------------------------------------------------

    template <class Key, class Value, class Hash = ankerl::unordered_dense::hash<Key>, class Equal = std::equal_to<Key>>
    using HashMap = ankerl::unordered_dense::map<Key, Value, Hash, Equal>;

    struct StringHash {
        using is_transparent = void;
        using is_avalanching = void;

        [[nodiscard]] uint64_t operator()(std::string_view text) const noexcept {
            return ankerl::unordered_dense::hash<std::string_view>{}(text);
        }
    };

    struct StringEqual {
        using is_transparent = void;

        [[nodiscard]] bool operator()(std::string_view left, std::string_view right) const noexcept {
            return left == right;
        }
    };

    // ---- Memory --------------------------------------------------------------------------------------

    /// A block of @p size bytes aligned on @p alignment; never null (a failed allocation ends the process,
    /// the engine's rule for an exhausted memory).
    [[nodiscard]] void* AllocateBytes(size_t size, size_t alignment = alignof(std::max_align_t));

    /// Frees what AllocateBytes returned; null is accepted.
    void FreeBytes(void* pointer) noexcept;

    struct MemoryStats {
        size_t commit = 0;     ///< bytes the process has committed now
        size_t peakCommit = 0; ///< the most it ever had
    };

    [[nodiscard]] MemoryStats GetMemoryStats() noexcept;

    /// Hands out bytes from large chunks and frees them all at once: the names of the index, which live
    /// as long as the mount.
    class LinearArena {
        public:
        explicit LinearArena(size_t chunkBytes = 64 * 1024) noexcept : m_chunkBytes(chunkBytes) {
        }

        ~LinearArena();
        LinearArena(const LinearArena&) = delete;
        LinearArena& operator=(const LinearArena&) = delete;

        [[nodiscard]] void* Allocate(size_t bytes, size_t alignment = alignof(std::max_align_t)) {
            const uintptr_t aligned = (m_cursor + (alignment - 1)) & ~(static_cast<uintptr_t>(alignment) - 1);
            if (m_cursor != 0 && aligned <= m_end && bytes <= m_end - aligned) [[likely]] {
                m_cursor = aligned + bytes;
                return reinterpret_cast<void*>(aligned);
            }
            return AllocateSlow(bytes, alignment);
        }

        /// Bytes taken from the system, chunk headers included.
        [[nodiscard]] size_t BytesReserved() const noexcept {
            return m_reserved;
        }

        private:
        struct Chunk {
            Chunk* previous;
        };

        void* AllocateSlow(size_t bytes, size_t alignment);

        Chunk* m_chunk = nullptr;
        uintptr_t m_cursor = 0;
        uintptr_t m_end = 0;
        size_t m_chunkBytes = 0;
        size_t m_reserved = 0;
    };

    // ---- Text ----------------------------------------------------------------------------------------

    [[nodiscard]] constexpr char ToLowerAscii(char c) noexcept {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }

    [[nodiscard]] inline bool EqualsNoCase(std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i) {
            if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] inline std::string ToLowerAscii(std::string_view text) {
        std::string out(text);
        for (char& c : out) {
            c = ToLowerAscii(c);
        }
        return out;
    }

} // namespace wxl::host::assets::core
