// SPDX-License-Identifier: GPL-3.0-or-later
// The messages between the terminal (x86) and the Vulkan plugin of the engine (wxl-host-vulkan64.dll, x64): the opcodes
// the plugin takes in its band of the plugin range (PluginOpcodes.hpp, 520 to 599), their structs, the plugin's name and
// protocol version, and the keys of its settings block.
//
// The terminal loads the plugin with the plugin-load call (kCallPluginLoad), passing kProtocolVersion and the settings
// block; the messages below travel as plugin messages (fire-and-forget, one struct each). The layouts are
// those of the core ids 27 to 32, which schema/protocol.lua keeps reserved.
//
// A variable part follows its struct in the payload: the UTF-8 text of RenderGpuReply and GxSwitchStatus
// (`textBytes`), the UTF-16 stream section name of GxSwitchStart (`streamNameBytes`).

#pragma once

#include "wxl/host/protocol/PluginOpcodes.hpp"
#include "wxl/host/protocol/Types.hpp"

#include <cstddef>
#include <cstdint>

namespace wxl::host::protocol::vulkan
{
    /// The name the plugin declares (WXL_HostPluginDesc::name), and the file the terminal loads beside the engine.
    inline constexpr const char* kPluginName = "wxl-host-vulkan";
    inline constexpr const char* kPluginFile = "wxl-host-vulkan64.dll";

    /// The version of the messages below, declared by the plugin and passed by the terminal's load call.
    inline constexpr uint32_t kProtocolVersion = 1;

    /// Terminal to plugin: queries the GPU the plugin chose (RenderGpuQuery).
    inline constexpr uint16_t kMessageRenderGpuQuery = 520;
    /// Plugin to terminal: the answer to RenderGpuQuery (RenderGpuReply).
    inline constexpr uint16_t kMessageRenderGpuReply = 521;
    /// Terminal to plugin: starts the session (GxSwitchStart).
    inline constexpr uint16_t kMessageGxSwitchStart = 522;
    /// Terminal to plugin: resizes the session's images (GxSwitchResize).
    inline constexpr uint16_t kMessageGxSwitchResize = 523;
    /// Plugin to terminal: the answer to a start, a resize or a stop, or a failure of the session (GxSwitchStatus).
    inline constexpr uint16_t kMessageGxSwitchStatus = 524;
    /// Terminal to plugin: stops the session (GxSwitchStop).
    inline constexpr uint16_t kMessageGxSwitchStop = 525;

    static_assert(kMessageRenderGpuQuery >= plugins::kBandVulkanMin && kMessageGxSwitchStop <= plugins::kBandVulkanMax,
                  "the Vulkan messages stay in the Vulkan band");

    /// The keys of the settings block of the load call (UTF-8 "key=value" lines). Flags are "1" or "0". The plugin reads
    /// them once, when it starts.
    namespace settings
    {
        /// The terminal's Render.VulkanBackend: the switch is selected, so the probe, the shader library, the native
        /// programs and the switch's thread start.
        inline constexpr const char* kVulkanBackend = "Render.VulkanBackend";
        /// Render.Probe: the probe alone, for the log, when the switch is not selected.
        inline constexpr const char* kProbe = "Render.Probe";
        /// Render.Adapter: the GPU, as its index in Vulkan's list or vvvv:dddd (vendor and device, hexadecimal).
        inline constexpr const char* kAdapter = "Render.Adapter";
        /// Render.Floor: "fatal" stops the engine with the reason below the Vulkan 1.3 floor, "log" writes it and goes on.
        inline constexpr const char* kFloor = "Render.Floor";
        /// Render.SwitchTexelStaging: "system" writes the texels into a ring in the system's memory, "device" into the
        /// GPU's memory through the bus (the default).
        inline constexpr const char* kTexelStaging = "Render.SwitchTexelStaging";
        /// Render.SwitchGpuTrail: how far the GPU got in each frame, read back when the device is lost, 0 to 3 (1 by default).
        inline constexpr const char* kGpuTrail = "Render.SwitchGpuTrail";
        /// Render.ImplicitLayers: the Vulkan loader's implicit layers stay enabled (a diagnostic).
        inline constexpr const char* kImplicitLayers = "Render.ImplicitLayers";
        /// Render.Exe: the program whose Windows GPU preference the probe reads; by default the terminal's process
        /// (tests name another).
        inline constexpr const char* kExe = "Render.Exe";
        /// Gx.TimingSample: the per-draw and per-chunk timers read the clock on one call in n, 1 to 64 (8 by default,
        /// protocol::kDefaultTimingSample); 1 times every call.
        inline constexpr const char* kTimingSample = "Gx.TimingSample";
    }

    /// Terminal to plugin (520). Asks which GPU the plugin renders on, before the terminal makes its D3D11 device.
    struct RenderGpuQuery
    {
        static constexpr uint16_t kId = kMessageRenderGpuQuery;

        uint32_t flags;
        uint32_t pad0;
    };
    static_assert(sizeof(RenderGpuQuery) == 8);
    static_assert(alignof(RenderGpuQuery) == 4);
    static_assert(offsetof(RenderGpuQuery, flags) == 0);
    static_assert(offsetof(RenderGpuQuery, pad0) == 4);

