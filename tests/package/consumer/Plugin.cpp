// SPDX-License-Identifier: GPL-3.0-or-later
// A dummy x64 host plugin, built outside the wxl-host tree against the installed package WarcraftXLHost: it declares itself through
// the C ABI, speaks a plugin protocol's version, reads a capture format constant and calls a kernel of the kernels library.

#include "wxl/HostPluginApi.h"
#include "wxl/host/capture/Format.hpp"
#include "wxl/host/kernels/Kernels.hpp"
#include "wxl/host/protocol/VulkanOpcodes.hpp"

#include <cstdint>

namespace
{
    constexpr char kPluginName[] = "wxl-package-consumer";

    int __cdecl OnStart(void*)
    {
        wxl::host::kernels::Request request;
        if (!wxl::host::kernels::ParseRequest("avx2", request)) return 0;
        // The base variants are active until the host selects a level: a hash is always available, and the same for the same input.
        const uint32_t magic = wxl::host::capture::kMagic;
        return wxl::host::kernels::Hash64(&magic, sizeof(magic), 1) == wxl::host::kernels::Hash64(&magic, sizeof(magic), 1) ? 1 : 0;
    }

    void __cdecl OnStop(void*)
    {
    }
}

extern "C" __declspec(dllexport) int __cdecl WXL_HostPluginEntry(const WXL_HostApi* host, WXL_HostPluginDesc* outDesc)
{
    if (!host || host->apiVersion != WXL_HOST_PLUGIN_API_VERSION || !outDesc) return 0;
    outDesc->name            = kPluginName;
    outDesc->order           = 900u;
    outDesc->OnStart         = &OnStart;
    outDesc->OnStop          = &OnStop;
    outDesc->protocolVersion = wxl::host::protocol::vulkan::kProtocolVersion;
    return 1;
}
