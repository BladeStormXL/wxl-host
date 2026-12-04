// SPDX-License-Identifier: GPL-3.0-or-later
// Implementation of the "wxl.host" v1 WarcraftXL x86 service.

#include "bridges/HostBridge.hpp"

#include "wxl/host/protocol/PluginOpcodes.hpp"
#include "wxl/host/terminal/TerminalLink.hpp"

#include <wxl/Host.hpp>
#include <wxl/wxl.hpp>

#include <windows.h>

#include <cstdio>
#include <string>

static_assert(WXL_HOST_MESSAGE_FIRST == wxl::host::protocol::plugins::kPluginOpcodeMin &&
                  WXL_HOST_MESSAGE_LAST == wxl::host::protocol::plugins::kPluginOpcodeMax,
              "the SDK's message range is the protocol's plugin range");

namespace wxl::host::terminal::hostbridge
{
    namespace
    {
        struct State
        {
            TerminalLink* link = nullptr;
            std::string   hostDirUtf8;
        };

        State& S()
        {
            static auto* state = new State();
            return *state;
        }

        std::string WideToUtf8(const std::wstring& wide)
        {
            if (wide.empty()) return {};
            const int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
            if (len <= 0) return {};
            std::string out(static_cast<size_t>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), len, nullptr, nullptr);
            return out;
        }

        int __cdecl ApiIsReady()
        {
            State& s = S();
            return (s.link && s.link->Ready()) ? 1 : 0;
        }

        int __cdecl ApiEnsureReady()
        {
            State& s = S();
            return (s.link && s.link->EnsureReady()) ? 1 : 0;
        }

        uint32_t __cdecl ApiGetEnginePid()
        {
            State& s = S();
            return s.link ? s.link->EnginePid() : 0u;
        }

        const char* __cdecl ApiGetHostDir()
        {
            return S().hostDirUtf8.c_str();
        }

        int __cdecl ApiPost(uint16_t messageId, const void* payload, uint32_t bytes)
        {
            State& s = S();
            if (!s.link || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
                return 0;
            return s.link->Post(messageId, payload, bytes) ? 1 : 0;
        }

        uint32_t __cdecl ApiCallCopy(uint16_t callKind, const void* request, uint32_t requestBytes,
                                     void* reply, uint32_t replyCap, uint32_t* outReplyBytes,
                                     void* data, uint32_t dataCap, uint32_t* outDataBytes,
                                     uint32_t timeoutMs)
        {
            State& s = S();
            if (!s.link || callKind < protocol::plugins::kPluginOpcodeMin || callKind > protocol::plugins::kPluginOpcodeMax)
                return static_cast<uint32_t>(transport::CallStatus::Unknown);
            return static_cast<uint32_t>(
                s.link->CallCopy(callKind, request, requestBytes, reply, replyCap, outReplyBytes, data, dataCap, outDataBytes, timeoutMs));
        }

        int __cdecl ApiOnMessage(uint16_t messageId, WXL_HostTerminalMessageFn fn, void* user)
        {
            State& s = S();
            if (!s.link || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
                return 0;
            return s.link->OnPluginMessage(messageId, fn, user) ? 1 : 0;
        }

        int __cdecl ApiLoadPlugin(const char* dllPathUtf8, char* errorOut, uint32_t errorCap)
        {
            State& s = S();
            if (!s.link)
            {
                if (errorOut && errorCap) std::snprintf(errorOut, errorCap, "host link not initialized");
                return 0;
            }
            std::string error;
            if (s.link->LoadPlugin(dllPathUtf8, error))
            {
                if (errorOut && errorCap) errorOut[0] = '\0';
                return 1;
            }
            if (errorOut && errorCap) std::snprintf(errorOut, errorCap, "%s", error.c_str());
            return 0;
        }

        const WXL_HostTerminalApi g_table{
            sizeof(WXL_HostTerminalApi),
            WXL_HOST_TERMINAL_API_VERSION,
            &ApiIsReady,
            &ApiEnsureReady,
            &ApiGetEnginePid,
            &ApiGetHostDir,
            &ApiPost,
            &ApiCallCopy,
            &ApiOnMessage,
            &ApiLoadPlugin,
        };
    }

    bool Publish(TerminalLink& link, const std::wstring& hostFolder)
    {
        State& s      = S();
        s.link        = &link;
        s.hostDirUtf8 = WideToUtf8(hostFolder);
        if (!wxl::Publish<wxl::Host>(&g_table))
        {
            wxl::Log::Warn("host bridge: {} v{} not published (the core refused)", WXL_HOST_TERMINAL_API_NAME, WXL_HOST_TERMINAL_API_VERSION);
            return false;
        }
        wxl::Log::Info("host bridge: {} v{} published (host folder '{}')", WXL_HOST_TERMINAL_API_NAME, WXL_HOST_TERMINAL_API_VERSION,
                       s.hostDirUtf8);
        return true;
    }
}