    /// Plugin to terminal (521). Answer to RenderGpuQuery: `floorMet` 1 if a Vulkan GPU meets the floor; `keyedMutex` 1 if
    /// VK_KHR_win32_keyed_mutex is available; `(luidLow, luidHigh)` is the DXGI adapter LUID; the UTF-8 GPU name or the
    /// reason follows (`textBytes`).
    struct RenderGpuReply
    {
        static constexpr uint16_t kId = kMessageRenderGpuReply;

        uint32_t floorMet;
        uint32_t keyedMutex;
        uint32_t luidLow;
        int32_t  luidHigh;
        uint32_t textBytes;
        uint32_t pad0;
    };
    static_assert(sizeof(RenderGpuReply) == 24);
    static_assert(alignof(RenderGpuReply) == 4);
    static_assert(offsetof(RenderGpuReply, floorMet) == 0);
    static_assert(offsetof(RenderGpuReply, keyedMutex) == 4);
    static_assert(offsetof(RenderGpuReply, luidLow) == 8);
    static_assert(offsetof(RenderGpuReply, luidHigh) == 12);
    static_assert(offsetof(RenderGpuReply, textBytes) == 16);
    static_assert(offsetof(RenderGpuReply, pad0) == 20);

    /// Terminal to plugin (522). Starts the primary Vulkan device replay reading from the stream section (the UTF-16 name
    /// follows, `streamNameBytes`) and rendering into two duplicated D3D11 shared NT handles (`sharedHandle0`,
    /// `sharedHandle1`, valid in the engine process) at width x height.
    struct GxSwitchStart
    {
        static constexpr uint16_t kId = kMessageGxSwitchStart;

        uint32_t width;
        uint32_t height;
        uint32_t keyedMutex;
        uint32_t flags;
        Handle   sharedHandle0;
        Handle   sharedHandle1;
        uint64_t streamSectionBytes;
        uint32_t streamNameBytes;
        uint32_t pad0;
    };
    static_assert(sizeof(GxSwitchStart) == 40);
    static_assert(alignof(GxSwitchStart) == 8);
    static_assert(offsetof(GxSwitchStart, width) == 0);
    static_assert(offsetof(GxSwitchStart, height) == 4);
    static_assert(offsetof(GxSwitchStart, keyedMutex) == 8);
    static_assert(offsetof(GxSwitchStart, flags) == 12);
    static_assert(offsetof(GxSwitchStart, sharedHandle0) == 16);
    static_assert(offsetof(GxSwitchStart, sharedHandle1) == 20);
    static_assert(offsetof(GxSwitchStart, streamSectionBytes) == 24);
    static_assert(offsetof(GxSwitchStart, streamNameBytes) == 32);
    static_assert(offsetof(GxSwitchStart, pad0) == 36);

    /// Terminal to plugin (523). Resizes the backbuffer and the depth to width x height and imports the two duplicated
    /// shared NT handles again, keeping the shaders, textures and pools.
    struct GxSwitchResize
    {
        static constexpr uint16_t kId = kMessageGxSwitchResize;

        uint32_t width;
        uint32_t height;
        uint32_t keyedMutex;
        uint32_t pad0;
        Handle   sharedHandle0;
        Handle   sharedHandle1;
    };
    static_assert(sizeof(GxSwitchResize) == 24);
    static_assert(alignof(GxSwitchResize) == 4);
    static_assert(offsetof(GxSwitchResize, width) == 0);
    static_assert(offsetof(GxSwitchResize, height) == 4);
    static_assert(offsetof(GxSwitchResize, keyedMutex) == 8);
    static_assert(offsetof(GxSwitchResize, pad0) == 12);
    static_assert(offsetof(GxSwitchResize, sharedHandle0) == 16);
    static_assert(offsetof(GxSwitchResize, sharedHandle1) == 20);

    /// Plugin to terminal (524). Answer to GxSwitchStart, GxSwitchResize and GxSwitchStop: `state` 1 running, 2 refused,
    /// 3 stopped. Optional UTF-8 text follows (`textBytes`).
    struct GxSwitchStatus
    {
        static constexpr uint16_t kId = kMessageGxSwitchStatus;

        uint32_t state;
        uint32_t textBytes;
    };
    static_assert(sizeof(GxSwitchStatus) == 8);
    static_assert(alignof(GxSwitchStatus) == 4);
    static_assert(offsetof(GxSwitchStatus, state) == 0);
    static_assert(offsetof(GxSwitchStatus, textBytes) == 4);

    /// Terminal to plugin (525). Stops the primary Vulkan session and frees the Vulkan resources.
    struct GxSwitchStop
    {
        static constexpr uint16_t kId = kMessageGxSwitchStop;

        uint32_t reason;
        uint32_t pad0;
    };
    static_assert(sizeof(GxSwitchStop) == 8);
    static_assert(alignof(GxSwitchStop) == 4);
    static_assert(offsetof(GxSwitchStop, reason) == 0);
    static_assert(offsetof(GxSwitchStop, pad0) == 4);
}
