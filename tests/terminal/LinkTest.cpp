// wxl-host-link-<arch>: the real terminal link starts the real engine (wxl-host64.exe), without Wow.exe.
// Built in x86 (the real pairing: x86 terminal, x64 engine) and in x64.
//   wxl-host-link-<arch> --engine <path to wxl-host64.exe>
// Also run as a child by the "no orphan" tests: wxl-host-link-<arch> --child <engine> <pid file>, and --child-paused, which
// holds its own threads suspended past the heartbeat timeout before it dies.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "wxl/host/terminal/TerminalLink.hpp"

#include <shellapi.h>
#include <tlhelp32.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <cstring>
#include <string>
#include <thread>

using namespace wxl::host;
using namespace wxl::host::transport;

namespace
{
    std::wstring g_engine;
    std::wstring g_self;

    std::wstring TempFile(const wchar_t* name)
    {
        wchar_t dir[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        return std::wstring(dir) + name;
    }

    terminal::StartOptions Options()
    {
        terminal::StartOptions o;
        o.enginePath     = g_engine;
        o.logPath        = TempFile(L"wxl-host-link-test-engine.log");
        o.extraArguments = L"--workers 2";
        return o;
    }

    /// Longer than the default heartbeat timeout (StartOptions::heartbeatTimeoutMs, 5000).
    constexpr DWORD kPauseMs = 6500;

    /// Every other thread of this process, suspended and resumed: the terminal as a debugger, a dump or a detour being
    /// written holds it. Nothing between the first suspend and the last resume takes a lock a held thread may own
    /// (no allocation: a fixed table).
    struct OtherThreads
    {
        std::array<HANDLE, 256> held{};
        uint32_t                count = 0;

        void Suspend()
        {
            const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 entry{};
            entry.dwSize = sizeof entry;
            for (BOOL more = Thread32First(snapshot, &entry); more && count < held.size(); more = Thread32Next(snapshot, &entry))
            {
                if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) continue;
                const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
                if (!thread) continue;
                if (SuspendThread(thread) != DWORD(-1)) held[count++] = thread;
                else CloseHandle(thread);
            }
            CloseHandle(snapshot);
        }

        void Resume()
        {
            for (uint32_t i = 0; i < count; ++i) ResumeThread(held[i]);
            for (uint32_t i = 0; i < count; ++i) CloseHandle(held[i]);
            count = 0;
        }
    };

