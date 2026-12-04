// A file written whole or not at all (AtomicFile.hpp).

#include "wxl/host/foundation/AtomicFile.hpp"

#include <windows.h>

#include <algorithm>
#include <string>

namespace wxl::host::foundation
{
    bool WriteFileAtomically(const std::filesystem::path& path, std::span<const std::byte> bytes)
    {
        // Beside the file (a move stays on its volume), named for this thread so two writers never share one.
        std::filesystem::path temporary = path;
        temporary += L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
        const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        bool written = true;
        for (size_t done = 0; written && done < bytes.size();)
        {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 1u << 30));
            DWORD       n     = 0;
            written           = WriteFile(file, bytes.data() + done, chunk, &n, nullptr) && n == chunk;
            done += n;
        }
        CloseHandle(file);
        if (written && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        DeleteFileW(temporary.c_str());
        return false;
    }
}
