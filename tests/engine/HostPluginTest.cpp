// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end integration test for dynamic x64 host plugin loading (ABI version 2): services, bidirectional plugin IPC,
// settings at load and by update, the protocol handshake, the files service over a chain made of a patch folder, the
// scheduler service with its dedicated threads, and a shared channel between the plugin and its x86 side (this test).

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "SamplePluginProtocol.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"
#include "wxl/host/protocol/VulkanOpcodes.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"
#include "wxl/host/transport/PluginShare.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
    using namespace wxl::host;
    using terminal::TerminalLink;
    using transport::CallReply;
    using transport::CallStatus;

    std::wstring g_enginePath;
    std::string  g_pluginPathUtf8;
    std::string  g_vulkanPluginUtf8;  ///< --vulkan-plugin: the Vulkan plugin's DLL; empty in a build without Vulkan

    constexpr uint32_t kAbsent = 0xFFFFFFFFu;  // WXL_HOST_SETTING_ABSENT

    std::string PathToUtf8(const std::filesystem::path& p)
    {
        const std::u8string u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }

    void StartEngine(TerminalLink& link)
    {
        REQUIRE_FALSE(g_enginePath.empty());
        REQUIRE_FALSE(g_pluginPathUtf8.empty());
        terminal::StartOptions opts;
        opts.enginePath     = g_enginePath;
        opts.extraArguments = L"--workers 2 --file-trace off";
        std::string error;
        REQUIRE_MESSAGE(link.Start(opts, error), error);
    }

    /// Calls a plugin kind that answers with a Reply inline; false when the call or the reply failed.
    template <class Reply>
    bool Query(TerminalLink& link, uint16_t kind, Reply& reply)
    {
        uint32_t   bytes  = 0;
        const auto status = link.CallCopy(kind, nullptr, 0u, &reply, sizeof(reply), &bytes, nullptr, 0u, nullptr);
        return status == CallStatus::Ok && bytes == sizeof(reply);
    }

    /// Waits until the plugin's settings were changed `count` times (OnSettings runs on the ingest thread, after the post).
    sample::SettingsReply WaitForSettings(TerminalLink& link, uint32_t count)
    {
        sample::SettingsReply settings{};
        for (int attempt = 0; attempt < 200; ++attempt)
        {
            REQUIRE(Query(link, sample::kCallSettingsQuery, settings));
            if (settings.settingsUpdates >= count) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return settings;
    }

    /// A call of the file protocol, as the terminal makes it: the fixed part, then the text.
    template <class Fixed, class OnReply>
    CallStatus FileCall(TerminalLink& link, protocol::MessageId kind, const Fixed& fixed, std::string_view tail, OnReply&& onReply)
    {
        std::vector<uint8_t> request(sizeof(Fixed) + tail.size());
        std::memcpy(request.data(), &fixed, sizeof(Fixed));
        if (!tail.empty()) std::memcpy(request.data() + sizeof(Fixed), tail.data(), tail.size());
        return link.Call(static_cast<uint32_t>(kind), request.data(), static_cast<uint32_t>(request.size()), onReply, 30000);
    }

    void WriteFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    /// A game folder made of one patch folder holding the fixture files the sample plugin reads.
    struct GameFolder
    {
        std::filesystem::path root;

        GameFolder() : root(std::filesystem::temp_directory_path() / ("wxl-host-plugin-test-" + std::to_string(GetCurrentProcessId()))) {}
        GameFolder(const GameFolder&)            = delete;
        GameFolder& operator=(const GameFolder&) = delete;
        ~GameFolder()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        std::filesystem::path Patch() const { return root / "Data" / "Patch-9.MPQ"; }
        std::filesystem::path FixtureB() const { return Patch() / "Shaders" / "Pixel" / "wxltest_b.txt"; }

        void Make() const
        {
            std::vector<uint8_t> a(sample::kFixtureASize);
            for (uint32_t i = 0; i < a.size(); ++i) a[i] = sample::FixtureByte(i);
            WriteFile(Patch() / "Shaders" / "Pixel" / "wxltest_a.bls", a);
            WriteFile(FixtureB(), std::vector<uint8_t>(10, uint8_t{ '0' }));
            WriteFile(Patch() / "Shaders" / "Vertex" / "wxltest_c.bls", std::vector<uint8_t>(64, uint8_t{ 0x42 }));
        }
    };

    /// What the client's bridge sends when it starts the file service, mounts the patch folder and reports the chain.
    void MakeChainReady(TerminalLink& link, const GameFolder& game)
    {
        const std::string base = game.root.string() + "\\";
        const std::string tail = base + "Data\\";
        protocol::FilesStart      start{ static_cast<uint32_t>(base.size()), 5, 0, 0 };
        protocol::FilesStartReply started{};
        REQUIRE(FileCall(link, protocol::MessageId::FilesStart, start, tail,
                         [&](const CallReply& r) { std::memcpy(&started, r.inlineData, sizeof(started)); }) == CallStatus::Ok);
        REQUIRE(started.error == 0);

        const std::string          folder = "Data\\Patch-9.MPQ";
        protocol::ArchiveOpen      open{ 50, 0, 0, static_cast<uint32_t>(folder.size()) };
        protocol::ArchiveOpenReply opened{};
        REQUIRE(FileCall(link, protocol::MessageId::ArchiveOpen, open, folder,
                         [&](const CallReply& r) { std::memcpy(&opened, r.inlineData, sizeof(opened)); }) == CallStatus::Ok);
        REQUIRE(opened.token != 0);

        protocol::FilesReport report{ 1, 0, 0, 0 };
        REQUIRE(FileCall(link, protocol::MessageId::FilesReport, report, std::string_view(), [](const CallReply&) {}) == CallStatus::Ok);
    }
}

