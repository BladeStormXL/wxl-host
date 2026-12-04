/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stable C ABI (version 2) for x64 plugin modules loaded inside the wxl-host64 process. No C++ type crosses it. */

#ifndef WXL_HOST_PLUGIN_API_H
#define WXL_HOST_PLUGIN_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WXL_HOST_PLUGIN_API_VERSION 2u

/** Well-known x64 inter-plugin service names published inside the host process. */
#define WXL_HOST_SVC_SCHEDULER "wxl.host.scheduler"
#define WXL_HOST_SVC_FILES     "wxl.host.files"
#define WXL_HOST_SVC_VULKAN    "wxl.host.vulkan"

/** Version under which the host publishes WXL_HOST_SVC_FILES (WXL_HostFilesApi). */
#define WXL_HOST_FILES_API_VERSION 2u

/** Version under which the host publishes WXL_HOST_SVC_SCHEDULER (WXL_HostSchedulerApi). */
#define WXL_HOST_SCHEDULER_API_VERSION 2u

/** Log severity passed to WXL_HostApi::Log. */
#define WXL_HOST_LOG_INFO  0u
#define WXL_HOST_LOG_WARN  1u
#define WXL_HOST_LOG_ERROR 2u

/** Value returned by WXL_HostApi::GetSetting when the key is not set. */
#define WXL_HOST_SETTING_ABSENT 0xFFFFFFFFu

/** Value returned by WXL_HostFilesApi::List when the archive chain is not ready or an argument is invalid. */
#define WXL_HOST_FILES_LIST_FAILED 0xFFFFFFFFu

/** Buffer size, in bytes, that always holds a loose file path returned by WXL_HostFilesApi::GetLoose. */
#define WXL_HOST_FILES_PATH_BYTES 1024u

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

/**
 * A named section and a named pair of auto-reset events shared with the plugin's x86 extension. Both sides open the
 * same channel by plugin name and channel name; the object names also carry the terminal process id, so two game
 * clients never share one. The section is zero-filled when created. Fill `structSize` with sizeof before the call.
 */
typedef struct WXL_HostSharedChannel
{
    uint32_t structSize;
    uint32_t created;     /**< 1 when this call created the objects, 0 when it attached to objects the peer made. */
    uint64_t bytes;       /**< Size of the mapped section, at least the requested size (rounded to a page). */
    void*    base;        /**< Start of the mapped section (page aligned). */
    void*    eventForX64; /**< Native event handle: the x86 side signals it, the x64 side waits on it. */
    void*    eventForX86; /**< Native event handle: the x64 side signals it, the x86 side waits on it. */
    void*    internal;    /**< Owned by the opener; do not touch. */
} WXL_HostSharedChannel;

/** Callback invoked on the host ingest thread when a fire-and-forget message arrives from x86. */
typedef void (__cdecl* WXL_HostMessageFn)(void* user, uint16_t id, const void* payload, uint32_t bytes);

/** Callback invoked on the host requests thread when a synchronous call arrives from x86. */
typedef void (__cdecl* WXL_HostCallFn)(void* user, const WXL_HostCallContext* call);

/** Callback invoked roughly every 10 seconds on the host periodic thread. */
typedef void (__cdecl* WXL_HostPeriodicFn)(void* user);

/** Callback invoked on the host ingest thread when the client signals FrameEnd. */
typedef void (__cdecl* WXL_HostFrameEndFn)(void* user, uint32_t frame);

/**
 * Callback invoked after the plugin's settings were replaced by an update from the x86 side. It runs on the host
 * ingest thread (or on the requests thread when a repeated load carries settings), never concurrently with itself,
 * and only once the plugin started. The plugin re-reads what it needs with WXL_HostApi::GetSetting.
 */
typedef void (__cdecl* WXL_HostSettingsFn)(void* user);

/** Callback invoked once when the client's archive chain is ready (see WXL_HostFilesApi::OnChainReady). It must return at once. */
typedef void (__cdecl* WXL_HostChainReadyFn)(void* user);

/** Callback receiving one listed path (normalised: lower case, backslashes). Return non-zero to stop the listing. */
typedef int (__cdecl* WXL_HostFileListFn)(void* user, const char* wowPath);

/** Identity of a loose file at one moment: a plugin compares two stamps to see that the file changed on disk. */
typedef struct WXL_HostFileStamp
{
    uint64_t size;      /**< Size on disk, in bytes. */
    uint64_t writeTime; /**< Last write time as 100 ns ticks since 1601-01-01 UTC. */
} WXL_HostFileStamp;

