// SPDX-License-Identifier: GPL-3.0-or-later
// The function table of the x64 host plugins (HostPluginApi.h): the thunks to the link, the log and the registry, and the
// built-in services the host publishes.

#include "wxl/host/gateway/PluginHost.hpp"

#include "PluginFiles.hpp"
#include "PluginScheduler.hpp"
#include "PluginSlots.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"

#include <windows.h>

#include <array>

namespace wxl::host::gateway
{
    namespace
    {
        /// Per-opcode wrapper storing the C plugin callback and opaque user pointer for synchronous calls.
        struct PluginCallBinding
        {
            WXL_HostCallFn fn   = nullptr;
            void*          user = nullptr;
        };

        std::array<PluginCallBinding, protocol::plugins::kPluginSlotCount> g_callBindings{};

        void __cdecl ForwardPluginCall(void* user, const transport::SlotRequest& request)
        {
            const auto* binding = static_cast<const PluginCallBinding*>(user);
            if (!binding || !binding->fn) return;
            WXL_HostCallContext ctx{};
            ctx.slot         = request.slot;
            ctx.seq          = request.seq;
            ctx.kind         = request.kind;
            ctx.requestBytes = request.size;
            ctx.request      = request.payload;
            binding->fn(binding->user, &ctx);
        }

        transport::SlotRequest ToSlotRequest(const WXL_HostCallContext& ctx)
        {
            transport::SlotRequest req{};
            req.slot    = ctx.slot;
            req.seq     = ctx.seq;
            req.kind    = ctx.kind;
            req.size    = ctx.requestBytes;
            req.payload = static_cast<const uint8_t*>(ctx.request);
            return req;
        }
    }

    void PluginHost::BuildHostApiTable()
    {
        // GetSetting and the shared channel functions are left out: each plugin's table gets them bound to its slot.
        m_api.structSize            = sizeof(m_api);
        m_api.apiVersion            = WXL_HOST_PLUGIN_API_VERSION;
        m_api.Log                   = &PluginHost::ApiLog;
        m_api.Fatal                 = &PluginHost::ApiFatal;
        m_api.RegisterMessage       = &PluginHost::ApiRegisterMessage;
        m_api.RegisterCall          = &PluginHost::ApiRegisterCall;
        m_api.PostToTerminal        = &PluginHost::ApiPostToTerminal;
        m_api.CompleteCall          = &PluginHost::ApiCompleteCall;
        m_api.CompleteCallWithLease = &PluginHost::ApiCompleteCallWithLease;
        m_api.AllocateLease         = &PluginHost::ApiAllocateLease;
        m_api.PublishService        = &PluginHost::ApiPublishService;
        m_api.GetService            = &PluginHost::ApiGetService;
        m_api.RegisterPeriodic      = &PluginHost::ApiRegisterPeriodic;
        m_api.GetExtensionsDir      = &PluginHost::ApiGetExtensionsDir;
        m_api.GetGameDir            = &PluginHost::ApiGetGameDir;
        m_api.GetLogPath            = &PluginHost::ApiGetLogPath;
        m_api.GetTerminalPid        = &PluginHost::ApiGetTerminalPid;
        m_api.GetTerminalProcess    = &PluginHost::ApiGetTerminalProcess;
    }

    void PluginHost::CreateServices()
    {
        m_slots = std::make_unique<plugins::PluginSlots>(m_options.terminalPid, m_api);
        m_stage = std::make_unique<plugins::SettingsStage>();
        if (m_options.clientFiles) m_files = std::make_unique<plugins::FilesService>(m_options.clientFiles);
        if (m_options.taskScheduler) m_scheduler = std::make_unique<plugins::SchedulerService>(m_options.taskScheduler);
    }

    void PluginHost::PublishBuiltinServices()
    {
        if (m_scheduler) PublishService(WXL_HOST_SVC_SCHEDULER, WXL_HOST_SCHEDULER_API_VERSION, m_scheduler->Table());
        if (m_files) PublishService(WXL_HOST_SVC_FILES, WXL_HOST_FILES_API_VERSION, m_files->Table());
    }

    void __cdecl PluginHost::ApiLog(uint32_t level, const char* pluginName, const char* message)
    {
        const char* tag    = (pluginName && pluginName[0]) ? pluginName : "plugin";
        const char* prefix = level == WXL_HOST_LOG_ERROR ? "error: " : level == WXL_HOST_LOG_WARN ? "warning: " : "";
        foundation::Log::Info("host: [{}] {}{}", tag, prefix, message ? message : "");
    }

