// Reads of loose files on disk for ClientFiles (DiskReads.hpp).

#include "Internal/DiskReads.hpp"

#include <algorithm>
#include <cstring>

namespace wxl::host::assets::internal {

    core::Result<size_t> ReadHandleAt(HANDLE file, bool unbuffered, uint64_t offset, std::span<std::byte> buffer) {
        if (unbuffered) {
            // FILE_FLAG_NO_BUFFERING: offsets, sizes and the buffer aligned on the sector (4 KiB covers 512-byte
            // and 4 KiB sectors). Through an aligned buffer of this thread.
            constexpr uint64_t kSector = 4096;
            thread_local std::byte* bounce = nullptr;
            thread_local size_t bounceBytes = 0;
            const uint64_t first = offset & ~(kSector - 1);
            const uint64_t last = (offset + buffer.size() + kSector - 1) & ~(kSector - 1);
            const size_t need = static_cast<size_t>(last - first);
            if (bounceBytes < need) {
                if (bounce != nullptr) {
                    VirtualFree(bounce, 0, MEM_RELEASE);
                }
                bounce = static_cast<std::byte*>(VirtualAlloc(nullptr, need, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                bounceBytes = bounce != nullptr ? need : 0;
                if (bounce == nullptr) {
                    return core::Error{"out of memory for an unbuffered read", 8};
                }
            }
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(first);
            at.OffsetHigh = static_cast<DWORD>(first >> 32);
            DWORD read = 0;
            if (!ReadFile(file, bounce, static_cast<DWORD>(need), &read, &at) && GetLastError() != ERROR_HANDLE_EOF) {
                return core::Error{"cannot read a loose file", static_cast<int64_t>(GetLastError())};
            }
            const uint64_t skip = offset - first;
            const size_t n = read > skip ? std::min<size_t>(buffer.size(), static_cast<size_t>(read - skip)) : 0;
            std::memcpy(buffer.data(), bounce + skip, n);
            return n;
        }
        size_t done = 0;
        while (done < buffer.size()) {
            OVERLAPPED at{};
            const uint64_t position = offset + done;
            at.Offset = static_cast<DWORD>(position);
            at.OffsetHigh = static_cast<DWORD>(position >> 32);
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(buffer.size() - done, 1u << 30));
            DWORD read = 0;
            if (!ReadFile(file, buffer.data() + done, chunk, &read, &at)) {
                if (GetLastError() == ERROR_HANDLE_EOF) {
                    break;
                }
                return core::Error{"cannot read a loose file", static_cast<int64_t>(GetLastError())};
            }
            if (read == 0) {
                break;
            }
            done += read;
        }
        return done;
    }

    core::Result<size_t> ReadDiskFile(const std::wstring& path, uint64_t offset, std::span<std::byte> buffer) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return core::Error{"cannot open a loose file", static_cast<int64_t>(GetLastError())};
        }
        size_t done = 0;
        OVERLAPPED at{};
        while (done < buffer.size()) {
            const uint64_t position = offset + done;
            at.Offset = static_cast<DWORD>(position);
            at.OffsetHigh = static_cast<DWORD>(position >> 32);
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(buffer.size() - done, 1u << 30));
            DWORD read = 0;
            if (!ReadFile(file, buffer.data() + done, chunk, &read, &at)) {
                const DWORD code = GetLastError();
                CloseHandle(file);
                if (code == ERROR_HANDLE_EOF) {
                    return done;
                }
                return core::Error{"cannot read a loose file", static_cast<int64_t>(code)};
            }
            if (read == 0) {
                break;
            }
            done += read;
        }
        CloseHandle(file);
        return done;
    }

} // namespace wxl::host::assets::internal
