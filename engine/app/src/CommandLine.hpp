// The engine's command line (wxl-host64.exe --section <name> ...): the lookups Main.cpp and the implementations of
// RenderHost.hpp share.

#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <string>

namespace wxl::host::app::cmdline
{
    /// The word after @p name, or null.
    inline const wchar_t* Arg(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (std::wcscmp(argv[i], name) == 0) return argv[i + 1];
        return nullptr;
    }

    /// Whether @p name is on the command line.
    inline bool Flag(int argc, wchar_t** argv, const wchar_t* name)
    {
        for (int i = 1; i < argc; ++i)
            if (std::wcscmp(argv[i], name) == 0) return true;
        return false;
    }

    /// The number after @p name, or @p otherwise.
    inline uint32_t Number(int argc, wchar_t** argv, const wchar_t* name, uint32_t otherwise = 0)
    {
        const wchar_t* text = Arg(argc, argv, name);
        return text ? static_cast<uint32_t>(std::wcstoul(text, nullptr, 10)) : otherwise;
    }

    /// @p text without its non-ASCII characters (each becomes '?').
    inline std::string Narrow(const wchar_t* text)
    {
        std::string out;
        for (; text && *text; ++text) out.push_back(*text < 0x80 ? static_cast<char>(*text) : '?');
        return out;
    }

    /// The folder of the running exe, with its last separator.
    inline std::wstring ExeFolder()
    {
        wchar_t path[MAX_PATH];
        const DWORD n    = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring all(path, n);
        const size_t slash = all.find_last_of(L"\\/");
        return slash == std::wstring::npos ? all : all.substr(0, slash + 1);
    }
}
