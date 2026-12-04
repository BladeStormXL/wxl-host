// Reads of loose files on disk for ClientFiles: a disk handle opened at its first use and kept, a read at
// an offset through an open handle, buffered or not (FILE_FLAG_NO_BUFFERING, the cold-start bench), and a read of a
// file of the game folder that is opened for that read only.

#pragma once

#include "wxl/host/assets/Core.hpp"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>

namespace wxl::host::assets::internal {

    /// The disk handle of a loose file, opened at its first read or touch and kept until its close.
    struct DiskHandle {
        std::wstring path;
        bool unbuffered = false;
        std::once_flag once;
        std::atomic<bool> opened{false};
        HANDLE handle = INVALID_HANDLE_VALUE;
        DWORD error = 0;

        ~DiskHandle() {
            if (handle != INVALID_HANDLE_VALUE) {
                CloseHandle(handle);
            }
        }

        /// The handle, opened by the first caller; @p openMicros gets the open's time when this call made it.
        HANDLE Get(uint32_t* openMicros) {
            std::call_once(once, [&] {
                const auto started = std::chrono::steady_clock::now();
                handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     unbuffered ? FILE_FLAG_NO_BUFFERING : FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (handle == INVALID_HANDLE_VALUE) {
                    error = GetLastError();
                }
                if (openMicros != nullptr) {
                    *openMicros = static_cast<uint32_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
                }
                opened.store(true, std::memory_order_release);
            });
            return handle;
        }
    };

    /// Reads [offset, offset + buffer.size()) of an open disk handle; fewer bytes at its end.
    [[nodiscard]] core::Result<size_t> ReadHandleAt(HANDLE file, bool unbuffered, uint64_t offset, std::span<std::byte> buffer);

    /// A loose file of the game folder, read without keeping it open: the client may write it (WTF).
    [[nodiscard]] core::Result<size_t> ReadDiskFile(const std::wstring& path, uint64_t offset, std::span<std::byte> buffer);

} // namespace wxl::host::assets::internal