/** Built-in VFS reader service published under WXL_HOST_SVC_FILES, version WXL_HOST_FILES_API_VERSION. */
typedef struct WXL_HostFilesApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    /** Returns non-zero once the client's archive chain is mounted and ready for reads. */
    int (__cdecl* IsChainReady)(void);

    /**
     * Reads an entire file from the client's VFS chain (loose patch files override MPQs).
     * Writes the exact file size to outBytes when non-null, also when the file does not fit in dstCap.
     * Returns 1 on success, 0 if missing or too large.
     */
    int (__cdecl* ReadFile)(const char* wowPath, void* dst, uint32_t dstCap, uint32_t* outBytes);

    /**
     * Reads [offset, offset + size) of a file into dst. The range is clamped to the end of the file: outBytes
     * (when non-null) receives the bytes actually written, which is less than size at the end and 0 when offset
     * equals the file size. Returns 1 on success, 0 when the file is missing, offset lies beyond its end, or the
     * read failed. Inside an archive the file is inflated by sector, so a small range costs the sectors it touches.
     */
    int (__cdecl* ReadRange)(const char* wowPath, uint64_t offset, void* dst, uint32_t size, uint32_t* outBytes);

    /** Queries the byte size of a file in the client's VFS chain. Returns 1 if present. */
    int (__cdecl* GetFileSize)(const char* wowPath, uint64_t* outBytes);

    /**
     * Tells whether a file is a loose file on disk (a patch folder or the game folder) and where. Returns 1 when it
     * is; then pathOut (when non-null) receives the UTF-8 path with its terminating NUL and stampOut (when non-null)
     * the file's size and last write time. Returns 0 when the file is inside an archive, absent, or the path does not
     * fit in pathCap (WXL_HOST_FILES_PATH_BYTES always fits).
     */
    int (__cdecl* GetLoose)(const char* wowPath, char* pathOut, uint32_t pathCap, WXL_HostFileStamp* stampOut);

    /**
     * Registers a callback for the moment the client's archive chain is ready. It is called once: at once, on the
     * calling thread, when the chain is ready already; otherwise on the host requests thread when it becomes ready.
     * Returns 1 when registered or called, 0 when fn is null or the host is stopping.
     */
    int (__cdecl* OnChainReady)(WXL_HostChainReadyFn fn, void* user);

    /**
     * Lists the paths of the chain (the merged view, deletion markers left out) that start with prefix and end with
     * extension, sorted, calling fn for each on the calling thread; no lock is held, so fn may use this service.
     * prefix and extension are case insensitive, '/' reads as '\'; either may be NULL or empty (extension may omit
     * its dot, so "bls" and ".bls" are the same). Returns the number of paths passed to fn, or
     * WXL_HOST_FILES_LIST_FAILED when the chain is not ready or fn is null.
     */
    uint32_t (__cdecl* List)(const char* prefix, const char* extension, WXL_HostFileListFn fn, void* user);
} WXL_HostFilesApi;

/** A task set submitted to the host scheduler. Opaque; waited on once with WXL_HostSchedulerApi::Wait. */
typedef struct WXL_HostTaskSet WXL_HostTaskSet;

/** A dedicated thread created by the host for a plugin. Opaque. */
typedef struct WXL_HostThread WXL_HostThread;

/**
 * Body of a task set: processes the items [start, end). The host splits the set into ranges and calls this from its
 * worker threads (and from threads waiting on the set); threadIndex is below WXL_HostSchedulerApi::GetThreadCount.
 */
typedef void (__cdecl* WXL_HostTaskFn)(void* user, uint32_t start, uint32_t end, uint32_t threadIndex);

/** Body of a dedicated thread: loops until WXL_HostSchedulerApi::ShouldStop(self) returns non-zero, then returns. */
typedef void (__cdecl* WXL_HostThreadFn)(void* user, WXL_HostThread* self);

/** Called once when a dedicated thread is asked to stop, from the thread that asks, to wake a blocked body. */
typedef void (__cdecl* WXL_HostThreadWakeFn)(void* user);

/** Description of a dedicated thread. Fill `structSize` with sizeof, zero the rest, then set the fields. */
typedef struct WXL_HostThreadDesc
{
    uint32_t             structSize;
    uint32_t             reserved;    /**< Zero. */
    const char*          name;        /**< UTF-8 thread name, shown by debuggers; unique among the plugin's live threads. */
    WXL_HostThreadFn     Run;         /**< Thread body. */
    WXL_HostThreadWakeFn RequestStop; /**< Optional: wakes Run when it blocks (for example by signalling an event). */
    void*                user;        /**< Passed to Run and RequestStop. */
} WXL_HostThreadDesc;

