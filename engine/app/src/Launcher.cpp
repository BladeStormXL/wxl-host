// wxl-host64.exe: the launcher the terminal starts. It loads the engine (wxl-host-engine64.dll, next to
// it) and runs it; nothing else, no C runtime, built byte for byte the same (/Brepro, no debug directory).
//
// Why (measured): Windows' antivirus holds the creation of a process whose exe it does
// not know yet, inside CreateProcessW, from 0.4 s to 10 s at the first start and again for 1 to 2 s at later starts
// during the first minutes; a DLL loaded into a running process is not held that way. The engine changes with every
// build, the launcher almost never: once known, it starts in about 20 ms whatever engine it loads.
//
// Exit codes (the terminal reports them): 5 the engine library is missing or has no EngineMain; else the engine's
// own (Main.cpp).

#include <windows.h>

namespace
{
    constexpr wchar_t kEngine[] = L"wxl-host-engine64.dll";

    void Say(const char* text)
    {
        DWORD        written = 0;
        const HANDLE out     = GetStdHandle(STD_ERROR_HANDLE);
        if (out && out != INVALID_HANDLE_VALUE) WriteFile(out, text, lstrlenA(text), &written, nullptr);
    }
}

extern "C" void LauncherEntry()
{
    wchar_t     path[MAX_PATH + 64];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    DWORD       slash = 0;
    for (DWORD i = 0; i < n; ++i)
        if (path[i] == L'\\' || path[i] == L'/') slash = i + 1;
    if (n == 0 || n >= MAX_PATH) ExitProcess(5);
    for (DWORD i = 0; i < sizeof kEngine / sizeof kEngine[0]; ++i) path[slash + i] = kEngine[i];

    // Its own folder and System32 only: never a DLL of the current folder.
    const HMODULE engine = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!engine)
    {
        Say("wxl-host64: cannot load wxl-host-engine64.dll next to this launcher\n");
        ExitProcess(5);
    }
    using EngineMainFn = int(__cdecl*)();
    const auto main    = reinterpret_cast<EngineMainFn>(GetProcAddress(engine, "EngineMain"));
    if (!main)
    {
        Say("wxl-host64: wxl-host-engine64.dll has no EngineMain\n");
        ExitProcess(5);
    }
    ExitProcess(static_cast<UINT>(main()));
}