TEST_CASE("host plugin loader: dynamic load, services, bidirectional messages, arena lease call, and frame hook")
{
    TerminalLink link;
    StartEngine(link);
    std::string error;

    // 1. Missing DLL fails cleanly without crashing the host.
    std::string badErr;
    CHECK_FALSE(link.LoadPlugin("Z:\\does_not_exist\\missing_plugin64.dll", "", sample::kProtocolVersion, badErr));
    CHECK_FALSE(badErr.empty());

    // 2. A protocol mismatch fails the load with both versions in the message, and leaves nothing loaded.
    CHECK_FALSE(link.LoadPlugin(g_pluginPathUtf8.c_str(), "", sample::kProtocolVersion + 1, error));
    CHECK_MESSAGE(error.find("speaks protocol 7") != std::string::npos, error);
    CHECK_MESSAGE(error.find("expects 8") != std::string::npos, error);

    // 3. Dynamic load of wxl-host-sample-plugin64.dll with its settings succeeds and is idempotent; a repeated load is
    //    still checked against the plugin's protocol.
    const std::string settings = "greeting=bonjour\r\n# a comment\r\nnumber = 42 \r\nempty=\r\n";
    REQUIRE_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), settings, sample::kProtocolVersion, error), error);
    REQUIRE_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), "", sample::kProtocolVersion, error), error);
    CHECK_FALSE(link.LoadPlugin(g_pluginPathUtf8.c_str(), "", sample::kProtocolVersion + 1, error));
    CHECK_MESSAGE(error.find("expects 8") != std::string::npos, error);

    // 4. Fire-and-forget bidirectional plugin IPC (900 -> 901).
    struct PongCapture
    {
        std::atomic<bool> received{ false };
        uint32_t          bytes = 0;
        uint8_t           data[64]{};
    } pong;

    REQUIRE(link.OnPluginMessage(
        sample::kMsgPong,
        [](void* user, uint16_t id, const void* payload, uint32_t bytes) {
            auto* cap = static_cast<PongCapture*>(user);
            if (id != sample::kMsgPong || bytes > sizeof(cap->data)) return;
            std::memcpy(cap->data, payload, bytes);
            cap->bytes = bytes;
            cap->received.store(true, std::memory_order_release);
        },
        &pong));

    const uint8_t pingPayload[16] = { 0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
                                      0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F };
    REQUIRE(link.Post(sample::kMsgPing, pingPayload, sizeof(pingPayload)));

    for (int i = 0; i < 200 && !pong.received.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    REQUIRE(pong.received.load(std::memory_order_acquire));
    REQUIRE(pong.bytes >= sizeof(pingPayload));
    for (size_t i = 0; i < sizeof(pingPayload); ++i)
        CHECK(pong.data[i] == static_cast<uint8_t>(pingPayload[i] ^ 0x5Au));

    // 5. Synchronous plugin call with inline reply + 128 KiB shared-memory arena lease (902).
    const uint32_t              reqWords[2] = { 128u * 1024u, 0x7Bu };
    sample::LeaseReplyHeader    hdr{};
    uint32_t                    replyBytes = 0;
    std::vector<uint8_t>        arenaBuf(128u * 1024u);
    uint32_t                    dataBytes = 0;

    const auto callStatus = link.CallCopy(sample::kCallLeaseEcho, reqWords, sizeof(reqWords), &hdr, sizeof(hdr), &replyBytes,
                                          arenaBuf.data(), static_cast<uint32_t>(arenaBuf.size()), &dataBytes);
    REQUIRE(callStatus == CallStatus::Ok);
    REQUIRE(replyBytes == sizeof(hdr));
    CHECK(hdr.magic == sample::kServiceMagic);
    CHECK(hdr.byteCount == 128u * 1024u);
    CHECK(hdr.xorSeed == 0x7Bu);
    REQUIRE(dataBytes == 128u * 1024u);
    bool patternOk = true;
    for (uint32_t i = 0; i < dataBytes; ++i)
    {
        if (arenaBuf[i] != static_cast<uint8_t>((i + 0x7Bu) & 0xFFu))
        {
            patternOk = false;
            break;
        }
    }
    CHECK(patternOk);

    // 6. FrameEnd hook + built-in host services (version 2 only) + inter-plugin service registry (903).
    link.FrameBegin(42u, 16667u);
    link.FrameEnd(42u);

    sample::StateReply state{};
    for (int attempt = 0; attempt < 50; ++attempt)
    {
        REQUIRE(Query(link, sample::kCallQueryState, state));
        if (state.lastFrame == 42u) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(state.startedCount == 1u);
    CHECK(state.lastFrame == 42u);
    CHECK(state.hasScheduler == 1u);
    CHECK(state.hasFiles == 1u);
    CHECK(state.serviceRoundTripOk == 1u);
    CHECK(state.badVersionNullOk == 1u);
    CHECK(state.oldVersionsNullOk == 1u);
    CHECK(state.channelCreated == 1u);

    // 7. Settings given at load (UTF-8 lines, comments and blanks skipped, values trimmed), then replaced by a message.
    sample::SettingsReply cfg{};
    REQUIRE(Query(link, sample::kCallSettingsQuery, cfg));
    CHECK(cfg.entryGreetingOk == 1u);
    CHECK(cfg.settingsUpdates == 0u);
    CHECK(std::string(cfg.greeting) == "bonjour");
    CHECK(cfg.greetingLen == 7u);
    CHECK(cfg.number == 42u);
    CHECK(cfg.emptyLen == 0u);
    CHECK(cfg.bigLen == kAbsent);
    CHECK(cfg.missingAbsent == 1u);
    CHECK(cfg.truncLen == 7u);
    CHECK(std::string(cfg.trunc) == "bon");

    REQUIRE_MESSAGE(link.UpdatePluginSettings(sample::kPluginName, "greeting=salut\nnumber=43\n", error), error);
    cfg = WaitForSettings(link, 1u);
    CHECK(cfg.settingsUpdates == 1u);
    CHECK(std::string(cfg.greeting) == "salut");
    CHECK(cfg.number == 43u);
    CHECK(cfg.emptyLen == kAbsent);  // an update replaces the whole block
    CHECK(cfg.truncLen == 5u);

    // 8. The shared channel: this test is the x86 side. The plugin created it and wrote its magic; a value written here
    //    and signalled to the plugin's dedicated thread comes back complemented.
    transport::SharedChannel ring;
    std::string              shareError;
    REQUIRE_MESSAGE(ring.Open(GetCurrentProcessId(), sample::kPluginName, sample::kChannel, sample::kChannelBytes, shareError),
                    shareError);
    CHECK_FALSE(ring.Created());
    CHECK(ring.Bytes() >= sample::kChannelBytes);
    auto* words = static_cast<volatile uint32_t*>(ring.Base());
    CHECK(words[sample::kRingMagicWord] == sample::kRingMagic);
    CHECK(WaitForSingleObject(ring.EventForX86(), 2000) == WAIT_OBJECT_0);  // the ready signal of OnStart
    words[sample::kRingValueWord] = 0xC0FFEEu;
    SetEvent(ring.EventForX64());
    REQUIRE(WaitForSingleObject(ring.EventForX86(), 2000) == WAIT_OBJECT_0);
    CHECK(words[sample::kRingEchoWord] == ~0xC0FFEEu);
    REQUIRE(Query(link, sample::kCallQueryState, state));
    CHECK(state.threadWakes == 1u);
    CHECK(state.echoValue == 0xC0FFEEu);

    // 9. The scheduler service: task sets, a refused duplicate name, and a dedicated thread that submits work itself.
    sample::SchedulerReply sched{};
    REQUIRE(Query(link, sample::kCallSchedulerCheck, sched));
    CHECK(sched.workers >= 1u);
    CHECK(sched.threadCount >= sched.workers + 1u);
    CHECK(sched.submitOk == 1u);
    CHECK(sched.itemsDone == 100000u);
    CHECK(sched.badIndex == 0u);
    CHECK(sched.zeroSizeNull == 1u);
    CHECK(sched.nullFnNull == 1u);
    CHECK(sched.pollOk == 1u);
    CHECK(sched.duplicateRefused == 1u);
    CHECK(sched.explicitStopOk == 1u);
    CHECK(sched.wakeCalled == 1u);
    CHECK(sched.threadSubmitOk == 1u);

    // 10. The files service. The chain is not ready until the client's archives are reported; the callback registered in
    //     OnStart has not run. Then a patch folder is mounted and the callbacks run, once.
    CHECK(state.chainReady == 0u);
    CHECK(state.chainReadyCalls == 0u);
    GameFolder game;
    game.Make();
    MakeChainReady(link, game);
    REQUIRE(Query(link, sample::kCallQueryState, state));
    CHECK(state.chainReady == 1u);
    CHECK(state.chainReadyCalls == 1u);

    sample::FilesReply files{};
    REQUIRE(Query(link, sample::kCallFilesCheck, files));
    CHECK(files.chainReady == 1u);
    CHECK(files.lateRegistered == 1u);
    CHECK(files.lateCalledAtOnce == 1u);
    CHECK(files.sizeOk == 1u);
    CHECK(files.fullReadOk == 1u);
    CHECK(files.tooSmallReportsSize == 1u);
    CHECK(files.rangeOk == 1u);
    CHECK(files.rangeClampedBytes == 10u);
    CHECK(files.rangeAtEndOk == 1u);
    CHECK(files.rangePastEndFails == 1u);
    CHECK(files.missingFails == 1u);
    CHECK(files.looseOk == 1u);
    CHECK(files.looseStampOnlyOk == 1u);
    CHECK(files.looseTooSmallFails == 1u);
    CHECK(files.looseMissingFails == 1u);
    CHECK(files.listCount == 2u);
    CHECK(files.listFirstOk == 1u);
    CHECK(files.listNoDotCount == 2u);
    CHECK(files.listPrefixCount == 2u);
    CHECK(files.listStopCount == 1u);
    CHECK(files.listNoneCount == 0u);
    CHECK(files.listNullFails == 1u);
    REQUIRE(Query(link, sample::kCallQueryState, state));
    CHECK(state.chainReadyCalls == 1u);

    // The stamp of a loose file follows the file on disk: size and write time.
    sample::StampReply before{};
    REQUIRE(Query(link, sample::kCallStampQuery, before));
    CHECK(before.ok == 1u);
    CHECK(before.size == 10u);
    CHECK(before.writeTime != 0u);
    WriteFile(game.FixtureB(), std::vector<uint8_t>(25, uint8_t{ '1' }));
    std::error_code ec;
    std::filesystem::last_write_time(game.FixtureB(), std::filesystem::last_write_time(game.FixtureB(), ec) + std::chrono::seconds(5), ec);
    sample::StampReply after{};
    REQUIRE(Query(link, sample::kCallStampQuery, after));
    CHECK(after.size == 25u);
    CHECK(after.writeTime != before.writeTime);

    // 11. Stop: the host joins the plugin's dedicated threads before it calls OnStop, which marks the section it shares.
    link.Stop();
    CHECK(words[sample::kRingStopWord] == sample::kStopJoined);
}

TEST_CASE("host plugin loader: a settings block larger than the call's payload, replaced by a message, and the limits")
{
    TerminalLink link;
    StartEngine(link);
    std::string error;

    const std::string big      = std::string(3000, 'x');
    const std::string settings = "greeting=big\nbig=" + big + "\nnumber=5\n";
    REQUIRE(settings.size() > protocol::plugins::kMaxInlineSettingsBytes);

    // A mismatch fails the load after the staged block was consumed; the next load stages a new block.
    CHECK_FALSE(link.LoadPlugin(g_pluginPathUtf8.c_str(), settings, sample::kProtocolVersion + 1, error));
    CHECK_MESSAGE(error.find("speaks protocol 7") != std::string::npos, error);
    REQUIRE_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), settings, sample::kProtocolVersion, error), error);

    sample::SettingsReply cfg{};
    REQUIRE(Query(link, sample::kCallSettingsQuery, cfg));
    CHECK(cfg.bigLen == big.size());
    CHECK(cfg.number == 5u);
    CHECK(std::string(cfg.greeting) == "big");

    // A block over the limit is refused before anything is sent.
    const std::string tooLarge(protocol::plugins::kMaxPluginSettingsBytes + 1u, 'a');
    CHECK_FALSE(link.LoadPlugin(g_pluginPathUtf8.c_str(), tooLarge, sample::kProtocolVersion, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(link.UpdatePluginSettings(sample::kPluginName, tooLarge, error));
    CHECK_FALSE(link.UpdatePluginSettings("", "a=b", error));

    // An update carries a large block as well, and replaces the earlier one.
    const std::string bigger(20000, 'y');
    REQUIRE_MESSAGE(link.UpdatePluginSettings(sample::kPluginName, "big=" + bigger + "\n", error), error);
    cfg = WaitForSettings(link, 1u);
    CHECK(cfg.settingsUpdates == 1u);
    CHECK(cfg.bigLen == bigger.size());
    CHECK(cfg.number == kAbsent);
    CHECK(cfg.greetingLen == kAbsent);

    link.Stop();
}

TEST_CASE("host plugin loader: a core without the Vulkan plugin refuses the terminal's load with a clear reason")
{
    TerminalLink link;
    StartEngine(link);

    // The folder holds no wxl-host-vulkan64.dll, as the folder of a core built or installed without the plugin.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("wxl-host-no-plugin-" + std::to_string(GetCurrentProcessId()));
    const std::string           missing = PathToUtf8(folder / protocol::vulkan::kPluginFile);
    const std::string           settings = std::string(protocol::vulkan::settings::kVulkanBackend) + "=1\n";
    std::string                 error;
    CHECK_FALSE(link.LoadPlugin(missing.c_str(), settings, protocol::vulkan::kProtocolVersion, error));
    CHECK_MESSAGE(error.find("plugin not found") != std::string::npos, error);
    CHECK_MESSAGE(error.find("without it") != std::string::npos, error);

    // The engine goes on: another plugin loads.
    CHECK_MESSAGE(link.LoadPlugin(g_pluginPathUtf8.c_str(), "", sample::kProtocolVersion, error), error);
    link.Stop();
}

TEST_CASE("host plugin loader: the Vulkan plugin loads with the switch off, declares its name and protocol, and stops")
{
    if (g_vulkanPluginUtf8.empty())
    {
        MESSAGE("no Vulkan plugin given (--vulkan-plugin): this build has no Vulkan");
        return;
    }
    TerminalLink link;
    StartEngine(link);
    std::string error;

    // The switch and the probe off: the plugin starts nothing (no Vulkan loader, no thread) and answers to nothing.
    const std::string settings = std::string(protocol::vulkan::settings::kVulkanBackend) + "=0\n" + protocol::vulkan::settings::kProbe + "=0\n";
    // Another protocol version fails the load, naming both.
    CHECK_FALSE(link.LoadPlugin(g_vulkanPluginUtf8.c_str(), settings, protocol::vulkan::kProtocolVersion + 1, error));
    CHECK_MESSAGE(error.find(protocol::vulkan::kPluginName) != std::string::npos, error);
    CHECK_MESSAGE(error.find("speaks protocol 1") != std::string::npos, error);
    REQUIRE_MESSAGE(link.LoadPlugin(g_vulkanPluginUtf8.c_str(), settings, protocol::vulkan::kProtocolVersion, error), error);
    // A second load of the same file is accepted as already loaded.
    CHECK_MESSAGE(link.LoadPlugin(g_vulkanPluginUtf8.c_str(), "", protocol::vulkan::kProtocolVersion, error), error);
    link.Stop();
}

int wmain(int argc, wchar_t** argv)
{
    std::vector<std::string> narrowArgs;
    std::vector<const char*> ptrs;
    narrowArgs.reserve(static_cast<size_t>(argc));

    for (int i = 0; i < argc; ++i)
    {
        if (std::wcscmp(argv[i], L"--engine") == 0 && i + 1 < argc)
        {
            g_enginePath = argv[++i];
            continue;
        }
        if (std::wcscmp(argv[i], L"--plugin") == 0 && i + 1 < argc)
        {
            g_pluginPathUtf8 = PathToUtf8(std::filesystem::path(argv[++i]));
            continue;
        }
        if (std::wcscmp(argv[i], L"--vulkan-plugin") == 0 && i + 1 < argc)
        {
            g_vulkanPluginUtf8 = PathToUtf8(std::filesystem::path(argv[++i]));
            continue;
        }
        narrowArgs.push_back(PathToUtf8(std::filesystem::path(argv[i])));
    }
    for (const auto& s : narrowArgs) ptrs.push_back(s.c_str());

    doctest::Context ctx;
    ctx.applyCommandLine(static_cast<int>(ptrs.size()), ptrs.data());
    return ctx.run();
}