/** Host job scheduler service published under WXL_HOST_SVC_SCHEDULER, version WXL_HOST_SCHEDULER_API_VERSION. */
typedef struct WXL_HostSchedulerApi
{
    uint32_t structSize;
    uint32_t apiVersion;

    /** Number of worker threads the scheduler runs (not counting the threads that wait on a set). */
    uint32_t (__cdecl* GetWorkerCount)(void);

    /** Number of distinct thread indices a task body can see: one more than the largest threadIndex (for scratch arrays). */
    uint32_t (__cdecl* GetThreadCount)(void);

    /**
     * Submits a task set of setSize items; fn(user, start, end, threadIndex) runs on ranges of at least minRange items
     * (0 reads as 1). Any thread may submit. Returns a handle to pass to Wait, or NULL when fn is null, setSize is 0
     * or the host is stopping. When the calling thread cannot be registered with the scheduler (no free slot), the set
     * runs to completion on the calling thread before Submit returns, as one range with threadIndex
     * GetThreadCount() - 1, an index shared by every thread in that case. The plugin must Wait on every handle; the
     * host also waits for sets still pending once the plugins stopped.
     */
    WXL_HostTaskSet* (__cdecl* Submit)(WXL_HostTaskFn fn, void* user, uint32_t setSize, uint32_t minRange);

    /** Returns non-zero when every range of the set has run. The handle stays valid. */
    int (__cdecl* IsComplete)(const WXL_HostTaskSet* set);

    /** Waits until the set has run, helping to run it, then releases the handle: it is invalid afterwards. */
    void (__cdecl* Wait)(WXL_HostTaskSet* set);

    /**
     * Starts a dedicated thread created and joined by the host. It is owned by the plugin whose module holds
     * desc->Run. Returns NULL when the description is invalid, the name is in use by a live thread of the plugin, or
     * the host is stopping. The thread may submit and wait on task sets. When a plugin stops, the host asks each of its
     * threads to stop and joins it before it calls the plugin's OnStop (and joins any thread OnStop started), so no
     * thread outlives OnStop.
     */
    WXL_HostThread* (__cdecl* StartThread)(const WXL_HostThreadDesc* desc);

    /** Returns non-zero once the thread was asked to stop. Callable from the thread's own body. */
    int (__cdecl* ShouldStop)(const WXL_HostThread* thread);

    /**
     * Asks the thread to stop (calls its RequestStop once), joins it and releases the handle. Must not be called
     * from the thread itself; from there return from Run instead.
     */
    void (__cdecl* StopThread)(WXL_HostThread* thread);
} WXL_HostSchedulerApi;

/**
 * Host service table handed to each x64 plugin in WXL_HostPluginEntry. Each plugin gets its own table: GetSetting
 * and the shared channel functions act for the plugin that holds the table.
 */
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

    /**
     * Copies the UTF-8 value of one of the plugin's own settings (the key=value lines the x86 extension passed to
     * LoadPlugin or sent in a later update) into out, with a terminating NUL, truncated to outCap bytes. Returns the
     * full length of the value without the NUL (so a result of outCap or more means truncation), or
     * WXL_HOST_SETTING_ABSENT when the key is not set. out may be NULL with outCap 0 to ask the length. Callable
     * from any thread, from the entry point on.
     */
    uint32_t (__cdecl* GetSetting)(const char* key, char* out, uint32_t outCap);

    /**
     * Creates or opens the plugin's named section and event pair for `channel` (1 to 48 characters of A-Z a-z 0-9 . _),
     * of at least `bytes` bytes, and fills out. The names derive from the terminal process id, the plugin's name
     * (WXL_HostPluginDesc::name, so call it from OnStart or later) and the channel. Returns 1 on success, 0 when a
     * name is invalid, the section exists with a smaller size, or the system refuses.
     */
    int (__cdecl* OpenSharedChannel)(const char* channel, uint64_t bytes, WXL_HostSharedChannel* out);

    /** Unmaps the section and closes the events of a channel opened with OpenSharedChannel, then clears `channel`. */
    void (__cdecl* CloseSharedChannel)(WXL_HostSharedChannel* channel);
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
    /**
     * Version of the message protocol between the plugin and its x86 extension. The x86 LoadPlugin passes the
     * version it expects; a different value fails the load with a message naming both. A plugin without an x86
     * counterpart leaves 0 and is loaded without a check from the host command line.
     */
    uint32_t           protocolVersion;
    uint32_t           reserved;   /**< Zero. */
    WXL_HostSettingsFn OnSettings; /**< Optional: called after the settings were replaced by an update. */
} WXL_HostPluginDesc;

/** Exported entry point symbol name looked up in every x64 host plugin DLL. */
#define WXL_HOST_PLUGIN_ENTRY_SYMBOL "WXL_HostPluginEntry"

/** Entry point signature exported by every x64 host plugin DLL. Returns 1 on success, 0 to decline loading. */
typedef int (__cdecl* WXL_HostPluginEntryFn)(const WXL_HostApi* host, WXL_HostPluginDesc* outDesc);

#ifdef __cplusplus
}
#endif

#endif /* WXL_HOST_PLUGIN_API_H */
