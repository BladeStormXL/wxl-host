// SPDX-License-Identifier: GPL-3.0-or-later
// Implementation of the x64 host plugin loader, service registry, and IPC control call.

#include "wxl/host/gateway/PluginHost.hpp"

#include "wxl/host/assets/ClientFiles.hpp"
#include "wxl/host/foundation/Log.hpp"
#include "wxl/host/link/EngineLink.hpp"
#include "wxl/host/protocol/PluginOpcodes.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <span>

namespace wxl::host::gateway
{
    namespace
    {
        /// Active host instance backing the C ABI function table (one host process per game client).
        PluginHost* g_activeHost = nullptr;

        /// Per-opcode wrapper storing the C plugin callback and opaque user pointer for synchronous calls.
        struct PluginCallBinding
        {
            WXL_HostCallFn fn   = nullptr;
            void*          user = nullptr;
        };

        std::array<PluginCallBinding, protocol::plugins::kPluginSlotCount> g_callBindings{};

        std::string PathToUtf8(const std::filesystem::path& p)
        {
            if (p.empty()) return {};
            const std::u8string u8 = p.u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        }

        std::wstring Utf8ToWide(const char* utf8)
        {
            if (!utf8 || !utf8[0]) return {};
            const int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
            if (len <= 1) return {};
            std::wstring out(static_cast<size_t>(len - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), len);
            return out;
        }

        std::string CanonicalKey(const std::filesystem::path& p)
        {
            std::error_code ec;
            const auto      norm = std::filesystem::weakly_canonical(p, ec);
            std::string     key  = PathToUtf8(ec ? p : norm);
            for (char& c : key)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            return key;
        }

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

    PluginHost::PluginHost(link::EngineLink& link, PluginHostOptions options)
        : m_link(link), m_options(std::move(options))
    {
        m_extensionsDirUtf8 = PathToUtf8(m_options.extensionsDir);
        m_gameDirUtf8       = PathToUtf8(m_options.gameDir);
        m_logPathUtf8       = PathToUtf8(m_options.logPath);
        BuildHostApiTable();
        g_activeHost = this;
    }

    PluginHost::~PluginHost()
    {
        StopAll();
        if (g_activeHost == this) g_activeHost = nullptr;
    }

    void PluginHost::BuildHostApiTable()
    {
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
        m_api.GetCommandArg         = &PluginHost::ApiGetCommandArg;

        m_filesApi.structSize   = sizeof(m_filesApi);
        m_filesApi.apiVersion   = 1u;
        m_filesApi.IsChainReady = &PluginHost::FilesIsChainReady;
        m_filesApi.ReadFile     = &PluginHost::FilesReadFile;
        m_filesApi.GetFileSize  = &PluginHost::FilesGetFileSize;
    }

    void PluginHost::PublishBuiltinServices()
    {
        if (m_options.taskScheduler) PublishService(WXL_HOST_SVC_SCHEDULER, 1u, m_options.taskScheduler);
        if (m_options.clientFiles) PublishService(WXL_HOST_SVC_FILES, 1u, &m_filesApi);
    }

    void PluginHost::Register()
    {
        PublishBuiltinServices();
        m_link.OnPluginCall(protocol::plugins::kCallPluginLoad, &PluginHost::HandlePluginLoadCall, this);
    }

    bool PluginHost::LoadPlugin(const char* dllPathUtf8, std::string& error, bool* alreadyLoaded)
    {
        if (alreadyLoaded) *alreadyLoaded = false;
        if (!dllPathUtf8 || !dllPathUtf8[0])
        {
            error = "empty plugin path";
            return false;
        }
        const std::wstring widePath = Utf8ToWide(dllPathUtf8);
        if (widePath.empty())
        {
            error = "invalid UTF-8 plugin path";
            return false;
        }
        const std::filesystem::path fsPath(widePath);
        const std::string           key = CanonicalKey(fsPath);

        bool startNow = false;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_stopped)
            {
                error = "host is stopping";
                return false;
            }
            for (const auto& existing : m_plugins)
            {
                if (existing.canonicalPath == key)
                {
                    if (alreadyLoaded) *alreadyLoaded = true;
                    return true;
                }
            }
            startNow = m_started;
        }

