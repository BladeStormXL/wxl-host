-- The single definition of the protocol between the terminal (x86) and the engine (x64).
-- tools/gen_protocol.lua turns it into include/wxl/host/protocol/Protocol.gen.hpp: edit this file only.
--
-- Rules (enforced by the generator):
--   types: u8 u16 u32 u64 i8 i16 i32 i64 f32 f64 handle, or an array such as "u8[64]";
--   no pointer, no bool, no size_t, no implicit padding (write a "pad" field);
--   a message's size is a multiple of 8; ids are unique and never reused.
-- Changing a field changes the schema fingerprint: terminal and engine must then be rebuilt together.
--
-- The section layout itself (header, rings, slots) is wxl/host/transport/Section.hpp, versioned by its own
-- kLayoutVersion.

return {
    name    = "wxl-host",
    version = { major = 0, minor = 8 },

    messages = {
        -- Link.
        {
            id = 1, name = "Hello", from = "terminal",
            doc = "First message of the terminal once the handshake is accepted.",
            fields = {
                { "u32", "protocolMajor" },
                { "u32", "protocolMinor" },
                { "u64", "schemaHash" },
                { "u32", "terminalPid" },
                { "u32", "pad0" },
            },
        },
        {
            id = 2, name = "HelloReply", from = "engine",
            doc = "The engine's answer to Hello; status 0 = accepted.",
            fields = {
                { "u32", "protocolMajor" },
                { "u32", "protocolMinor" },
                { "u64", "schemaHash" },
                { "u32", "enginePid" },
                { "u32", "status" },
            },
        },
        {
            id = 3, name = "Shutdown", from = "terminal",
            doc = "The terminal stops (the game exits): the engine stops its systems and leaves.",
            fields = {
                { "u32", "reason" },
                { "u32", "pad0" },
            },
        },

        -- Frame.
        {
            id = 10, name = "FrameBegin", from = "terminal",
            doc = "The client's logic tick of frame `frame` starts (OnUpdate).",
            fields = {
                { "u32", "frame" },
                { "u32", "dtMicros" },
                { "u64", "qpc" },
            },
        },
        {
            id = 11, name = "FrameEnd", from = "terminal",
            doc = "The client's frame is drawn, before Present (OnFrame).",
            fields = {
                { "u32", "frame" },
                { "u32", "pad0" },
            },
        },
        {
            id = 12, name = "FrameDone", from = "engine",
            doc = "The engine has finished its work for `frame`.",
            fields = {
                { "u32", "frame" },
                { "u32", "workMicros" },
            },
        },

        -- Vulkan primary device switch (wxl_docs: host/gateway.md#the-switch-rendervulkanbackend).
        {
            id = 27, name = "RenderGpuQuery", from = "terminal",
            doc = "Terminal queries the host's chosen Vulkan GPU (floor status, adapter LUID, keyed mutex capability) before creating its D3D11 swapchain.",
            fields = {
                { "u32", "flags" },
                { "u32", "pad0" },
            },
        },
        {
            id = 28, name = "RenderGpuReply", from = "engine",
            doc = "Answer to RenderGpuQuery: `floorMet` 1 if a Vulkan GPU meets the floor; `keyedMutex` 1 if VK_KHR_win32_keyed_mutex is available; `(luidLow, luidHigh)` is the DXGI adapter LUID; UTF-8 GPU name or reason follows (`textBytes`).",
            fields = {
                { "u32", "floorMet" },
                { "u32", "keyedMutex" },
                { "u32", "luidLow" },
                { "i32", "luidHigh" },
                { "u32", "textBytes" },
                { "u32", "pad0" },
            },
        },
        {
            id = 29, name = "GxSwitchStart", from = "terminal",
            doc = "Terminal asks the engine to start the primary Vulkan CGxDevice replay reading from `streamSection` (UTF-16 name follows, `streamNameBytes`) and rendering into two duplicated D3D11 shared NT handles (`sharedHandle0`, `sharedHandle1`) at width x height.",
            fields = {
                { "u32", "width" },
                { "u32", "height" },
                { "u32", "keyedMutex" },
                { "u32", "flags" },
                { "handle", "sharedHandle0" },
                { "handle", "sharedHandle1" },
                { "u64", "streamSectionBytes" },
                { "u32", "streamNameBytes" },
                { "u32", "pad0" },
            },
        },
        {
            id = 30, name = "GxSwitchResize", from = "terminal",
            doc = "Terminal asks the engine to resize backbuffer/depth to width x height and re-import the two duplicated shared NT handles while preserving shaders, textures, and pools.",
            fields = {
                { "u32", "width" },
                { "u32", "height" },
                { "u32", "keyedMutex" },
                { "u32", "pad0" },
                { "handle", "sharedHandle0" },
                { "handle", "sharedHandle1" },
            },
        },
        {
            id = 31, name = "GxSwitchStatus", from = "engine",
            doc = "Answer to GxSwitchStart / GxSwitchResize / GxSwitchStop: `state` 1 running, 2 refused, 3 stopped. Optional UTF-8 text follows (`textBytes`).",
            fields = {
                { "u32", "state" },
                { "u32", "textBytes" },
            },
        },
        {
            id = 32, name = "GxSwitchStop", from = "terminal",
            doc = "Terminal stops the primary Vulkan GX session and frees Vulkan resources.",
            fields = {
                { "u32", "reason" },
                { "u32", "pad0" },
            },
        },

        -- Files: Wow.exe asks, the engine opens the archives and reads every file. Calls from the
        -- terminal; a request's variable part (a path, a name) follows its fixed fields, in the client's ANSI code
        -- page, without a terminating zero. A reply's error is a Windows error code the client's SErrSetLastError
        -- receives (0 = none).
        {
            id = 200, name = "FilesStart", from = "terminal",
            doc = "The client's paths and locale, before its first archive: base path, data path, data path 2, locale strings follow (sizes here). The engine opens the planned chain ahead.",
            fields = {
                { "u32", "basePathBytes" },
                { "u32", "dataPathBytes" },
                { "u32", "dataPath2Bytes" },
                { "u32", "localeBytes" },
            },
        },
        {
            id = 201, name = "FilesStartReply", from = "engine",
            doc = "Archives and patch folders opened ahead, and the names they hold.",
            fields = {
                { "u32", "archives" },
                { "u32", "error" },
                { "u64", "names" },
            },
        },
        {
            id = 202, name = "ArchiveOpen", from = "terminal",
            doc = "SFile::OpenArchive 0x00421950 / SFileOpenArchive 0x00422040 (parent 0), or SFile::OpenPathAsArchive 0x00421A10 (the parent's token); the path follows.",
            fields = {
                { "i32", "priority" },
                { "u32", "flags" },
                { "u32", "parent" },
                { "u32", "pathBytes" },
            },
        },
        {
            id = 203, name = "ArchiveOpenReply", from = "engine",
            doc = "The archive's token (0 when it did not open, with the error).",
            fields = {
                { "u32", "token" },
                { "u32", "error" },
            },
        },
        {
            id = 204, name = "ArchiveClose", from = "terminal",
            doc = "SFile::CloseArchive 0x00421720 / SFileCloseArchive 0x00421FA0.",
            fields = {
                { "u32", "token" },
                { "u32", "pad0" },
            },
        },
        {
            id = 205, name = "FileOpen", from = "terminal",
            doc = "SFile::OpenEx 0x00424B50: on an archive's token, or 0 to search as FindFile 0x00424780 does; the name follows. The first `prefetch` bytes come back with the reply.",
            fields = {
                { "u32", "archive" },
                { "u32", "flags" },
                { "u32", "nameBytes" },
                { "u32", "prefetch" },
            },
        },
        {
            id = 206, name = "FileOpenReply", from = "engine",
            doc = "The open file (0 when the whole file came back and the engine closed it, or when it did not open), its size, where it lives (0 chain, 1 explicit archive, 2 disk), and `dataBytes` from its start: inline after this header, or in the arena.",
            fields = {
                { "u32", "file" },
                { "u32", "error" },
                { "u64", "size" },
                { "u32", "origin" },
                { "u32", "dataBytes" },
            },
        },
        {
            id = 207, name = "FileRead", from = "terminal",
            doc = "Reads `bytes` of an open file from `offset`.",
            fields = {
                { "u32", "file" },
                { "u32", "bytes" },
                { "u64", "offset" },
            },
        },
        {
            id = 208, name = "FileReadReply", from = "engine",
            doc = "The bytes read (fewer at the end of the file): inline after this header, or in the arena.",
            fields = {
                { "u32", "bytes" },
                { "u32", "error" },
            },
        },
        {
            id = 209, name = "FileClose", from = "terminal",
            doc = "SFileCloseFile 0x00422910 of an open file.",
            fields = {
                { "u32", "file" },
                { "u32", "pad0" },
            },
        },
        {
            id = 210, name = "FileExists", from = "terminal",
            doc = "SFile::FileExists 0x00424E50 / FileExistsEx 0x00424B10 / FileGetIsLocalAmount 0x004217E0; the name follows.",
            fields = {
                { "u32", "flags" },
                { "u32", "nameBytes" },
            },
        },
        {
            id = 211, name = "FileExistsReply", from = "engine",
            doc = "Whether FindFile finds the name, and the file's size when it opens.",
            fields = {
                { "u32", "found" },
                { "u32", "opens" },
                { "u64", "size" },
            },
        },
        {
            id = 212, name = "FilesReport", from = "terminal",
            doc = "Once, when the client's archives are all asked (after OpenArchives 0x00405DD0): what the terminal saw, for the engine's log line.",
            fields = {
                { "u32", "archivesAsked" },
                { "u32", "archivesRefused" },
                { "u32", "nativeOpensBlocked" },
                { "u32", "pad0" },
            },
        },
        {
            id = 213, name = "FileMissing", from = "terminal",
            doc = "A message, not a call: a name the client asked for and the engine did not find. `entry` is the client function asked (1 SFile::OpenEx 0x00424B50, 2 SFileLoadFileEx 0x00421FF0, 3 SFile::FileExists 0x00424E50, 4 SFile::FileExistsEx 0x00424B10, 5 SFile::FileGetIsLocalAmount 0x004217E0, 6 SFile::FileExistsInArchives 0x00421FC0), `flags` the lookup flags sent, `archive` the explicit archive's token (0 none), `caller` and `caller2` the first two return addresses of the client's stack outside the terminal and WarcraftXL.dll (0 unknown); the name follows.",
            fields = {
                { "u32", "entry" },
                { "u32", "flags" },
                { "u32", "archive" },
                { "u32", "caller" },
                { "u32", "caller2" },
                { "u32", "nameBytes" },
            },
        },

        -- Bench (LinkBench, outside the game).
        {
            id = 100, name = "BenchEcho", from = "terminal",
            doc = "Answered at once by BenchEchoReply with the same fields.",
            fields = {
                { "u32", "seq" },
                { "u32", "pad0" },
                { "u64", "sentQpc" },
            },
        },
        {
            id = 101, name = "BenchEchoReply", from = "engine",
            doc = "The echo of BenchEcho.",
            fields = {
                { "u32", "seq" },
                { "u32", "pad0" },
                { "u64", "sentQpc" },
            },
        },
        {
            id = 102, name = "BenchData", from = "terminal",
            doc = "A 64-byte message of the throughput run.",
            fields = {
                { "u32", "seq" },
                { "u32", "pad0" },
                { "u8[56]", "payload" },
            },
        },
        {
            id = 103, name = "BenchDataEnd", from = "terminal",
            doc = "The throughput run is over: the engine answers BenchDataReport.",
            fields = {
                { "u32", "sent" },
                { "u32", "pad0" },
            },
        },
        {
            id = 104, name = "BenchDataReport", from = "engine",
            doc = "What the engine received during the throughput run.",
            fields = {
                { "u32", "received" },
                { "u32", "outOfOrder" },
                { "u64", "bytes" },
            },
        },
        {
            id = 105, name = "BenchBlob", from = "terminal",
            doc = "A call: the engine sends `bytes` of a known pattern by `mode` (0 arena lease copied by the engine, 1 ring chunks of `chunk` bytes to the receiver, 2 WriteProcessMemory to `dstAddress`, 3 arena lease written in place).",
            fields = {
                { "u32", "bytes" },
                { "u32", "mode" },
                { "u64", "dstAddress" },
                { "u32", "chunk" },
                { "u32", "pad0" },
            },
        },
        {
            id = 106, name = "BenchBlobReply", from = "engine",
            doc = "Inline reply of BenchBlob; the data is in the arena (modes 0, 3), in the ring (1) or already written (2).",
            fields = {
                { "u32", "bytes" },
                { "u32", "chunks" },
            },
        },
        {
            id = 107, name = "BenchBlobChunk", from = "engine",
            doc = "One chunk of a BenchBlob in mode 1; `size` data bytes follow this header in the record.",
            fields = {
                { "u32", "offset" },
                { "u32", "size" },
                { "u32", "total" },
                { "u32", "pad0" },
            },
        },
    },
}
