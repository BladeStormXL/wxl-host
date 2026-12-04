// SPDX-License-Identifier: GPL-3.0-or-later
// Reserved IPC opcode bands and control payloads for x64 host plugins.

#pragma once

#include <cstddef>
#include <cstdint>

namespace wxl::host::protocol::plugins
{
    /// First opcode reserved for host plugin control messages (core protocol owns 0..511).
    inline constexpr uint16_t kControlBase = 512;

    /// Synchronous call from an x86 extension requesting the x64 host to load a companion DLL.
    inline constexpr uint16_t kCallPluginLoad = 512;

    /// Inclusive opcode range available to external x64 host plugins and their x86 counterparts.
    inline constexpr uint16_t kPluginOpcodeMin = 520;
    inline constexpr uint16_t kPluginOpcodeMax = 1023;

    /// Total number of slots in the wait-free plugin dispatch table (indices 512..1023).
    inline constexpr uint32_t kPluginSlotBase  = kControlBase;
    inline constexpr uint32_t kPluginSlotCount = kPluginOpcodeMax - kPluginSlotBase + 1u;

    /// Documented opcode bands assigned to first-party modular extensions.
    inline constexpr uint16_t kBandVulkanMin = 520;
    inline constexpr uint16_t kBandVulkanMax = 599;
    inline constexpr uint16_t kBandM2Min     = 600;
    inline constexpr uint16_t kBandM2Max     = 699;
    inline constexpr uint16_t kBandAdtMin    = 700;
    inline constexpr uint16_t kBandAdtMax    = 799;
    inline constexpr uint16_t kBandWmoMin    = 800;
    inline constexpr uint16_t kBandWmoMax    = 899;
    inline constexpr uint16_t kBandCustomMin = 900;
    inline constexpr uint16_t kBandCustomMax = 1023;

    /// Maximum UTF-8 path length in bytes (including NUL terminator) for PluginLoadRequest.
    inline constexpr uint32_t kMaxPluginPathBytes = 512;

    /// Maximum UTF-8 status message length in bytes (including NUL terminator) for PluginLoadReply.
    inline constexpr uint32_t kMaxPluginErrorBytes = 256;

    /// Request payload for kCallPluginLoad (sent inline in a synchronous slot).
    struct PluginLoadRequest
    {
        uint32_t structSize;
        uint32_t flags;
        char     pathUtf8[kMaxPluginPathBytes];
    };
    static_assert(sizeof(PluginLoadRequest) == 520);
    static_assert(offsetof(PluginLoadRequest, pathUtf8) == 8);

    /// Reply payload for kCallPluginLoad (returned inline in the same synchronous slot).
    struct PluginLoadReply
    {
        uint32_t structSize;
        uint32_t status;         ///< 0 on success, non-zero error code otherwise
        uint32_t alreadyLoaded;  ///< 1 if the module was already active
        uint32_t reserved;
        char     message[kMaxPluginErrorBytes];
    };
    static_assert(sizeof(PluginLoadReply) == 272);
    static_assert(offsetof(PluginLoadReply, message) == 16);
}
