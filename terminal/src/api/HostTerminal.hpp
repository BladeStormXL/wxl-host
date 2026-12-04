// SPDX-License-Identifier: GPL-3.0-or-later
// C++ wrapper and WarcraftXL ServiceTraits for the "wxl.host" x86 service.

#pragma once

#include "wxl/HostTerminalApi.h"

#include <wxl/Service.hpp>

#include <cstdint>
#include <string>

class HostTerminal
{
public:
    HostTerminal() = default;
    explicit HostTerminal(const WXL_HostTerminalApi* api) : m_api(api) {}

    /// Returns true once the x64 host process has completed its handshake.
    bool IsReady() const { return m_api && m_api->IsReady() != 0; }

    /// Waits for the x64 host handshake if launched asynchronously.
    bool EnsureReady() const { return m_api && m_api->EnsureReady() != 0; }

    /// Returns the Win32 PID of the running x64 host process, or 0 if unavailable.
    uint32_t EnginePid() const { return m_api ? m_api->GetEnginePid() : 0u; }

    /// Returns the UTF-8 folder path containing the host extension and executable.
    const char* HostDir() const { return m_api ? m_api->GetHostDir() : ""; }

    /// Posts a fire-and-forget plugin message (opcodes 520..1023) to the x64 host.
    bool Post(uint16_t id, const void* payload, uint32_t bytes) const
    {
        return m_api && m_api->Post(id, payload, bytes) != 0;
    }

    /// Executes a synchronous plugin call (opcodes 520..1023) into the x64 host.
    uint32_t CallCopy(uint16_t kind, const void* req, uint32_t reqBytes, void* reply, uint32_t replyCap,
                      uint32_t* outReplyBytes, void* data = nullptr, uint32_t dataCap = 0,
                      uint32_t* outDataBytes = nullptr, uint32_t timeoutMs = 10000) const
    {
        if (!m_api) return 1u;
        return m_api->CallCopy(kind, req, reqBytes, reply, replyCap, outReplyBytes, data, dataCap, outDataBytes, timeoutMs);
    }

    /// Registers a wait-free callback for x64-to-x86 messages in the plugin opcode band (520..1023).
    bool OnMessage(uint16_t id, WXL_HostTermMessageFn fn, void* user) const
    {
        return m_api && m_api->OnMessage(id, fn, user) != 0;
    }

    /// Requests the x64 host to load a companion x64 plugin DLL at the given UTF-8 path.
    bool LoadPlugin(const char* dllPathUtf8, std::string& error) const
    {
        if (!m_api)
        {
            error = "wxl.host service not available";
            return false;
        }
        char buf[256] = {};
        if (m_api->LoadPlugin(dllPathUtf8, buf, sizeof(buf)) != 0)
        {
            error.clear();
            return true;
        }
        error = buf[0] ? buf : "plugin load failed";
        return false;
    }

private:
    const WXL_HostTerminalApi* m_api = nullptr;
};

template <>
struct wxl::ServiceTraits<HostTerminal>
{
    using Table                           = WXL_HostTerminalApi;
    static constexpr const char* kName    = WXL_HOST_TERMINAL_API_NAME;
    static constexpr uint32_t    kVersion = WXL_HOST_TERMINAL_API_VERSION;
};
