/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stable C ABI for the x86 WarcraftXL service ("wxl.host") published by the host terminal extension. */

#ifndef WXL_HOST_TERMINAL_API_H
#define WXL_HOST_TERMINAL_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WXL_HOST_TERMINAL_API_NAME    "wxl.host"
#define WXL_HOST_TERMINAL_API_VERSION 1u

/** Callback invoked on the terminal receiver thread when an x64 plugin posts a message back to x86. */
typedef void (__cdecl* WXL_HostTermMessageFn)(void* user, uint16_t id, const void* payload, uint32_t bytes);

/** Service table published by wxl-host under WXL_HOST_TERMINAL_API_NAME v1. */
typedef struct WXL_HostTerminalApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    /** Returns 1 if the x64 host process has completed its handshake, 0 otherwise. */
    int (__cdecl* IsReady)(void);

    /** Waits for the x64 host handshake if launched asynchronously. Returns 1 when ready. */
    int (__cdecl* EnsureReady)(void);

    /** Returns the Win32 PID of the running x64 host process, or 0 if not ready. */
    uint32_t (__cdecl* GetEnginePid)(void);

    /** Returns the UTF-8 path to the host extension folder (where the host executable resides). */
    const char* (__cdecl* GetHostDir)(void);

    /** Posts a fire-and-forget message to the x64 host (opcodes 520..1023, thread-safe). Returns 1 on success. */
    int (__cdecl* Post)(uint16_t messageId, const void* payload, uint32_t bytes);

    /**
     * Executes a synchronous call into the x64 host (opcodes 520..1023, thread-safe) and copies inline and
     * arena reply buffers into caller-owned storage. Returns 0 (CallStatus::Ok) on transport success.
     */
    uint32_t (__cdecl* CallCopy)(uint16_t callKind, const void* request, uint32_t requestBytes,
                                 void* reply, uint32_t replyCap, uint32_t* outReplyBytes,
                                 void* data, uint32_t dataCap, uint32_t* outDataBytes,
                                 uint32_t timeoutMs);

    /** Registers a wait-free callback for x64-to-x86 messages in the plugin opcode range (520..1023). */
    int (__cdecl* OnMessage)(uint16_t messageId, WXL_HostTermMessageFn fn, void* user);

    /**
     * Synchronously requests the x64 host to load a companion x64 plugin DLL (UTF-8 path).
     * Returns 1 on success (including if already loaded), 0 on failure with errorOut populated.
     */
    int (__cdecl* LoadPlugin)(const char* dllPathUtf8, char* errorOut, uint32_t errorCap);
} WXL_HostTerminalApi;

#ifdef __cplusplus
}
#endif

#endif /* WXL_HOST_TERMINAL_API_H */