    /// NtSuspendProcess / NtResumeProcess (ntdll): the engine as a debugger holds it.
    bool HoldProcess(HANDLE process, bool hold)
    {
        using Fn      = LONG(NTAPI*)(HANDLE);
        const auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), hold ? "NtSuspendProcess" : "NtResumeProcess")));
        return fn && fn(process) >= 0;
    }

    std::string ReadAll(const std::wstring& path)
    {
        std::ifstream in(path.c_str(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    int Child(const wchar_t* engine, const wchar_t* pidFile, bool paused)
    {
        g_engine = engine;
        terminal::TerminalLink link;
        std::string            error;
        if (!link.Start(Options(), error)) return 10;
        FILE* f = nullptr;
        _wfopen_s(&f, pidFile, L"w");
        if (!f) return 11;
        std::fprintf(f, "%u", link.EnginePid());
        std::fclose(f);
        if (paused)
        {
            // Held past the heartbeat timeout, then dead without a resume: the engine must still be there to be ended
            // with this process, and must not stay after it.
            OtherThreads others;
            others.Suspend();
            Sleep(kPauseMs);
        }
        // Die without a word: no Stop, no Shutdown, no destructor.
        TerminateProcess(GetCurrentProcess(), 9);
        return 12;
    }
}

TEST_CASE("link: handshake, calls, messages both ways, clean stop")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 };
    link.OnFatal([&](const char*) { fatal++; });
    HANDLE               echoed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<uint32_t> hello{ 0 }, replies{ 0 };
    link.OnMessage(protocol::MessageId::HelloReply, [&](const RecordView& r) {
        if (const auto* h = r.As<protocol::HelloReply>()) hello = h->schemaHash == protocol::kSchemaHash ? 1u : 2u;
    });
    link.OnMessage(protocol::MessageId::BenchEchoReply, [&](const RecordView& r) {
        if (r.As<protocol::BenchEchoReply>()->seq == 99) SetEvent(echoed);
        replies++;
    });
    std::string error;
    REQUIRE_MESSAGE(link.Start(Options(), error), error);
    MESSAGE("handshake in " << link.HandshakeMillis() << " ms, engine pid " << link.EnginePid());

    // A call with an inline reply.
    protocol::BenchEcho echo{ 7, 0, 1234 };
    protocol::BenchEchoReply reply{};
    uint32_t replySize = 0;
    CHECK(link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, &replySize,
                        nullptr, 0, nullptr) == CallStatus::Ok);
    CHECK(replySize == sizeof reply);
    CHECK(reply.seq == 7);
    CHECK(reply.sentQpc == 1234);

    // A call with arena data: 3 MB of the bench pattern.
    protocol::BenchBlob blob{ 3u << 20, 0, 0, 0, 0 };
    bool              patternOk = false;
    CHECK(link.Call(static_cast<uint32_t>(protocol::MessageId::BenchBlob), &blob, sizeof blob, [&](const CallReply& r) {
        patternOk = r.dataBytes == blob.bytes;
        const auto* words = reinterpret_cast<const uint32_t*>(r.data);
        for (uint32_t i = 0; patternOk && i < blob.bytes / 4; i += 997) patternOk = words[i] == i * 0x9E3779B1u;
    }) == CallStatus::Ok);
    CHECK(patternOk);

    // An unknown call kind.
    uint32_t nothing = 0;
    CHECK(link.Call(999, &nothing, 4, [](const CallReply&) {}) == CallStatus::Unknown);

    // Messages: terminal -> engine -> receiver thread.
    for (uint32_t i = 0; i < 100; ++i) CHECK(link.Post(protocol::BenchEcho{ i, 0, 0 }));
    CHECK(WaitForSingleObject(echoed, 5000) == WAIT_OBJECT_0);
    CHECK(hello.load() == 1);

    // Frames.
    for (uint32_t f = 1; f <= 10; ++f)
    {
        link.FrameBegin(f, 16667);
        link.FrameEnd(f);
    }

    HANDLE process = nullptr;
    DuplicateHandle(GetCurrentProcess(), link.EngineProcess(), GetCurrentProcess(), &process, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                    FALSE, 0);
    link.Stop();
    REQUIRE(WaitForSingleObject(process, 3000) == WAIT_OBJECT_0);
    DWORD code = 99;
    GetExitCodeProcess(process, &code);
    CHECK(code == 0);  // stopped by Shutdown, not killed
    CloseHandle(process);
    CHECK(fatal.load() == 0);
    CloseHandle(echoed);
}

TEST_CASE("link: the engine's death goes to the fatal handler, once")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 };
    std::string            reason;
    HANDLE                 done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    link.OnFatal([&](const char* r) {
        reason = r;
        fatal++;
        SetEvent(done);
    });
    std::string error;
    REQUIRE_MESSAGE(link.Start(Options(), error), error);
    TerminateProcess(link.EngineProcess(), 77);
    CHECK(WaitForSingleObject(done, 2000) == WAIT_OBJECT_0);
    // A call after the death fails at once, without hanging.
    uint32_t nothing = 0;
    CHECK(link.Call(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &nothing, 4, [](const CallReply&) {}, 2000) ==
          CallStatus::PeerDied);
    Sleep(300);
    CHECK(fatal.load() == 1);
    MESSAGE("fatal reason: " << reason);
    CHECK(reason.find("exit code 77") != std::string::npos);
    CloseHandle(done);
}

TEST_CASE("link: early launch, the first call waits for the handshake")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 }, ready{ 0 };
    link.OnFatal([&](const char*) { fatal++; });
    link.OnReady([&] { ready++; });
    std::string error;
    REQUIRE_MESSAGE(link.Launch(Options(), error), error);
    CHECK_FALSE(link.Ready());
    // No WaitReady: the call itself brings the link up, from this thread.
    protocol::BenchEcho      echo{ 5, 0, 77 };
    protocol::BenchEchoReply reply{};
    CHECK(link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, nullptr, nullptr, 0,
                        nullptr) == CallStatus::Ok);
    CHECK(reply.seq == 5);
    CHECK(link.Ready());
    CHECK(ready.load() == 1);
    const auto& t = link.Times();
    MESSAGE("CreateProcessW " << t.createCallMs << " ms, created at " << t.createdAtMs << ", resumed at " << t.resumedAtMs << ", ready at "
                              << t.readyAtMs << ", needed at " << t.neededAtMs << ", waited " << t.waitedMs);
    CHECK(t.readyAtMs >= t.resumedAtMs);
    // A second WaitReady returns the first outcome at once.
    CHECK(link.WaitReady(error));
    link.Stop();
    CHECK(fatal.load() == 0);
}

