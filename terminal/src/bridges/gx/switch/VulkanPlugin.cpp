// SPDX-License-Identifier: GPL-3.0-or-later
// The terminal's side of loading the engine's Vulkan plugin (VulkanPlugin.hpp).

#include "bridges/gx/switch/VulkanPlugin.hpp"

#include "wxl/host/protocol/VulkanOpcodes.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <windows.h>

#include <algorithm>
#include <string>

namespace wxl::host::terminal::gx::sw
{
    namespace
    {
        namespace keys = protocol::vulkan::settings;

        /// The load runs the plugin's start on the engine; a cold DLL, new to the antivirus, may take seconds to map.
        constexpr uint32_t kLoadTimeoutMs = 30000;

        void Add(std::string& block, const char* key, std::string_view value)
        {
            block += key;
            block += '=';
            block += value;
            block += '\n';
        }

        std::string Utf8(const std::wstring& wide)
        {
            if (wide.empty()) return {};
            const int length = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
            if (length <= 0) return {};
            std::string utf8(static_cast<size_t>(length), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), utf8.data(), length, nullptr, nullptr);
            return utf8;
        }
    }

    std::string VulkanPluginSettings(const VulkanPluginOptions& options)
    {
        std::string block;
        Add(block, keys::kVulkanBackend, options.vulkanBackend ? "1" : "0");
        Add(block, keys::kProbe, options.probe ? "1" : "0");
        // A value with a line break would end its line: only plain values go in.
        if (!options.adapter.empty() && options.adapter.find_first_of("\r\n") == std::string::npos)
            Add(block, keys::kAdapter, options.adapter);
        Add(block, keys::kFloor, options.floorFatal ? "fatal" : "log");
        Add(block, keys::kTexelStaging, options.texelsInSystemMemory ? "system" : "device");
        Add(block, keys::kGpuTrail, std::to_string(std::clamp(options.gpuTrail, 0, 3)));
        Add(block, keys::kImplicitLayers, options.implicitLayers ? "1" : "0");
        if (!options.exe.empty() && options.exe.find_first_of("\r\n") == std::string::npos) Add(block, keys::kExe, options.exe);
        Add(block, keys::kTimingSample, std::to_string(std::clamp(options.timingSample, 1, 64)));
        return block;
    }

    std::wstring VulkanPluginPath(const std::wstring& folder)
    {
        const std::string file = protocol::vulkan::kPluginFile;
        return folder + (folder.empty() || folder.back() == L'\\' || folder.back() == L'/' ? L"" : L"\\") +
               std::wstring(file.begin(), file.end());
    }

    bool LoadVulkanPlugin(TerminalLink& link, const std::wstring& pluginPath, std::string_view settings, std::string& error)
    {
        std::string reason;
        if (link.LoadPlugin(Utf8(pluginPath).c_str(), settings, protocol::vulkan::kProtocolVersion, reason, kLoadTimeoutMs)) return true;
        error = "the engine's Vulkan plugin did not load: " + reason;
        return false;
    }
}
