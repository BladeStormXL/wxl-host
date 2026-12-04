// wxl-host-gx-capture-bench-x86: the terminal's GX capture of the Vulkan switch, timed outside Wow.exe.
//
// A keyframe of the switch (.gxcap written by Gx.Capture in game) is turned back into what the client's device held:
// a CGxDevice image (state, matrix stacks, lights, vertex attributes, render states), its CGxPool, CGxBuf, CGxTex and
// CGxShader, the pools' bytes. Its frame is then played again through the capture's real entry points (Registers,
// Locked/Unlocking, Draw, Clear, Target, Copy, Stretch, SceneBegin, Present), as the switch calls them, for N frames:
// the first sends everything, the next ones only what the capture finds changed, as in game after the first frame.
// Printed per steady frame: the capture's cost on the calling thread by kind, the draws' steps (--detail), the stream's
// bytes by chunk kind, and a digest of what each draw gives the host (state, render states, registers, buffers with
// their pools' bytes, textures' texels, shaders' code: ids replaced by their order of appearance), so two builds of the
// capture can be compared draw for draw. With --engine, the stream goes into the real engine through the switch's
// SwitchDisplay and the last frame's image is written (--png): the image of the same frame from two builds.
//
//   wxl-host-gx-capture-bench-x86 --capture <frame.gxcap> [--frames N] [--detail] [--engine <wxl-host64.exe>]
//                           [--plugin <wxl-host-vulkan64.dll>] [--png <out.png>] [--digests <out.txt>] [--no-deltas] [--uploads]
// --plugin: the engine's Vulkan plugin, loaded into the engine with the switch selected; default: beside the engine.
// --uploads: the first frame updates every texture through its callback first (the client's update at a world's
// entry), as TexUploadDirect; the frame then sends them at their binds. After the first frame and at the end, the
// texels' line of the switch's periodic log (TakeUploadsByCallback).

#include "CaptureBenchRig.hpp"
#include "HostPortOverLink.hpp"

#include "gx/GxCapture.hpp"
#include "gx/switch/SwitchDisplay.hpp"
#include "gx/switch/VulkanPlugin.hpp"
#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/Png.hpp"
#include "wxl/host/capture/Stream.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cap   = wxl::host::capture;
namespace gxcap = wxl::host::vulkan::gx::capture;
namespace sw    = wxl::host::vulkan::gx::sw;

using namespace capturebench;

