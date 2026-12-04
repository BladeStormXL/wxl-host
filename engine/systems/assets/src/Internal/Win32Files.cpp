// Win32 file calls (Win32Files.hpp). The scan uses FindFirstFileExW with FindExInfoBasic (no short
// names) and FIND_FIRST_EX_LARGE_FETCH (larger directory reads), both documented by Microsoft for
// faster enumeration.

#include "Internal/Win32Files.hpp"

#include <windows.h>

#include <algorithm>
#include <format>

namespace wxl::host::assets::internal {

    std::wstring Widen(std::string_view utf8) {
        if (utf8.empty()) {
            return {};
        }
        const int count = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        std::wstring out(static_cast<size_t>(count), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), count);
        return out;
    }

    std::string Narrow(std::wstring_view utf16) {
        if (utf16.empty()) {
            return {};
        }
        const int count = WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), nullptr, 0,
                                              nullptr, nullptr);
        std::string out(static_cast<size_t>(count), '\0');
        WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), out.data(), count, nullptr,
                            nullptr);
        return out;
    }

    namespace {

        bool IsDots(const wchar_t* name) noexcept {
            return name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0));
        }

        HANDLE FindFirst(const std::wstring& pattern, WIN32_FIND_DATAW& data) {
            return FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        }

        // A symbolic link or a junction: a name that stands for another place of the disk.
        bool IsLink(const WIN32_FIND_DATAW& data) noexcept {
            return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsReparseTagNameSurrogate(data.dwReserved0);
        }

        struct PendingFolder {
            std::wstring disk;  ///< the folder to list
            std::string prefix; ///< what its entries' relative paths start with: "interface\icons\"
        };

        // Lists one folder: its files go to @p tree, its subfolders to @p pending.
        void ScanFolder(const PendingFolder& folder, ScannedTree& tree, std::vector<PendingFolder>& pending) {
            WIN32_FIND_DATAW data;
            HANDLE find = FindFirst(folder.disk + L"\\*", data);
            if (find == INVALID_HANDLE_VALUE) {
                return;
            }
            do {
                if (IsDots(data.cFileName)) {
                    continue;
                }
                if (IsLink(data)) {
                    ++tree.skippedLinks;
                    continue;
                }
                std::string name = folder.prefix + Narrow(data.cFileName);
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    pending.push_back({folder.disk + L"\\" + data.cFileName, name + "\\"});
                } else {
                    const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                    tree.files.push_back({std::move(name), size});
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }

        core::Error LastError(std::string_view what, const std::filesystem::path& path) {
            const DWORD code = GetLastError();
            return core::Error{std::format("{} {}: error {}", what, Narrow(path.native()), code),
                               static_cast<int64_t>(code)};
        }

    } // namespace

    std::vector<ListedEntry> ListFolder(const std::filesystem::path& folder) {
        std::vector<ListedEntry> out;
        WIN32_FIND_DATAW data;
        HANDLE find = FindFirst(folder.native() + L"\\*", data);
        if (find == INVALID_HANDLE_VALUE) {
            return out;
        }
        do {
            if (!IsDots(data.cFileName)) {
                out.push_back({Narrow(data.cFileName), (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
        return out;
    }

    core::Result<ScannedTree> ScanTree(const std::filesystem::path& root) {
        const DWORD attributes = GetFileAttributesW(root.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return LastError("not a folder", root);
        }
        // A list of folders still to visit rather than a recursion: the depth of a tree is the disk's
        // to decide, and must not be the depth of our stack.
        ScannedTree tree;
        std::vector<PendingFolder> pending;
        pending.push_back({root.native(), {}});
        while (!pending.empty()) {
            const PendingFolder folder = std::move(pending.back());
            pending.pop_back();
            ScanFolder(folder, tree, pending);
        }
        return tree;
    }

    core::Result<FileStart> ReadFileStart(const std::filesystem::path& path, std::span<std::byte> buffer) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return LastError("cannot open", path);
        }
        FileStart start;
        LARGE_INTEGER size{};
        DWORD read = 0;
        if (!GetFileSizeEx(file, &size) || !ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            core::Error error = LastError("cannot read", path);
            CloseHandle(file);
            return error;
        }
        CloseHandle(file);
        start.read = read;
        start.fileSize = static_cast<uint64_t>(size.QuadPart);
        return start;
    }

    core::Result<size_t> ReadFileAt(const std::filesystem::path& path, uint64_t offset, std::span<std::byte> buffer) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return LastError("cannot open", path);
        }
        LARGE_INTEGER start{};
        start.QuadPart = static_cast<LONGLONG>(offset);
        if (offset != 0 && !SetFilePointerEx(file, start, nullptr, FILE_BEGIN)) {
            core::Error error = LastError("cannot seek in", path);
            CloseHandle(file);
            return error;
        }
        size_t done = 0;
        while (done < buffer.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(buffer.size() - done, 1u << 30));
            DWORD read = 0;
            if (!ReadFile(file, buffer.data() + done, chunk, &read, nullptr)) {
                core::Error error = LastError("cannot read", path);
                CloseHandle(file);
                return error;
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