        HMODULE mod = LoadLibraryExW(fsPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!mod)
        {
            error = std::format("LoadLibraryExW failed for '{}' (error {})", dllPathUtf8, GetLastError());
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        const auto entry = reinterpret_cast<WXL_HostPluginEntryFn>(GetProcAddress(mod, WXL_HOST_PLUGIN_ENTRY_SYMBOL));
        if (!entry)
        {
            FreeLibrary(mod);
            error = std::format("plugin '{}' does not export {}", dllPathUtf8, WXL_HOST_PLUGIN_ENTRY_SYMBOL);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        WXL_HostPluginDesc desc{};
        desc.structSize = sizeof(desc);
        desc.order      = 500u;
        if (!entry(&m_api, &desc))
        {
            FreeLibrary(mod);
            error = std::format("plugin '{}' declined loading in {}", dllPathUtf8, WXL_HOST_PLUGIN_ENTRY_SYMBOL);
            foundation::Log::Info("host: plugin load error: {}", error);
            return false;
        }

        LoadedPlugin plugin{};
        plugin.canonicalPath = key;
        plugin.name          = (desc.name && desc.name[0]) ? desc.name : PathToUtf8(fsPath.stem());
        plugin.order         = desc.order;
        plugin.module        = mod;
        plugin.desc          = desc;

        if (startNow)
        {
            if (plugin.desc.OnStart && !plugin.desc.OnStart(plugin.desc.user))
            {
                FreeLibrary(mod);
                error = std::format("plugin '{}' failed in OnStart", plugin.name);
                foundation::Log::Info("host: plugin load error: {}", error);
                return false;
            }
            plugin.started = true;
        }

        {
            std::lock_guard<std::mutex> guard(m_lock);
            m_plugins.push_back(std::move(plugin));
            const auto& added = m_plugins.back();
            foundation::Log::Info("host: plugin '{}' loaded (order {}, started {})", added.name, added.order, added.started ? "yes" : "pending");
        }
        return true;
    }

    void PluginHost::StartAll()
    {
        std::vector<size_t> order;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_started) return;
            std::stable_sort(m_plugins.begin(), m_plugins.end(),
                             [](const LoadedPlugin& a, const LoadedPlugin& b) { return a.order < b.order; });
            order.resize(m_plugins.size());
            for (size_t i = 0; i < m_plugins.size(); ++i) order[i] = i;
            m_started = true;
        }