TEST_CASE("link: early launch then stop before anyone waited")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 };
    link.OnFatal([&](const char*) { fatal++; });
    std::string error;
    REQUIRE_MESSAGE(link.Launch(Options(), error), error);
    link.Stop();  // joins the launch thread: the engine exists by then, or never will
    CHECK(fatal.load() == 0);
    const DWORD pid = link.EnginePid();
    if (pid)
    {
        HANDLE engine = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (engine)
        {
            CHECK(WaitForSingleObject(engine, 3000) == WAIT_OBJECT_0);
            CloseHandle(engine);
        }
    }
}

TEST_CASE("link: early launch of a missing engine goes to the fatal handler at the first need")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 };
    std::string            reason;
    link.OnFatal([&](const char* r) {
        reason = r;
        fatal++;
    });
    terminal::StartOptions o = Options();
    o.enginePath             = TempFile(L"no-such-engine.exe");
    std::string error;
    REQUIRE_MESSAGE(link.Launch(o, error), error);  // the launch thread finds out, not Launch
    uint32_t nothing = 0;
    CHECK(link.Call(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &nothing, 4, [](const CallReply&) {}, 2000) ==
          CallStatus::NotStarted);
    CHECK(fatal.load() == 1);
    CHECK(reason.find("cannot start the engine") != std::string::npos);
    // Later calls fail at once; the fatal handler is not called twice.
    CHECK(link.Call(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &nothing, 4, [](const CallReply&) {}, 2000) ==
          CallStatus::NotStarted);
    CHECK(fatal.load() == 1);
}

TEST_CASE("link: a missing engine fails the start with a reason")
{
    terminal::TerminalLink link;
    terminal::StartOptions o = Options();
    o.enginePath             = TempFile(L"no-such-engine.exe");
    std::string error;
    CHECK_FALSE(link.Start(o, error));
    MESSAGE(error);
    CHECK(error.find("cannot start the engine") != std::string::npos);
}

TEST_CASE("link: a terminal paused longer than the heartbeat timeout keeps its engine")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 };
    link.OnFatal([&](const char*) { fatal++; });
    terminal::StartOptions options = Options();
    options.logPath                = TempFile(L"wxl-host-link-test-paused-terminal.log");
    DeleteFileW(options.logPath.c_str());
    std::string error;
    REQUIRE_MESSAGE(link.Start(options, error), error);

    // Every thread of the terminal but this one stands still, its watch thread included: no heartbeat.
    OtherThreads others;
    others.Suspend();
    Sleep(kPauseMs);
    const DWORD engineWhilePaused = WaitForSingleObject(link.EngineProcess(), 0);
    others.Resume();
    CHECK(engineWhilePaused == WAIT_TIMEOUT);  // the engine is still there

    // And the session goes on.
    Sleep(500);
    protocol::BenchEcho      echo{ 11, 0, 77 };
    protocol::BenchEchoReply reply{};
    CHECK(link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, nullptr, nullptr, 0,
                        nullptr) == CallStatus::Ok);
    CHECK(reply.seq == 11);
    CHECK(WaitForSingleObject(link.EngineProcess(), 0) == WAIT_TIMEOUT);
    CHECK(fatal.load() == 0);

    HANDLE process = nullptr;
    DuplicateHandle(GetCurrentProcess(), link.EngineProcess(), GetCurrentProcess(), &process, SYNCHRONIZE, FALSE, 0);
    link.Stop();
    CHECK(WaitForSingleObject(process, 3000) == WAIT_OBJECT_0);
    CloseHandle(process);
    CHECK(fatal.load() == 0);
    // The engine saw the pause and its end, and said so.
    const std::string log = ReadAll(options.logPath);
    CHECK(log.find("terminal paused") != std::string::npos);
    CHECK(log.find("terminal running again") != std::string::npos);
    CHECK(log.find("heartbeat stopped") == std::string::npos);
}