    void __cdecl PluginHost::ApiFatal(const char* reason)
    {
        if (s_active) s_active->m_link.Fatal(reason ? reason : "plugin fatal error");
    }

    int __cdecl PluginHost::ApiRegisterMessage(uint16_t messageId, WXL_HostMessageFn fn, void* user)
    {
        if (!s_active || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
            return 0;
        return s_active->m_link.OnPluginMessage(messageId, fn, user) ? 1 : 0;
    }

    int __cdecl PluginHost::ApiRegisterCall(uint16_t callKind, WXL_HostCallFn fn, void* user)
    {
        if (!s_active || callKind < protocol::plugins::kPluginOpcodeMin || callKind > protocol::plugins::kPluginOpcodeMax)
            return 0;
        const uint32_t idx  = static_cast<uint32_t>(callKind - protocol::plugins::kPluginSlotBase);
        g_callBindings[idx] = PluginCallBinding{ fn, user };
        return s_active->m_link.OnPluginCall(callKind, fn ? &ForwardPluginCall : nullptr, &g_callBindings[idx]) ? 1 : 0;
    }

    int __cdecl PluginHost::ApiPostToTerminal(uint16_t messageId, const void* payload, uint32_t bytes)
    {
        if (!s_active || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
            return 0;
        return s_active->m_link.Out().Post(messageId, payload, bytes) ? 1 : 0;
    }

    void __cdecl PluginHost::ApiCompleteCall(const WXL_HostCallContext* call, uint32_t status, const void* reply, uint32_t replyBytes)
    {
        if (!s_active || !call) return;
        s_active->m_link.Complete(ToSlotRequest(*call), status, reply, replyBytes);
    }

    void __cdecl PluginHost::ApiCompleteCallWithLease(const WXL_HostCallContext* call, uint32_t status, const void* reply,
                                                      uint32_t replyBytes, const WXL_HostLease* lease)
    {
        if (!s_active || !call) return;
        transport::Lease nativeLease{};
        if (lease && lease->tag)
        {
            nativeLease.offset = lease->offset;
            nativeLease.bytes  = lease->bytes;
            nativeLease.tag    = lease->tag;
        }
        s_active->m_link.CompleteData(ToSlotRequest(*call), status, reply, replyBytes, nativeLease);
    }

    int __cdecl PluginHost::ApiAllocateLease(uint32_t bytes, uint32_t timeoutMs, WXL_HostLease* outLease)
    {
        if (!s_active || !outLease || bytes == 0) return 0;
        transport::Lease lease{};
        uint8_t*         data = nullptr;
        if (!s_active->m_link.AllocateLease(bytes, lease, data, timeoutMs)) return 0;
        outLease->offset   = lease.offset;
        outLease->bytes    = lease.bytes;
        outLease->tag      = lease.tag;
        outLease->reserved = 0;
        outLease->data     = data;
        return 1;
    }

    int __cdecl PluginHost::ApiPublishService(const char* name, uint32_t version, const void* api)
    {
        return s_active && s_active->PublishService(name, version, api) ? 1 : 0;
    }

    const void* __cdecl PluginHost::ApiGetService(const char* name, uint32_t version)
    {
        return s_active ? s_active->GetService(name, version) : nullptr;
    }

    int __cdecl PluginHost::ApiRegisterPeriodic(WXL_HostPeriodicFn fn, void* user)
    {
        if (!s_active || !fn) return 0;
        std::lock_guard<std::mutex> guard(s_active->m_lock);
        s_active->m_periodics.push_back(PeriodicEntry{ fn, user });
        return 1;
    }

    const char* __cdecl PluginHost::ApiGetExtensionsDir() { return s_active ? s_active->m_extensionsDirUtf8.c_str() : ""; }
    const char* __cdecl PluginHost::ApiGetGameDir() { return s_active ? s_active->m_gameDirUtf8.c_str() : ""; }
    const char* __cdecl PluginHost::ApiGetLogPath() { return s_active ? s_active->m_logPathUtf8.c_str() : ""; }
    uint32_t    __cdecl PluginHost::ApiGetTerminalPid() { return s_active ? s_active->m_options.terminalPid : 0u; }
    void*       __cdecl PluginHost::ApiGetTerminalProcess() { return s_active ? s_active->m_link.TerminalProcess() : nullptr; }
}