int wmain()
{
    int     argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring capture, engine, plugin, png, digests;
    uint32_t     frames = 30;
    bool         detail = false;
    bool         deltas = true;  ///< --no-deltas: the capture without deltas (state by blocks, pool data whole)
    bool         doubleStart = false;  ///< --double-start: a scene begun once more before the first frame
    bool         uploads = false;  ///< --uploads: the first frame's textures updated through their callbacks
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        const bool         more = i + 1 < argc;
        if (a == L"--capture" && more) capture = argv[++i];
        else if (a == L"--engine" && more) engine = argv[++i];
        else if (a == L"--plugin" && more) plugin = argv[++i];
        else if (a == L"--png" && more) png = argv[++i];
        else if (a == L"--digests" && more) digests = argv[++i];
        else if (a == L"--frames" && more) frames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        else if (a == L"--detail") detail = true;
        else if (a == L"--no-deltas") deltas = false;
        else if (a == L"--double-start") doubleStart = true;
        else if (a == L"--uploads") uploads = true;
    }
    if (capture.empty())
    {
        std::printf("usage: wxl-host-gx-capture-bench-x86 --capture <frame.gxcap> [--frames N] [--detail] [--engine <exe>] [--plugin <dll>] [--png <out>] [--digests <out>]\n");
        return 2;
    }
    SetThreadAffinityMask(GetCurrentThread(), 1u << 2);  // one core: the timings of one thread (core 2 assumed idle)

    Bench       bench;
    std::string error;
    if (!bench.Load(capture, error))
    {
        std::printf("capture: %s\n", error.c_str());
        return 1;
    }
    uint32_t draws = 0;
    for (const auto& e : bench.events) draws += e.id == cap::kChunkDraw;
    std::printf("capture %s: %ux%u, %zu events, %u draws, %zu textures, %zu shaders, %zu pools, %zu buffers\n", Narrow(capture).c_str(),
                bench.header.width, bench.header.height, bench.events.size(), draws, bench.textures.size(), bench.shaders.size(),
                bench.pools.size(), bench.bufs.size());

    wxl::host::terminal::TerminalLink         link;
    wxl::host::vulkan::HostPortOverLink       port{ link };
    std::unique_ptr<sw::SwitchDisplay> display;
    if (!engine.empty())
    {
        display = std::make_unique<sw::SwitchDisplay>(port);
        link.OnFatal([](const char* why) { std::printf("fatal: %s\n", why); });
        display->Register();
        wxl::host::terminal::StartOptions o;
        o.enginePath = engine;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        o.logPath        = std::wstring(tmp) + L"wxl-host-gx-capture-bench-engine.log";
        o.extraArguments = L"--workers 2";
        // The switch is Vulkan, and Vulkan is a plugin of the engine: the engine starts none of it until the plugin is loaded with
        // the switch selected. A GPU below the floor is reported by the display's start, not by stopping the engine.
        sw::VulkanPluginOptions pluginOptions;
        pluginOptions.floorFatal = false;
        std::string pluginPath = sw::Utf8(plugin);
        if (plugin.empty())
        {
            const size_t slash = engine.find_last_of(L"\\/");
            pluginPath = sw::VulkanPluginPath(sw::Utf8(slash == std::wstring::npos ? std::wstring(L".") : engine.substr(0, slash)));
        }
        if (!link.Start(o, error) || !sw::LoadVulkanPlugin(port, pluginPath, sw::VulkanPluginSettings(pluginOptions), error) ||
            !display->Start(nullptr, bench.header.width, bench.header.height, error))
        {
            std::printf("engine: %s\n", error.c_str());
            return 1;
        }
        g_sink.display = display.get();
    }

    static const gxcap::FormatTables tables{ kBitDepth, kBlockSize, kBytesPerBlock, &MipRange };
    gxcap::SetFormatTables(&tables);
    gxcap::SetDirectMode(true);
    if (!gxcap::StartLiveMirror(&LiveWrite, &LiveEnd, nullptr)) return 1;
    gxcap::SetCostDetail(detail);
    gxcap::SetDeltas(deltas);
    std::printf("capture deltas (Render.SwitchCaptureDeltas): %s\n", deltas ? "on" : "off");
    for (auto& [id, p] : bench.pools)
    {
        gxcap::PoolCreatedOrResized(p->mem, static_cast<uint32_t>(p->backing.size()));
        if (p->backing.empty()) continue;
        // The pool's bytes as the client wrote them before the frame (outside a frame: the capture's mirror).
        Put(p->writer, 0x14, static_cast<uint32_t>(p->backing.size()));
        Put(p->writer, 0x18, 0u);
        gxcap::BufData(p->writer, p->backing.data(), static_cast<uint32_t>(p->backing.size()), 0);
    }
    if (bench.regs)
        for (uint32_t s = 0; s < 2; ++s)
            for (uint32_t r = 0; r < cap::kRegisterRows; ++r)
                if (bench.regs[s].known[r]) gxcap::Registers(s, r, 1, bench.regs[s].rows[r]);
    if (doubleStart)
    {
        bench.SceneBeginOnly();
        std::printf("double start: a scene begun before the first frame's, as the client's two DeviceSetFormat calls do\n");
    }
    gxcap::TakeFrameCosts();

    std::vector<double> drawUs, dataUs, streamUs, otherUs, constUs, totalUs;
    double              steps[7] = {};
    gxcap::FrameCosts   sum{};
    std::FILE*          digestFile = digests.empty() ? nullptr : _wfopen(digests.c_str(), L"w");
    std::vector<uint32_t> image;
    for (uint32_t k = 1; k <= frames; ++k)
    {
        g_sink.frameBytes = 0;
        g_sink.model.frame = {};
        g_sink.model.drawDigests.clear();
        const uint32_t slot = (k - 1) & 1u;
        g_sink.frame.clear();
        g_sink.frame.reserve(k == 1 ? (256u << 20) : (16u << 20));
        bench.Frame(slot, uploads && k == 1);
        const gxcap::FrameCosts c = gxcap::TakeFrameCosts();
        g_sink.model.Feed(g_sink.frame.data(), g_sink.frame.size());
        if (display && !display->ReadBack(k, slot, image, error))
        {
            std::printf("frame %u: read back: %s\n", k, error.c_str());
            return 1;
        }
        const double total = c.drawUs + c.dataUs + c.uploadUs + c.streamUs + c.otherUs + c.constantsUs;
        std::printf("frame %2u: capture %7.0f us (draws %6.0f, pool data %5.0f, uploads %5.0f, constants %4.0f, stream %5.0f, rest %4.0f); "
                    "%7.1f KiB: state %.1f, render states %.1f, constants %.1f, pool data %.1f (not sent: %.1f), textures %.1f, draws %.1f, "
                    "rest %.1f; digest %016llx\n",
                    k, total, c.drawUs, c.dataUs, c.uploadUs, c.constantsUs, c.streamUs, c.otherUs, g_sink.frameBytes / 1024.0,
                    c.stateBytes / 1024.0, c.renderStateBytes / 1024.0, c.constantBytes / 1024.0, c.dataBytes / 1024.0,
                    c.dataSkippedBytes / 1024.0, c.textureBytes / 1024.0, c.drawBytes / 1024.0, c.otherBytes / 1024.0,
                    static_cast<unsigned long long>(g_sink.model.frame.h));
        if (k == 1) std::printf("frame 1's texels: %s\n", gxcap::TakeUploadsByCallback().c_str());
        if (digestFile)
        {
            std::fprintf(digestFile, "frame %u\n", k);
            for (uint64_t d : g_sink.model.drawDigests) std::fprintf(digestFile, "%016llx\n", static_cast<unsigned long long>(d));
        }
        if (k > 1)
        {
            drawUs.push_back(c.drawUs);
            dataUs.push_back(c.dataUs);
            streamUs.push_back(c.streamUs);
            otherUs.push_back(c.otherUs);
            constUs.push_back(c.constantsUs);
            totalUs.push_back(total);
            for (int i = 0; i < 7; ++i) steps[i] += c.drawStepUs[i];
            sum.stateBytes += c.stateBytes;
            sum.renderStateBytes += c.renderStateBytes;
            sum.constantBytes += c.constantBytes;
            sum.dataBytes += c.dataBytes;
            sum.dataSkippedBytes += c.dataSkippedBytes;
            sum.textureBytes += c.textureBytes;
            sum.drawBytes += c.drawBytes;
            sum.otherBytes += c.otherBytes;
        }
    }
    if (digestFile) std::fclose(digestFile);
    std::printf("steady frames' texels: %s\n", gxcap::TakeUploadsByCallback().c_str());
    auto p50 = [](std::vector<double> v) {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    const double n = frames > 1 ? frames - 1.0 : 1.0;
    std::printf("steady frames (p50 us): capture %.0f = draws %.0f + pool data %.0f + constants %.0f + stream %.0f + rest %.0f; "
                "%.0f ns a draw\n",
                p50(totalUs), p50(drawUs), p50(dataUs), p50(constUs), p50(streamUs), p50(otherUs), 1000.0 * p50(drawUs) / (draws ? draws : 1));
    if (detail)
        std::printf("draw steps (mean us a frame, with their timers): shaders %.0f, textures %.0f, buffers %.0f, device state %.0f, "
                    "render states %.0f, record %.0f\n",
                    steps[0] / n, steps[1] / n, steps[2] / n, steps[3] / n, steps[4] / n, steps[5] / n);
    std::printf("steady frames (mean KiB): state %.1f, render states %.1f, constants %.1f, pool data %.1f (not sent %.1f), textures %.1f, "
                "draws %.1f, rest %.1f; total %.1f\n",
                sum.stateBytes / 1024.0 / n, sum.renderStateBytes / 1024.0 / n, sum.constantBytes / 1024.0 / n, sum.dataBytes / 1024.0 / n,
                sum.dataSkippedBytes / 1024.0 / n, sum.textureBytes / 1024.0 / n, sum.drawBytes / 1024.0 / n, sum.otherBytes / 1024.0 / n,
                (sum.stateBytes + sum.renderStateBytes + sum.constantBytes + sum.dataBytes + sum.textureBytes + sum.drawBytes + sum.otherBytes) /
                    1024.0 / n);
    if (bench.unknownObjects) std::printf("note: %u bindings to objects the capture does not hold (bound to a dummy)\n", bench.unknownObjects);
    if (display && !png.empty())
    {
        const bool ok = cap::WritePngBgra(Narrow(png), bench.header.width, bench.header.height, image.data());
        std::printf("image of frame %u: %s%s\n", frames, Narrow(png).c_str(), ok ? "" : " (NOT written)");
    }
    gxcap::StopLiveMirror();
    if (display) display->Stop();
    link.Stop();
    return g_sink.failed ? 1 : 0;
}
