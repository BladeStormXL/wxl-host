// The engine's log file (Log.hpp).

#include "wxl/host/foundation/Log.hpp"

#include <windows.h>

#include <cstdio>
#include <string>

namespace wxl::host::foundation
{
    namespace
    {
        SRWLOCK g_lock = SRWLOCK_INIT;
        HANDLE  g_file = INVALID_HANDLE_VALUE;
    }

    bool Log::Open(const wchar_t* path)
    {
        // Keep the previous run as <name>.previous.log, the way wxl-core keeps wxl-core.previous.log.
        std::wstring previous = path;
        const size_t dot      = previous.rfind(L'.');
        previous              = (dot == std::wstring::npos ? previous : previous.substr(0, dot)) + L".previous.log";
        MoveFileExW(path, previous.c_str(), MOVEFILE_REPLACE_EXISTING);

        AcquireSRWLockExclusive(&g_lock);
        g_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool ok = g_file != INVALID_HANDLE_VALUE;
        ReleaseSRWLockExclusive(&g_lock);
        return ok;
    }

    void Log::Close()
    {
        AcquireSRWLockExclusive(&g_lock);
        if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
        ReleaseSRWLockExclusive(&g_lock);
    }

    void Log::Line(std::string_view text)
    {
        SYSTEMTIME now;
        GetLocalTime(&now);
        char        stamp[16];
        const int   n    = std::snprintf(stamp, sizeof stamp, "[%02u:%02u:%02u] ", now.wHour, now.wMinute, now.wSecond);
        std::string line(stamp, static_cast<size_t>(n));
        line.append(text);
        line.push_back('\n');

        AcquireSRWLockExclusive(&g_lock);
        if (g_file != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            WriteFile(g_file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        }
        else
        {
            std::fwrite(line.data(), 1, line.size(), stderr);
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
}
