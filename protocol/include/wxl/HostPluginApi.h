/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stable C ABI for x64 plugin modules loaded inside the wxl-host64 process. */

#ifndef WXL_HOST_PLUGIN_API_H
#define WXL_HOST_PLUGIN_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WXL_HOST_PLUGIN_API_VERSION 1u

/** Well-known x64 inter-plugin service names published inside the host process. */
#define WXL_HOST_SVC_SCHEDULER "wxl.host.scheduler"
#define WXL_HOST_SVC_FILES     "wxl.host.files"
#define WXL_HOST_SVC_VULKAN    "wxl.host.vulkan"

/** Log severity passed to WXL_HostApi::Log. */
#define WXL_HOST_LOG_INFO  0u
#define WXL_HOST_LOG_WARN  1u
#define WXL_HOST_LOG_ERROR 2u

/** Opaque handle identifying an in-flight synchronous IPC call from the x86 terminal. */
typedef struct WXL_HostCallContext
{
    uint32_t    slot;
    uint32_t    seq;
    uint32_t    kind;
    uint32_t    requestBytes;
    const void* request;
} WXL_HostCallContext;

/** Arena lease allocated in shared memory for returning large payloads from a synchronous call. */
typedef struct WXL_HostLease
{
    uint32_t offset;
    uint32_t bytes;
    uint32_t tag;
    uint32_t reserved;
    void*    data;
} WXL_HostLease;

/** Callback invoked on the host ingest thread when a fire-and-forget message arrives from x86. */
typedef void (__cdecl* WXL_HostMessageFn)(void* user, uint16_t id, const void* payload, uint32_t bytes);

/** Callback invoked on the host requests thread when a synchronous call arrives from x86. */
typedef void (__cdecl* WXL_HostCallFn)(void* user, const WXL_HostCallContext* call);

/** Callback invoked roughly every 10 seconds on the host periodic thread. */
typedef void (__cdecl* WXL_HostPeriodicFn)(void* user);

/** Callback invoked on the host ingest thread when the client signals FrameEnd. */
typedef void (__cdecl* WXL_HostFrameEndFn)(void* user, uint32_t frame);

/** Built-in VFS reader service published under WXL_HOST_SVC_FILES v1. */
typedef struct WXL_HostFilesApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    /** Returns non-zero once the client's archive chain is mounted and ready for reads. */
    int (__cdecl* IsChainReady)(void);

    /**
     * Reads an entire file from the client's VFS chain (loose patch files override MPQs).
     * Writes the exact file size to outBytes when non-null. Returns 1 on success, 0 if missing or too large.
     */
    int (__cdecl* ReadFile)(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes);

    /** Queries the byte size of a file in the client's VFS chain. Returns 1 if present. */
    int (__cdecl* GetFileSize)(const char* wowPath, uint64_t* outBytes);
} WXL_HostFilesApi;

/** Host service table handed to each x64 plugin in WXL_HostPluginEntry. */
typedef struct WXL_HostApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    /** Writes a formatted line to the host log under the plugin prefix. */
    void (__cdecl* Log)(uint32_t level, const char* pluginName, const char* message);

    /** Records a fatal error in shared memory and terminates the host process cleanly. */
    void (__cdecl* Fatal)(const char* reason);

    /** Registers a wait-free handler for an x86-to-x64 fire-and-forget message (opcodes 520..1023). */
    int (__cdecl* RegisterMessage)(uint16_t messageId, WXL_HostMessageFn fn, void* user);

    /** Registers a wait-free handler for an x86-to-x64 synchronous call (opcodes 520..1023). */
    int (__cdecl* RegisterCall)(uint16_t callKind, WXL_HostCallFn fn, void* user);

    /** Posts a fire-and-forget message back to the x86 terminal (thread-safe). */
    int (__cdecl* PostToTerminal)(uint16_t messageId, const void* payload, uint32_t bytes);

    /** Completes a synchronous call with an optional inline reply (safe from any thread). */
    void (__cdecl* CompleteCall)(const WXL_HostCallContext* call, uint32_t status, const void* reply, uint32_t replyBytes);

    /** Completes a synchronous call with an inline reply and an arena lease (safe from any thread). */
    void (__cdecl* CompleteCallWithLease)(const WXL_HostCallContext* call, uint32_t status, const void* reply,
                                          uint32_t replyBytes, const WXL_HostLease* lease);

    /** Allocates a contiguous shared-memory arena lease for returning large data in a call reply. */
    int (__cdecl* AllocateLease)(uint32_t bytes, uint32_t timeoutMs, WXL_HostLease* outLease);

    /** Publishes a named x64 service table for other host plugins to consume. Returns 1 on success. */
    int (__cdecl* PublishService)(const char* name, uint32_t version, const void* api);

    /** Resolves a named x64 service table published by the host or another plugin. Returns NULL if absent. */
    const void* (__cdecl* GetService)(const char* name, uint32_t version);

    /** Registers a callback invoked every ~10 seconds for periodic profiling logs. */
    int (__cdecl* RegisterPeriodic)(WXL_HostPeriodicFn fn, void* user);

    /** Returns the UTF-8 path to the client's Extensions root directory (e.g. "<game>/Extensions"). */
    const char* (__cdecl* GetExtensionsDir)(void);

    /** Returns the UTF-8 path to the game directory (parent of Logs/Extensions), or empty string in tests. */
    const char* (__cdecl* GetGameDir)(void);

    /** Returns the UTF-8 path to the host log file, or empty string if logging to stderr. */
    const char* (__cdecl* GetLogPath)(void);

    /** Returns the Win32 PID of the connected x86 terminal process. */
    uint32_t (__cdecl* GetTerminalPid)(void);

    /** Returns the native Win32 HANDLE of the connected x86 terminal process (owned by the host). */
    void* (__cdecl* GetTerminalProcess)(void);

    /** Looks up a command-line option value passed to the host (e.g. "--render-adapter"), or NULL if absent. */
    const char* (__cdecl* GetCommandArg)(const char* flagName);
} WXL_HostApi;

/** Descriptor filled by a plugin during WXL_HostPluginEntry. */
typedef struct WXL_HostPluginDesc
{
    uint32_t           structSize;
    uint32_t           order;      /**< Startup priority: lower starts first, higher stops first (default 500). */
    const char*        name;       /**< Short stable identifier (e.g. "wxl-vulkan-api", "wxl-modern-m2"). */
    void*              user;       /**< Opaque pointer passed to lifecycle callbacks. */
    int (__cdecl*      OnStart)(void* user);
    void (__cdecl*     OnStop)(void* user);
    WXL_HostFrameEndFn OnFrameEnd; /**< Optional per-frame hook invoked on the ingest thread. */
} WXL_HostPluginDesc;

/** Exported entry point symbol name looked up in every x64 host plugin DLL. */
#define WXL_HOST_PLUGIN_ENTRY_SYMBOL "WXL_HostPluginEntry"

/** Entry point signature exported by every x64 host plugin DLL. Returns 1 on success, 0 to decline loading. */
typedef int (__cdecl* WXL_HostPluginEntryFn)(const WXL_HostApi* host, WXL_HostPluginDesc* outDesc);

#ifdef __cplusplus
}
#endif

#endif /* WXL_HOST_PLUGIN_API_H */