TEST_CASE("link: an engine paused longer than the heartbeat timeout is not ended")
{
    terminal::TerminalLink link;
    std::atomic<int>       fatal{ 0 }, paused{ 0 }, resumed{ 0 };
    link.OnFatal([&](const char*) { fatal++; });
    link.OnEnginePause([&](bool isPaused, uint32_t) { (isPaused ? paused : resumed)++; });
    std::string error;
    REQUIRE_MESSAGE(link.Start(Options(), error), error);

    REQUIRE(HoldProcess(link.EngineProcess(), true));
    Sleep(kPauseMs);
    CHECK(paused.load() == 1);
    CHECK(fatal.load() == 0);
    CHECK(WaitForSingleObject(link.EngineProcess(), 0) == WAIT_TIMEOUT);  // not ended with the job
    REQUIRE(HoldProcess(link.EngineProcess(), false));
    Sleep(500);
    CHECK(resumed.load() == 1);

    protocol::BenchEcho      echo{ 12, 0, 78 };
    protocol::BenchEchoReply reply{};
    CHECK(link.CallCopy(static_cast<uint32_t>(protocol::MessageId::BenchEcho), &echo, sizeof echo, &reply, sizeof reply, nullptr, nullptr, 0,
                        nullptr) == CallStatus::Ok);
    CHECK(reply.seq == 12);
    CHECK(fatal.load() == 0);
    link.Stop();
    CHECK(fatal.load() == 0);
}

namespace
{
    /// The child starts an engine, tells its pid and dies without a word (`mode`: --child, or --child-paused to die
    /// while its threads are held past the heartbeat timeout): the engine is gone with it.
    void EngineGoneWithChild(const wchar_t* mode, DWORD childTimeoutMs)
    {
        const std::wstring pidFile = TempFile(L"wxl-host-link-test-child.pid");
        DeleteFileW(pidFile.c_str());
        std::wstring        command = L"\"" + g_self + L"\" " + mode + L" \"" + g_engine + L"\" \"" + pidFile + L"\"";
        STARTUPINFOW        startup{ sizeof startup };
        PROCESS_INFORMATION info{};
        REQUIRE(CreateProcessW(g_self.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info));
        WaitForSingleObject(info.hProcess, childTimeoutMs);
        DWORD childCode = 0;
        GetExitCodeProcess(info.hProcess, &childCode);
        CloseHandle(info.hProcess);
        CloseHandle(info.hThread);
        CHECK(childCode == 9);

        FILE* f = nullptr;
        _wfopen_s(&f, pidFile.c_str(), L"r");
        REQUIRE(f);
        unsigned pid = 0;
        std::fscanf(f, "%u", &pid);
        std::fclose(f);
        REQUIRE(pid != 0);
        HANDLE engine = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (engine)
        {
            CHECK(WaitForSingleObject(engine, 2000) == WAIT_OBJECT_0);  // killed with the job
            CloseHandle(engine);
        }
    }
}

TEST_CASE("link: a terminal that dies while paused leaves no engine behind")
{
    EngineGoneWithChild(L"--child-paused", 15000 + kPauseMs);
}

TEST_CASE("link: the engine never outlives its terminal (job object)")
{
    EngineGoneWithChild(L"--child", 15000);
}

int main(int argc, char** argv)
{
    int     wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargc >= 4 && std::wcscmp(wargv[1], L"--child") == 0) return Child(wargv[2], wargv[3], false);
    if (wargc >= 4 && std::wcscmp(wargv[1], L"--child-paused") == 0) return Child(wargv[2], wargv[3], true);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    g_self = self;
    for (int i = 1; i + 1 < wargc; ++i)
        if (std::wcscmp(wargv[i], L"--engine") == 0) g_engine = wargv[i + 1];
    if (g_engine.empty() || GetFileAttributesW(g_engine.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        std::printf("engine not found: build the x64 tree first (--engine <wxl-host64.exe>)\n");
        return 2;
    }
    doctest::Context context;
    context.applyCommandLine(argc, argv);
    return context.run();
}
