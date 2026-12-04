// SPDX-License-Identifier: GPL-3.0-or-later
// Reserved IPC opcode bands and control payloads for x64 host plugins.

#pragma once

#include "wxl/host/transport/Section.hpp"

#include <cstddef>
#include <cstdint>

namespace wxl::host::protocol::plugins
{
    /// First opcode reserved for host plugin control messages (core protocol owns 0..511).
    inline constexpr uint16_t kControlBase = 512;

    /// Synchronous call from an x86 extension requesting the x64 host to load a companion DLL.
    inline constexpr uint16_t kCallPluginLoad = 512;

    /// Fire-and-forget message from an x86 extension: the settings block of a plugin load, sent ahead of the
    /// kCallPluginLoad call that names it (a block too large for the call's inline payload).
    inline constexpr uint16_t kMessagePluginSettingsStage = 513;

    /// Fire-and-forget message from an x86 extension replacing the settings of a loaded plugin.
    inline constexpr uint16_t kMessagePluginSettings = 514;

    /// Inclusive opcode range available to external x64 host plugins and their x86 counterparts.
    inline constexpr uint16_t kPluginOpcodeMin = 520;
    inline constexpr uint16_t kPluginOpcodeMax = 1023;

    /// Total number of slots in the wait-free plugin dispatch table (indices 512..1023).
    inline constexpr uint32_t kPluginSlotBase  = kControlBase;
    inline constexpr uint32_t kPluginSlotCount = kPluginOpcodeMax - kPluginSlotBase + 1u;

    /// Documented opcode bands assigned to first-party modular extensions (the Vulkan plugin takes 520 to 525, VulkanOpcodes.hpp).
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

    /// Maximum length in bytes of a plugin name or of a shared channel name (without a NUL terminator).
    inline constexpr uint32_t kMaxPluginNameBytes = 48;

    /// Maximum size in bytes of a settings block (UTF-8 "key=value" lines): it travels in one ring message.
    inline constexpr uint32_t kMaxPluginSettingsBytes = 32u << 10;

    /// Bit of PluginLoadRequest::flags: the settings block was sent ahead in a kMessagePluginSettingsStage message
    /// carrying PluginLoadRequest::stageToken, instead of inline after the struct. The terminal cannot lease arena
    /// pages (the engine allocates them), so a large request body goes through the ring.
    inline constexpr uint32_t kLoadSettingsStaged = 1;

    /// Request payload for kCallPluginLoad (sent in a synchronous slot). When kLoadSettingsStaged is not set, the
    /// settings block (settingsBytes bytes, no NUL) follows the struct in the same payload.
    struct PluginLoadRequest
    {
        uint32_t structSize;
        uint32_t flags;
        uint32_t protocolVersion;  ///< protocol version the x86 extension expects of the plugin (PluginDesc::protocolVersion)
        uint32_t settingsBytes;    ///< length of the settings block, inline or staged
        uint64_t stageToken;       ///< names the staged block when kLoadSettingsStaged is set, else 0
        char     pathUtf8[kMaxPluginPathBytes];
    };
    static_assert(sizeof(PluginLoadRequest) == 536);
    static_assert(offsetof(PluginLoadRequest, protocolVersion) == 8);
    static_assert(offsetof(PluginLoadRequest, settingsBytes) == 12);
    static_assert(offsetof(PluginLoadRequest, stageToken) == 16);
    static_assert(offsetof(PluginLoadRequest, pathUtf8) == 24);

    /// Largest settings block that fits inline in a kCallPluginLoad payload (the slot holds kSlotPayload bytes).
    inline constexpr uint32_t kMaxInlineSettingsBytes = transport::kSlotPayload - static_cast<uint32_t>(sizeof(PluginLoadRequest));
    static_assert(kMaxInlineSettingsBytes == 1448);
    static_assert(kMaxInlineSettingsBytes < kMaxPluginSettingsBytes);

    /// Payload of kMessagePluginSettingsStage: the settings block (settingsBytes bytes) follows the struct.
    struct PluginSettingsStage
    {
        uint32_t structSize;
        uint32_t settingsBytes;
        uint64_t token;  ///< PluginLoadRequest::stageToken of the load that uses the block
    };
    static_assert(sizeof(PluginSettingsStage) == 16);
    static_assert(offsetof(PluginSettingsStage, token) == 8);

    /// Payload of kMessagePluginSettings: the plugin name (nameBytes bytes, no NUL) then the new settings block
    /// (settingsBytes bytes) follow the struct. The block replaces all the settings of the plugin.
    struct PluginSettingsUpdate
    {
        uint32_t structSize;
        uint32_t nameBytes;
        uint32_t settingsBytes;
        uint32_t reserved;
    };
    static_assert(sizeof(PluginSettingsUpdate) == 16);
    static_assert(offsetof(PluginSettingsUpdate, settingsBytes) == 8);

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