        for (size_t idx : order)
        {
            WXL_HostPluginDesc desc{};
            std::string        name;
            {
                std::lock_guard<std::mutex> guard(m_lock);
                if (idx >= m_plugins.size() || m_plugins[idx].started) continue;
                desc = m_plugins[idx].desc;
                name = m_plugins[idx].name;
            }
            if (desc.OnStart && !desc.OnStart(desc.user))
            {
                foundation::Log::Info("host: plugin '{}' failed in OnStart", name);
                continue;
            }
            std::lock_guard<std::mutex> guard(m_lock);
            if (idx < m_plugins.size()) m_plugins[idx].started = true;
            foundation::Log::Info("host: plugin '{}' started", name);
        }
    }

    void PluginHost::OnFrameEnd(uint32_t frame)
    {
        std::lock_guard<std::mutex> guard(m_lock);
        for (const auto& p : m_plugins)
            if (p.started && p.desc.OnFrameEnd) p.desc.OnFrameEnd(p.desc.user, frame);
    }

    void PluginHost::LogPeriodic()
    {
        std::vector<PeriodicEntry> copy;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            copy = m_periodics;
        }
        for (const auto& p : copy)
            if (p.fn) p.fn(p.user);
    }

    void PluginHost::StopAll()
    {
        std::vector<LoadedPlugin> plugins;
        {
            std::lock_guard<std::mutex> guard(m_lock);
            if (m_stopped) return;
            m_stopped = true;
            m_periodics.clear();
            plugins.swap(m_plugins);
        }

        for (uint16_t op = protocol::plugins::kPluginSlotBase; op <= protocol::plugins::kPluginOpcodeMax; ++op)
        {
            m_link.OnPluginMessage(op, nullptr, nullptr);
            m_link.OnPluginCall(op, nullptr, nullptr);
        }

        for (auto it = plugins.rbegin(); it != plugins.rend(); ++it)
        {
            if (it->started && it->desc.OnStop)
            {
                it->desc.OnStop(it->desc.user);
                foundation::Log::Info("host: plugin '{}' stopped", it->name);
            }
        }
        for (auto it = plugins.rbegin(); it != plugins.rend(); ++it)
            if (it->module) FreeLibrary(static_cast<HMODULE>(it->module));
    }

    bool PluginHost::PublishService(const char* name, uint32_t version, const void* api)
    {
        if (!name || !name[0] || !api) return false;
        std::lock_guard<std::mutex> guard(m_lock);
        auto&                       list = m_services[name];
        for (auto& entry : list)
        {
            if (entry.version == version)
            {
                entry.api = api;
                return true;
            }
        }
        list.push_back(ServiceEntry{ version, api });
        return true;
    }

    const void* PluginHost::GetService(const char* name, uint32_t version) const
    {
        if (!name || !name[0]) return nullptr;
        std::lock_guard<std::mutex> guard(m_lock);
        const auto                  it = m_services.find(name);
        if (it == m_services.end()) return nullptr;
        for (const auto& entry : it->second)
            if (entry.version == version) return entry.api;
        return nullptr;
    }

    size_t PluginHost::PluginCount() const
    {
        std::lock_guard<std::mutex> guard(m_lock);
        return m_plugins.size();
    }

    void __cdecl PluginHost::ApiLog(uint32_t level, const char* pluginName, const char* message)
    {
        const char* tag    = (pluginName && pluginName[0]) ? pluginName : "plugin";
        const char* prefix = level == WXL_HOST_LOG_ERROR ? "error: " : level == WXL_HOST_LOG_WARN ? "warning: " : "";
        foundation::Log::Info("host: [{}] {}{}", tag, prefix, message ? message : "");
    }

    void __cdecl PluginHost::ApiFatal(const char* reason)
    {
        if (g_activeHost) g_activeHost->m_link.Fatal(reason ? reason : "plugin fatal error");
    }

    int __cdecl PluginHost::ApiRegisterMessage(uint16_t messageId, WXL_HostMessageFn fn, void* user)
    {
        if (!g_activeHost || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
            return 0;
        return g_activeHost->m_link.OnPluginMessage(messageId, fn, user) ? 1 : 0;
    }

    int __cdecl PluginHost::ApiRegisterCall(uint16_t callKind, WXL_HostCallFn fn, void* user)
    {
        if (!g_activeHost || callKind < protocol::plugins::kPluginOpcodeMin || callKind > protocol::plugins::kPluginOpcodeMax)
            return 0;
        const uint32_t idx  = static_cast<uint32_t>(callKind - protocol::plugins::kPluginSlotBase);
        g_callBindings[idx] = PluginCallBinding{ fn, user };
        return g_activeHost->m_link.OnPluginCall(callKind, fn ? &ForwardPluginCall : nullptr, &g_callBindings[idx]) ? 1 : 0;
    }

    int __cdecl PluginHost::ApiPostToTerminal(uint16_t messageId, const void* payload, uint32_t bytes)
    {
        if (!g_activeHost || messageId < protocol::plugins::kPluginOpcodeMin || messageId > protocol::plugins::kPluginOpcodeMax)
            return 0;
        return g_activeHost->m_link.Out().Post(messageId, payload, bytes) ? 1 : 0;
    }

    void __cdecl PluginHost::ApiCompleteCall(const WXL_HostCallContext* call, uint32_t status, const void* reply, uint32_t replyBytes)
    {
        if (!g_activeHost || !call) return;
        g_activeHost->m_link.Complete(ToSlotRequest(*call), status, reply, replyBytes);
    }

    void __cdecl PluginHost::ApiCompleteCallWithLease(const WXL_HostCallContext* call, uint32_t status, const void* reply,
                                                      uint32_t replyBytes, const WXL_HostLease* lease)
    {
        if (!g_activeHost || !call) return;
        transport::Lease nativeLease{};
        if (lease && lease->tag)
        {
            nativeLease.offset = lease->offset;
            nativeLease.bytes  = lease->bytes;
            nativeLease.tag    = lease->tag;
        }
        g_activeHost->m_link.CompleteData(ToSlotRequest(*call), status, reply, replyBytes, nativeLease);
    }

    int __cdecl PluginHost::ApiAllocateLease(uint32_t bytes, uint32_t timeoutMs, WXL_HostLease* outLease)
    {
        if (!g_activeHost || !outLease || bytes == 0) return 0;
        transport::Lease lease{};
        uint8_t*         data = nullptr;
        if (!g_activeHost->m_link.AllocateLease(bytes, lease, data, timeoutMs)) return 0;
        outLease->offset   = lease.offset;
        outLease->bytes    = lease.bytes;
        outLease->tag      = lease.tag;
        outLease->reserved = 0;
        outLease->data     = data;
        return 1;
    }

    int __cdecl PluginHost::ApiPublishService(const char* name, uint32_t version, const void* api)
    {
        return g_activeHost && g_activeHost->PublishService(name, version, api) ? 1 : 0;
    }

    const void* __cdecl PluginHost::ApiGetService(const char* name, uint32_t version)
    {
        return g_activeHost ? g_activeHost->GetService(name, version) : nullptr;
    }

    int __cdecl PluginHost::ApiRegisterPeriodic(WXL_HostPeriodicFn fn, void* user)
    {
        if (!g_activeHost || !fn) return 0;
        std::lock_guard<std::mutex> guard(g_activeHost->m_lock);
        g_activeHost->m_periodics.push_back(PeriodicEntry{ fn, user });
        return 1;
    }

    const char* __cdecl PluginHost::ApiGetExtensionsDir() { return g_activeHost ? g_activeHost->m_extensionsDirUtf8.c_str() : ""; }
    const char* __cdecl PluginHost::ApiGetGameDir() { return g_activeHost ? g_activeHost->m_gameDirUtf8.c_str() : ""; }
    const char* __cdecl PluginHost::ApiGetLogPath() { return g_activeHost ? g_activeHost->m_logPathUtf8.c_str() : ""; }
    uint32_t    __cdecl PluginHost::ApiGetTerminalPid() { return g_activeHost ? g_activeHost->m_options.terminalPid : 0u; }
    void*       __cdecl PluginHost::ApiGetTerminalProcess() { return g_activeHost ? g_activeHost->m_link.TerminalProcess() : nullptr; }

    const char* __cdecl PluginHost::ApiGetCommandArg(const char* flagName)
    {
        if (!g_activeHost || !flagName) return nullptr;
        const auto it = g_activeHost->m_options.commandArgs.find(flagName);
        return it == g_activeHost->m_options.commandArgs.end() ? nullptr : it->second.c_str();
    }

    int __cdecl PluginHost::FilesIsChainReady()
    {
        if (!g_activeHost || !g_activeHost->m_options.clientFiles) return 0;
        return g_activeHost->m_options.clientFiles->load(std::memory_order_acquire) != nullptr ? 1 : 0;
    }

    int __cdecl PluginHost::FilesGetFileSize(const char* wowPath, uint64_t* outBytes)
    {
        if (!g_activeHost || !wowPath || !wowPath[0] || !g_activeHost->m_options.clientFiles) return 0;
        assets::ClientFiles* chain = g_activeHost->m_options.clientFiles->load(std::memory_order_acquire);
        if (!chain) return 0;
        const std::filesystem::path loose = chain->LoosePath(wowPath);
        if (!loose.empty())
        {
            std::error_code ec;
            const uint64_t  sz = std::filesystem::file_size(loose, ec);
            if (ec) return 0;
            if (outBytes) *outBytes = sz;
            return 1;
        }
        auto layout = chain->Layout(wowPath);
        if (!layout) return 0;
        if (outBytes) *outBytes = layout.value().size;
        return 1;
    }

    int __cdecl PluginHost::FilesReadFile(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes)
    {
        if (!g_activeHost || !wowPath || !wowPath[0] || !g_activeHost->m_options.clientFiles) return 0;
        assets::ClientFiles* chain = g_activeHost->m_options.clientFiles->load(std::memory_order_acquire);
        if (!chain) return 0;
        const std::filesystem::path loose = chain->LoosePath(wowPath);
        if (!loose.empty())
        {
            std::error_code ec;
            const uint64_t  sz = std::filesystem::file_size(loose, ec);
            if (ec || sz > dstCap)
            {
                if (!ec && outBytes) *outBytes = static_cast<uint32_t>(std::min<uint64_t>(sz, UINT32_MAX));
                return 0;
            }
            FILE* file = nullptr;
            if (_wfopen_s(&file, loose.c_str(), L"rb") != 0 || !file) return 0;
            const size_t n = sz ? std::fread(dst, 1, static_cast<size_t>(sz), file) : 0;
            std::fclose(file);
            if (outBytes) *outBytes = static_cast<uint32_t>(n);
            return n == sz ? 1 : 0;
        }
        auto layout = chain->Layout(wowPath);
        if (!layout) return 0;
        const uint64_t sz = layout.value().size;
        if (outBytes) *outBytes = static_cast<uint32_t>(std::min<uint64_t>(sz, UINT32_MAX));
        if (sz > dstCap) return 0;
        if (sz == 0) return 1;
        const assets::FileRange range{ 0, std::span<std::byte>(static_cast<std::byte*>(dst), static_cast<size_t>(sz)) };
        auto                    read = chain->ReadRanges(wowPath, std::span(&range, 1));
        return read && read.value() == sz ? 1 : 0;
    }

    void __cdecl PluginHost::HandlePluginLoadCall(void* user, const transport::SlotRequest& request)
    {
        auto* self = static_cast<PluginHost*>(user);
        protocol::plugins::PluginLoadReply reply{};
        reply.structSize = sizeof(reply);

        if (request.size < sizeof(protocol::plugins::PluginLoadRequest))
        {
            reply.status = 1u;
            std::snprintf(reply.message, sizeof(reply.message), "malformed PluginLoadRequest (%u bytes)", request.size);
            self->m_link.CompleteWith(request, reply);
            return;
        }

        protocol::plugins::PluginLoadRequest req{};
        std::memcpy(&req, request.payload, sizeof(req));
        req.pathUtf8[sizeof(req.pathUtf8) - 1] = '\0';

        std::string error;
        bool        already = false;
        if (self->LoadPlugin(req.pathUtf8, error, &already))
        {
            reply.status        = 0u;
            reply.alreadyLoaded = already ? 1u : 0u;
        }
        else
        {
            reply.status = 2u;
            std::snprintf(reply.message, sizeof(reply.message), "%s", error.c_str());
        }
        self->m_link.CompleteWith(request, reply);
    }
}
