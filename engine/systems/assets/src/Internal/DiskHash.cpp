// The client's table of loose files, rebuilt in the engine (DiskHash.hpp).

#include "Internal/DiskHash.hpp"

#include <windows.h>

#include <chrono>
#include <vector>

namespace wxl::host::assets::internal {

    namespace {

        /// The client's names are ANSI strings (it calls the A functions): keys use the same code page.
        std::string ToAnsi(std::wstring_view text) {
            if (text.empty()) {
                return {};
            }
            const int bytes = WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<size_t>(bytes), '\0');
            WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), out.data(), bytes, nullptr, nullptr);
            return out;
        }

        void LowerInPlace(std::string& text) {
            for (char& c : text) {
                c = core::ToLowerAscii(c);
            }
        }

        bool EqualsNoCaseW(std::wstring_view a, std::wstring_view b) {
            return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
        }

    } // namespace

    DiskHash::DiskHash(std::filesystem::path basePath, std::string dataPath, std::string dataPath2)
        : m_basePath(std::move(basePath)), m_dataPath(std::move(dataPath)), m_dataPath2(std::move(dataPath2)) {
    }

    const DiskHash::Entry* DiskHash::Find(std::string_view name) {
        std::lock_guard lock(m_mutex);
        if (!m_built) {
            BuildLocked();
        }
        std::string key(name);
        LowerInPlace(key);
        const auto it = m_entries.find(key);
        return it == m_entries.end() ? nullptr : &it->second;
    }

    size_t DiskHash::Size() {
        std::lock_guard lock(m_mutex);
        return m_entries.size();
    }

    double DiskHash::BuildMilliseconds() {
        std::lock_guard lock(m_mutex);
        return m_buildMs;
    }

    void DiskHash::BuildLocked() {
        const auto started = std::chrono::steady_clock::now();
        // BuildFileSystemHash 0x00424690: the base path (or "." when it is no folder), then the data path
        // inside it. s_dataPath2 is scanned too when set; the terminal sends it empty when the client's is.
        std::wstring root = m_basePath.native();
        if (root.empty() || !std::filesystem::is_directory(m_basePath)) {
            root = L".";
        }
        if (root.back() != L'\\' && root.back() != L'/') {
            root.push_back(L'\\');
        }
        ScanFolder(root, true);
        const std::wstring data = root + std::filesystem::path(m_dataPath).native();
        if (!m_dataPath.empty() && std::filesystem::is_directory(data)) {
            std::wstring dataRoot = data;
            if (dataRoot.back() != L'\\') {
                dataRoot.push_back(L'\\');
            }
            ScanFolder(dataRoot, false);
        }
        if (!m_dataPath2.empty()) {
            // Copied as is (a relative path starts from the current directory, the base path: SetPaths 0x00402B20).
            std::filesystem::path second(std::filesystem::path(m_dataPath2).native());
            if (second.is_relative()) {
                second = std::filesystem::path(root) / second;
            }
            if (std::filesystem::is_directory(second)) {
                std::wstring secondRoot = second.native();
                if (secondRoot.back() != L'\\') {
                    secondRoot.push_back(L'\\');
                }
                ScanFolder(secondRoot, false);
            }
        }
        m_built = true;
        m_buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    }

    void DiskHash::ScanFolder(const std::wstring& root, bool skipData) {
        // Folders still to visit, as relative prefixes ending in '\' (a list, not a recursion).
        std::vector<std::wstring> pending{L""};
        const std::wstring dataPath = std::filesystem::path(m_dataPath).native();
        while (!pending.empty()) {
            const std::wstring prefix = std::move(pending.back());
            pending.pop_back();
            WIN32_FIND_DATAW found{};
            HANDLE search = FindFirstFileExW((root + prefix + L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr,
                                             FIND_FIRST_EX_LARGE_FETCH);
            if (search == INVALID_HANDLE_VALUE) {
                continue;
            }
            do {
                const std::wstring_view name = found.cFileName;
                if (name == L"." || name == L"..") {
                    continue;
                }
                const std::wstring relative = prefix + std::wstring(name);
                if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    // ScanDirectoryForManifest 0x00424280: ".svn" is skipped (EqualI), and so is the folder
                    // whose relative path is the data path (String::Equal, case-sensitive).
                    if (EqualsNoCaseW(name, L".svn")) {
                        continue;
                    }
                    const std::wstring folder = relative + L"\\";
                    if (skipData && !dataPath.empty() && folder == dataPath) {
                        continue;
                    }
                    pending.push_back(folder);
                    continue;
                }
                std::string key = ToAnsi(relative);
                DiskFileType type = DiskFileType::Plain;
                const size_t slash = key.find_last_of('\\');
                const size_t dot = key.find_last_of('.');
                if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
                    const std::string_view extension = std::string_view(key).substr(dot);
                    if (core::EqualsNoCase(extension, ".bz")) {
                        type = DiskFileType::Compressed;
                    } else if (core::EqualsNoCase(extension, ".MPQ")) {
                        type = DiskFileType::Archive;
                    }
                    if (type != DiskFileType::Plain) {
                        key.resize(dot);
                    }
                }
                LowerInPlace(key);
                m_entries.try_emplace(std::move(key), Entry{root + relative, type});
            } while (FindNextFileW(search, &found));
            FindClose(search);
        }
    }

} // namespace wxl::host::assets::internal
