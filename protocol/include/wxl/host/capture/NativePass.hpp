// The native pass chunk of the GX stream: a program of the host's own, named, run at the point of
// the stream where an extension asked for it (wxl.gxnative). Header-only, x86 (the terminal writes it) and x64 (the engine
// reads it).
//
// Body of a kChunkNativePass ('NPAS'), little-endian, every part right after the one before (no padding inside):
//   NativePassRecord                       48 bytes
//   NativePassInput[record.inputCount]     16 bytes each
//   parameters[record.paramBytes]          the program's parameter block, as the extension laid it out
//   name[record.nameBytes]                 the program's name, ASCII, no terminating zero: "<extension>/<program>"
//                                          (the programs are .spv files under the extension's name)
// The parameters come before the name so that they start 16-byte aligned in the body (48 + 16 n).
//
// Compute passes and volumes (wxl.gxnative version 2 and later; the record's layout is unchanged: abi 1): a compute pass
// (kNativePassCompute, its groups in rect[0..2]) and volumes (kNativeInputVolume: memory the engine keeps between frames
// for the pass's extension, its number, format and size packed in the input's id; written by address with
// kNativeSamplerStorage, else sampled). An engine without them refuses such a chunk (unknown flag or input kind) and
// the stream goes on.
//
// Frame-aware flags, inputs and chunk (wxl.gxnative version 3 and later; the record's layout is unchanged: abi 1):
//   - two flags: kNativePassLinearDepth (the world's linear depth and its Hi-Z, made by the engine once a frame when a pass
//     asks) and kNativePassHistory (the previous frame's linear depth and colour, kept by the engine at each world's end
//     once a pass has asked);
//   - two inputs named by a string: kNativeInputFile (a file the engine reads itself, by its path) and
//     kNativeInputSharedVolume (another extension's volume, "<extension>:<number>"). The input's id holds the string's
//     length (bits 0-7, 1..127) and, for a shared volume, the size it expects (bits 32-63, as NativeVolumeId's; 0: any);
//     the strings follow the name, in the inputs' order, without terminating zeros:
//       NativePassRecord, NativePassInput[n], parameters, name, strings
//   - a chunk of its own, kChunkNativeFrame: NativeFrameRecord, the world's frame block, at the world's begin and end.
// An engine without them (version 2) refuses a pass with these flags or inputs (an unknown flag or kind) and skips the
// frame chunk (an unknown id): the stream goes on.
//
// A reader that does not know the chunk skips it (ReadChunk's default case): an old engine or tool reads a stream or a
// .gxcap that holds one, without the pass. A chunk that breaks these rules is refused by DecodeNativePass with its
// reason and the stream goes on (StreamSink::OnNativePassRefused): a native pass never stops the game.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "wxl/host/capture/Format.hpp"
#include "wxl/host/capture/Writer.hpp"

namespace wxl::host::capture {

    /// The record's layout version, written first in each chunk and in StreamControl::nativePassAbi.
    inline constexpr uint32_t kNativePassAbi = 1;

    /// The limits of a pass, the same as the public header's (GxNativeApi.h): 4 KiB of parameters
    /// (the colour grading needs 12 bytes, the height fog about 220), 8 inputs, names of 127 bytes (an
    /// extension's folder name, a '/', the program's name).
    inline constexpr uint32_t kNativePassMaxParamBytes = 4096;
    inline constexpr uint32_t kNativePassMaxInputs     = 8;
    inline constexpr uint32_t kNativePassMaxNameBytes  = 127;

    /// NativePassRecord::flags.
    enum NativePassFlags : uint32_t {
        kNativePassReadsScene   = 1u << 0, ///< reads the scene's colour so far (a copy the host makes before the pass)
        kNativePassReadsDepth   = 1u << 1, ///< reads the world's depth (the host's own depth buffer)
        kNativePassBlend        = 1u << 2, ///< blends its output over the target (source alpha); else replaces it
        kNativePassCompute      = 1u << 3, ///< a compute program (<name>.cs.spv), rect[0..2] its groups
        kNativePassLinearDepth  = 1u << 4, ///< reads the world's linear depth and its Hi-Z (made once a frame)
        kNativePassHistory      = 1u << 5, ///< reads the previous frame's linear depth and colour
        kNativePassReadsStencil = 1u << 6, ///< snapshots/exposes the 8-bit semantic stencil buffer in NativeFrame::slots.y
        kNativePassReadsLights  = 1u << 7, ///< reads the shared frame point lights SSBO in NativeFrame::lights
        kNativePassKnownFlags   = kNativePassReadsScene | kNativePassReadsDepth | kNativePassBlend | kNativePassCompute |
                                  kNativePassLinearDepth | kNativePassHistory | kNativePassReadsStencil | kNativePassReadsLights,
    };

    /// NativePassInput::kind.
    enum NativePassInputKind : uint32_t {
        kNativeInputGxTexture = 1,  ///< id: a GX texture as the stream names it (its TEX record is in the stream before)
        kNativeInputFile      = 2,  ///< a file the engine reads itself, its path in the strings (id: its length)
        kNativeInputVolume    = 3,  ///< a volume of the pass's extension (NativeVolumeOf its id)
        kNativeInputSharedVolume = 4,  ///< another extension's volume, "<extension>:<number>" in the strings
    };

    /// The longest string an input names (a file's path, a shared volume's name).
    inline constexpr uint32_t kNativeStringMaxBytes = 127;

    /// The inputs named by a string after the pass's name.
    constexpr bool NativeInputHasString(uint32_t kind) { return kind == kNativeInputFile || kind == kNativeInputSharedVolume; }

    /// Such an input's id: its string's length (bits 0-7) and, for a shared volume, the size it expects (bits
    /// 32-63, as NativeVolumeId's high word; 0: any size).
    constexpr uint64_t NativeStringInputId(uint32_t length, uint32_t expectedSize = 0) {
        return (static_cast<uint64_t>(expectedSize) << 32) | (length & 0xFFu);
    }
    constexpr uint32_t NativeStringLength(uint64_t id) { return static_cast<uint32_t>(id & 0xFFu); }

    /// "<extension>:<number>", an extension's name (one segment of NativePassNameValid's characters, not only
    /// dots) and a number 1 to 255 in decimal without a leading zero. False when it is not one.
    constexpr bool NativeSharedVolumeName(std::string_view name, std::string_view* extension = nullptr, uint32_t* number = nullptr) {
        const size_t colon = name.find(':');
        if (colon == std::string_view::npos || colon == 0 || colon + 1 >= name.size() || name.size() - colon - 1 > 3) return false;
        const std::string_view ext = name.substr(0, colon);
        size_t dots = 0;
        for (const char c : ext) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) return false;
            dots += c == '.';
        }
        if (dots == ext.size() || name[colon + 1] == '0') return false;
        uint32_t n = 0;
        for (const char c : name.substr(colon + 1)) {
            if (c < '0' || c > '9') return false;
            n = n * 10 + static_cast<uint32_t>(c - '0');
        }
        if (n < 1 || n > 255) return false;
        if (extension) *extension = ext;
        if (number) *number = n;
        return true;
    }

    /// NativePassInput::sampler. The four a full-screen pass needs; more would take a word of their own.
    enum NativePassSampler : uint32_t {
        kNativeSamplerLinearClamp = 0,
        kNativeSamplerPointClamp  = 1,
        kNativeSamplerLinearWrap  = 2,
        kNativeSamplerPointWrap   = 3,
        kNativeSamplerCount       = 4,
        /// A volume's memory by its device address (read and written), the first kNativeStorageInputs only.
        kNativeSamplerStorage     = 4,
    };

    /// The inputs that can be a volume's address (NativePush::buffers in the engine).
    inline constexpr uint32_t kNativeStorageInputs = 6;

    /// A volume's texel formats (GxNativeApi.h WXL_GXNATIVE_VOLUME_*).
    enum NativeVolumeFormat : uint32_t {
        kNativeVolumeRgba16f = 1,  ///< 8 bytes
        kNativeVolumeRg16f   = 2,  ///< 4 bytes
        kNativeVolumeR32f    = 3,  ///< 4 bytes
        kNativeVolumeRgba8   = 4,  ///< 4 bytes, unorm, r in the low byte
    };

    /// A volume as its input's id names it: bits 0-7 its number (1..255), 8-15 its format, 32-42 its width,
    /// 43-53 its height, 54-63 its depth (1: a 2D image). The terminal makes the id from the public header's
    /// WXL_GXNATIVE_VOLUME (low word) and WXL_GXNATIVE_VOLUME_SIZE (high word).
    struct NativeVolumeShape {
        uint32_t number = 0, format = 0, width = 0, height = 0, depth = 0;
    };

    constexpr NativeVolumeShape NativeVolumeOf(uint64_t id) {
        NativeVolumeShape v;
        v.number = static_cast<uint32_t>(id & 0xFFu);
        v.format = static_cast<uint32_t>((id >> 8) & 0xFFu);
        const uint32_t size = static_cast<uint32_t>(id >> 32);
        v.width  = size & 0x7FFu;
        v.height = (size >> 11) & 0x7FFu;
        v.depth  = (size >> 22) & 0x3FFu;
        return v;
    }

    constexpr uint64_t NativeVolumeId(uint32_t number, uint32_t format, uint32_t width, uint32_t height, uint32_t depth) {
        const uint32_t size = ((depth & 0x3FFu) << 22) | ((height & 0x7FFu) << 11) | (width & 0x7FFu);
        return (static_cast<uint64_t>(size) << 32) | ((format & 0xFFu) << 8) | (number & 0xFFu);
    }

    /// The bytes of a texel of @p format, 0 when unknown.
    constexpr uint32_t NativeVolumeTexelBytes(uint32_t format) {
        return format == kNativeVolumeRgba16f ? 8u : (format >= kNativeVolumeRg16f && format <= kNativeVolumeRgba8) ? 4u : 0u;
    }

    struct NativePassRecord {
        uint32_t abi;         ///< kNativePassAbi
        uint32_t flags;       ///< NativePassFlags
        uint32_t nameBytes;   ///< 1..kNativePassMaxNameBytes (NativePassNameValid)
        uint32_t paramBytes;  ///< 0..kNativePassMaxParamBytes, a multiple of 4 (the program reads words)
        uint32_t inputCount;  ///< 0..kNativePassMaxInputs
        uint32_t reserved;    ///< 0 (every pass runs where it is in the stream, before the interface)
        int32_t  rect[4];     ///< x0, y0, x1, y1 in pixels of the target; all 0: the whole target
        uint64_t target;      ///< 0: the back buffer; else a GX render target texture of the stream
    };
    static_assert(sizeof(NativePassRecord) == 48, "NativePassRecord is part of the stream's format");

    struct NativePassInput {
        uint32_t kind;     ///< NativePassInputKind
        uint32_t sampler;  ///< NativePassSampler
        uint64_t id;       ///< the GX texture's id (kNativeInputGxTexture)
    };
    static_assert(sizeof(NativePassInput) == 16, "NativePassInput is part of the stream's format");

    /// A decoded chunk. The pointers point into the chunk's body: valid while the chunk is (one ReadChunk call).
    struct NativePassView {
        NativePassRecord record = {};
        NativePassInput  inputs[kNativePassMaxInputs] = {};
        const uint8_t*   params = nullptr;  ///< record.paramBytes bytes (null when 0)
        std::string_view name;
        std::string_view strings[kNativePassMaxInputs];  ///< input i's path or shared volume's name (empty: none)
    };

    /// A name the host can look up: 1 to 127 bytes of [a-z0-9._-] in segments split by '/' (an extension's name, then
    /// the program's: "wxl-modern-adt/grade"), no segment empty, "." or "..": the name leads to a file, so
    /// that it can never leave the programs' folders. Lower case, so that "Grade" and "grade" cannot be two programs.
    /// The characters cover names such as "grade", "fog-height" and "fxaa" and the extensions' folder names.
    constexpr bool NativePassNameValid(std::string_view name) {
        if (name.empty() || name.size() > kNativePassMaxNameBytes) return false;
        size_t segment = 0, dots = 0;
        for (size_t i = 0; i <= name.size(); ++i) {
            if (i == name.size() || name[i] == '/') {
                if (segment == 0 || dots == segment) return false;  // empty, ".", "..", "..."
                segment = dots = 0;
                continue;
            }
            const char c  = name[i];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) return false;
            ++segment;
            dots += c == '.';
        }
        return true;
    }

    /// A file's path follows the rule of a pass's name: it leads to a file of the data chain or of the
    /// extension's data folder and can never leave them.
    constexpr bool NativePathValid(std::string_view path) { return NativePassNameValid(path); }

    /// The bytes of a chunk's body for @p record (its counts as they are) without the inputs' strings.
    constexpr size_t NativePassBodyBytes(const NativePassRecord& record) {
        return sizeof(NativePassRecord) + static_cast<size_t>(record.inputCount) * sizeof(NativePassInput) + record.paramBytes +
               record.nameBytes;
    }

    /// The bytes of the inputs' strings (NativeStringLength of each input that has one).
    constexpr size_t NativePassStringBytes(const NativePassRecord& record, const NativePassInput* inputs) {
        size_t bytes = 0;
        for (uint32_t i = 0; i < record.inputCount && i < kNativePassMaxInputs; ++i)
            if (NativeInputHasString(inputs[i].kind)) bytes += NativeStringLength(inputs[i].id);
        return bytes;
    }

    /// Why @p record and @p inputs cannot make a pass the host reads, or null. The terminal checks before it writes,
    /// the engine after it reads: the same rules on both sides.
    inline const char* NativePassInvalid(const NativePassRecord& record, const NativePassInput* inputs) {
        if (record.abi != kNativePassAbi) return "unknown record version (abi)";
        if (record.flags & ~static_cast<uint32_t>(kNativePassKnownFlags)) return "unknown flags";
        if (record.reserved != 0) return "reserved word not 0";
        if (record.nameBytes == 0 || record.nameBytes > kNativePassMaxNameBytes) return "name empty or longer than 127 bytes";
        if (record.paramBytes > kNativePassMaxParamBytes) return "parameters larger than 4096 bytes";
        if (record.paramBytes % 4 != 0) return "parameters not a multiple of 4 bytes";
        if (record.inputCount > kNativePassMaxInputs) return "more than 8 inputs";
        const bool compute = (record.flags & kNativePassCompute) != 0;
        if (compute) {
            if (record.flags & (kNativePassReadsScene | kNativePassBlend)) return "a compute pass that reads the scene or blends";
            if (record.target != 0) return "a compute pass with a target";
            for (int i = 0; i < 3; ++i)
                if (record.rect[i] < 1 || record.rect[i] > 65535) return "a compute pass's groups not 1 to 65535 each";
            if (record.rect[3] != 0) return "a compute pass's fourth group count not 0";
        } else {
            const bool wholeTarget = record.rect[0] == 0 && record.rect[1] == 0 && record.rect[2] == 0 && record.rect[3] == 0;
            if (!wholeTarget && (record.rect[0] < 0 || record.rect[1] < 0 || record.rect[2] <= record.rect[0] || record.rect[3] <= record.rect[1]))
                return "rectangle empty or negative";
        }
        for (uint32_t i = 0; i < record.inputCount; ++i) {
            if (NativeInputHasString(inputs[i].kind)) {
                // A file or another extension's volume, named by a string after the name.
                const uint32_t length = NativeStringLength(inputs[i].id);
                if (length == 0 || length > kNativeStringMaxBytes) return "a file's path or a shared volume's name empty or longer than 127 bytes";
                if ((inputs[i].id >> 8) & 0xFFFFFFu) return "an input named by a string with other bits than its length and size";
                if (inputs[i].kind == kNativeInputFile) {
                    if (inputs[i].id >> 32) return "a file input with a size";
                    if (inputs[i].sampler >= kNativeSamplerCount) return "unknown sampler (a file is sampled)";
                } else if (inputs[i].sampler == kNativeSamplerStorage) {
                    if (i >= kNativeStorageInputs) return "a volume by address past the sixth input";
                } else if (inputs[i].sampler >= kNativeSamplerCount) {
                    return "unknown sampler";
                }
                continue;
            }
            if (inputs[i].kind == kNativeInputVolume) {
                const NativeVolumeShape v = NativeVolumeOf(inputs[i].id);
                if (v.number == 0) return "a volume numbered 0";
                if (!NativeVolumeTexelBytes(v.format)) return "a volume of an unknown format";
                if (v.width == 0 || v.height == 0 || v.depth == 0) return "a volume of an empty size";
                if (inputs[i].sampler == kNativeSamplerStorage) {
                    if (i >= kNativeStorageInputs) return "a volume by address past the sixth input";
                } else if (inputs[i].sampler >= kNativeSamplerCount) {
                    return "unknown sampler";
                }
                // One volume both written and sampled by one pass would read what the pass writes: refused.
                for (uint32_t j = 0; j < i; ++j)
                    if (inputs[j].kind == kNativeInputVolume && NativeVolumeOf(inputs[j].id).number == v.number &&
                        ((inputs[j].sampler == kNativeSamplerStorage) != (inputs[i].sampler == kNativeSamplerStorage)))
                        return "a volume both by address and sampled in one pass";
                continue;
            }
            if (inputs[i].kind != kNativeInputGxTexture) return "unknown input kind";
            if (inputs[i].id == 0) return "input without a texture";
            if (inputs[i].sampler >= kNativeSamplerCount) return "unknown sampler";
        }
        return nullptr;
    }

    /// The body of a kChunkNativePass decoded into @p out; false with the reason in @p why (static text).
    inline bool DecodeNativePass(const uint8_t* body, size_t size, NativePassView& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size < sizeof(NativePassRecord)) {
            why = "chunk shorter than its record";
            return false;
        }
        std::memcpy(&out.record, body, sizeof(NativePassRecord));
        const NativePassRecord& r = out.record;
        if (r.abi != kNativePassAbi) {
            why = "unknown record version (abi)";
            return false;
        }
        if (r.inputCount > kNativePassMaxInputs || r.paramBytes > kNativePassMaxParamBytes || r.nameBytes > kNativePassMaxNameBytes) {
            why = r.inputCount > kNativePassMaxInputs ? "more than 8 inputs"
                  : r.paramBytes > kNativePassMaxParamBytes ? "parameters larger than 4096 bytes"
                                                            : "name empty or longer than 127 bytes";
            return false;
        }
        if (NativePassBodyBytes(r) > size) {
            why = "chunk shorter than its counts";
            return false;
        }
        size_t at = sizeof(NativePassRecord);
        if (r.inputCount) std::memcpy(out.inputs, body + at, static_cast<size_t>(r.inputCount) * sizeof(NativePassInput));
        // The strings after the name.
        if (NativePassBodyBytes(r) + NativePassStringBytes(r, out.inputs) != size) {
            why = NativePassBodyBytes(r) + NativePassStringBytes(r, out.inputs) > size ? "chunk shorter than its counts" : "chunk longer than its counts";
            return false;
        }
        at += static_cast<size_t>(r.inputCount) * sizeof(NativePassInput);
        out.params = r.paramBytes ? body + at : nullptr;
        at += r.paramBytes;
        out.name = std::string_view(reinterpret_cast<const char*>(body + at), r.nameBytes);
        at += r.nameBytes;
        if ((why = NativePassInvalid(r, out.inputs)) != nullptr) return false;
        if (!NativePassNameValid(out.name)) {
            why = "name not made of segments of a-z 0-9 . _ - split by '/' (none empty, '.' or '..')";
            return false;
        }
        for (uint32_t i = 0; i < r.inputCount; ++i) {
            if (!NativeInputHasString(out.inputs[i].kind)) continue;
            const uint32_t length = NativeStringLength(out.inputs[i].id);
            out.strings[i]        = std::string_view(reinterpret_cast<const char*>(body + at), length);
            at += length;
            if (out.inputs[i].kind == kNativeInputFile ? !NativePathValid(out.strings[i]) : !NativeSharedVolumeName(out.strings[i])) {
                why = out.inputs[i].kind == kNativeInputFile ? "a file's path not made of segments of a-z 0-9 . _ - split by '/'"
                                                             : "a shared volume's name not \"<extension>:<1 to 255>\"";
                return false;
            }
        }
        return true;
    }

    /// A kChunkNativePass into @p out (the terminal's writer). The caller has checked it (NativePassInvalid,
    /// NativePassNameValid): this only lays the bytes out.
    /// @p strings (null when none) holds input i's string at i, NativeStringLength(inputs[i].id) bytes each.
    inline void WriteNativePass(Writer& out, const NativePassRecord& record, const NativePassInput* inputs, const void* params,
                                std::string_view name, const std::string_view* strings = nullptr) {
        const size_t start = out.Begin(kChunkNativePass);
        out.PutRecord(record);
        if (record.inputCount) out.Put(inputs, static_cast<size_t>(record.inputCount) * sizeof(NativePassInput));
        if (record.paramBytes) out.Put(params, record.paramBytes);
        out.Put(name.data(), name.size());
        for (uint32_t i = 0; strings && i < record.inputCount; ++i)
            if (NativeInputHasString(inputs[i].kind)) out.Put(strings[i].data(), NativeStringLength(inputs[i].id));
        out.End(start);
    }

    // --- The world's frame block (kChunkNativeFrame) ------------------------------------------------------------------

    inline constexpr uint32_t kNativeFrameAbi = 1;

    /// NativeFrameRecord::event.
    enum NativeFrameEvent : uint32_t {
        /// CGWorldFrame::OnWorldRender 0x004F8EA0 begins (wxl-core's OnWorldRender event): the world's view and projection
        /// are on the device (CGWorldFrame::OnWorldUpdate's SetupWorldProjection), the world not drawn yet.
        kNativeFrameWorldBegin = 1,
        /// It has returned (OnWorldSceneEnd: the world, its liquids, particles and FFX's glow drawn, the names not yet).
        kNativeFrameWorldEnd   = 2,
    };

    /// NativeFrameRecord::flags.
    enum NativeFrameFlags : uint32_t {
        kNativeFrameWorld      = 1u << 0,  ///< view, projection and viewport are the world's (else: zeros, no world this frame)
        kNativeFrameKnownFlags = kNativeFrameWorld,
    };

    /// What the terminal knows of the world at its begin and end (both carry the same block, read at the begin).
    struct NativeFrameRecord {
        uint32_t abi;            ///< kNativeFrameAbi
        uint32_t event;          ///< NativeFrameEvent
        uint32_t clientFrame;    ///< CGxDevice's frame count (+0xF68)
        uint32_t flags;          ///< NativeFrameFlags
        double   seconds;        ///< the terminal's clock (QueryPerformanceCounter since it started), never wrapped
        /// The world's view, row-major (D3D's row vectors: p_view = p_world * view): the device's GxXform_View (CGxDevice
        /// xforms[10], the camera's turn alone: the client draws the world about the camera) with the eye's translation.
        float    view[16];
        float    projection[16]; ///< CGxDevice::m_projNative (+0xFC8): what the world's programs draw with
        float    viewport[6];    ///< the world's GX viewport: x_l, x_h, y_l, y_h (0..1 of the target, y from its bottom), z_l, z_h
        float    camera[3];      ///< the eye in the world, yards (CGCamera::m_position)
        float    deltaSeconds;   ///< seconds since the world's last begin (0 the first time)
    };
    static_assert(sizeof(NativeFrameRecord) == 192, "NativeFrameRecord is part of the stream's format");
    static_assert(offsetof(NativeFrameRecord, seconds) == 16 && offsetof(NativeFrameRecord, viewport) == 152);

    /// Why @p record cannot be a frame block the engine reads, or null.
    inline const char* NativeFrameInvalid(const NativeFrameRecord& record) {
        if (record.abi != kNativeFrameAbi) return "unknown frame block version (abi)";
        if (record.event != kNativeFrameWorldBegin && record.event != kNativeFrameWorldEnd) return "unknown frame block event";
        if (record.flags & ~static_cast<uint32_t>(kNativeFrameKnownFlags)) return "unknown frame block flags";
        if (!(record.seconds >= 0.0) || !(record.deltaSeconds >= 0.0f)) return "a frame block's clock negative or not a number";
        if (record.flags & kNativeFrameWorld) {
            const float* all[] = { record.view, record.projection };
            for (const float* m : all)
                for (int i = 0; i < 16; ++i)
                    if (!(m[i] == m[i]) || m[i] > 3.0e38f || m[i] < -3.0e38f) return "a frame block's matrix not finite";
            const float* v = record.viewport;
            if (!(v[0] >= 0.0f && v[1] > v[0] && v[1] <= 1.0f && v[2] >= 0.0f && v[3] > v[2] && v[3] <= 1.0f))
                return "a frame block's viewport empty or outside 0..1";
            if (!(v[4] >= 0.0f && v[5] > v[4] && v[5] <= 1.0f)) return "a frame block's depth range empty or outside 0..1";
        }
        return nullptr;
    }

    inline bool DecodeNativeFrame(const uint8_t* body, size_t size, NativeFrameRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(NativeFrameRecord)) {
            why = size < sizeof(NativeFrameRecord) ? "frame block shorter than its record" : "frame block longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return (why = NativeFrameInvalid(out)) == nullptr;
    }

    inline void WriteNativeFrame(Writer& out, const NativeFrameRecord& record) {
        const size_t start = out.Begin(kChunkNativeFrame);
        out.PutRecord(record);
        out.End(start);
    }

    /// The eye of a row-major view matrix (row vectors, an affine transform: p_view = p * view): -t * R^T.
    inline void NativeEyeOf(const float (&view)[16], float (&eye)[3]) {
        const float tx = view[12], ty = view[13], tz = view[14];
        for (int i = 0; i < 3; ++i) eye[i] = -(tx * view[i * 4 + 0] + ty * view[i * 4 + 1] + tz * view[i * 4 + 2]);
    }

    // --- Semantic scene tags, environment block, and shared point lights (wxl.gxnative v4) --------------------------------

    /// Semantic 8-bit stencil categories written on backbuffer draws (bits 0..5 = category, bit 6 = indoor).
    enum SceneTagCategory : uint32_t {
        kSceneTagSky         = 0u,
        kSceneTagTerrain     = 1u,
        kSceneTagWmo         = 2u,
        kSceneTagM2          = 3u,
        kSceneTagCharacters  = 4u,
        kSceneTagWater       = 5u,
        kSceneTagTransparent = 6u,
        kSceneTagIndoorBit   = 0x40u,
    };

    /// kChunkSceneTag ('STAG'): semantic 8-bit stencil tag for subsequent backbuffer draws.
    struct SceneTagRecord {
        uint32_t tag; ///< low 8 bits written to stencil (0..6 | 0x40 indoor)
    };
    static_assert(sizeof(SceneTagRecord) == 4, "SceneTagRecord is part of the stream's format");

    inline bool DecodeSceneTag(const uint8_t* body, size_t size, SceneTagRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(SceneTagRecord)) {
            why = size < sizeof(SceneTagRecord) ? "scene tag shorter than its record" : "scene tag longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return true;
    }

    inline void WriteSceneTag(Writer& out, uint32_t tag) {
        const SceneTagRecord rec{ tag & 0xFFu };
        const size_t         start = out.Begin(kChunkSceneTag);
        out.PutRecord(rec);
        out.End(start);
    }

    inline constexpr uint32_t kNativeEnvAbi = 1;

    /// NativeEnvRecord::flags (and NativeFrame::skybox.w).
    enum NativeEnvFlags : uint32_t {
        kNativeEnvValid           = 1u << 0,
        kNativeEnvFromRetailLight = 1u << 1,
        kNativeEnvHasOverrideSun  = 1u << 2,
        kNativeEnvIndoor          = 1u << 3,
        kNativeEnvKnownFlags      = kNativeEnvValid | kNativeEnvFromRetailLight | kNativeEnvHasOverrideSun | kNativeEnvIndoor,
    };

    /// kChunkNativeEnv ('NENV'): per-frame environment block (sun/moon/sky/fog/skybox), cross-arch POD.
    struct NativeEnvRecord {
        uint32_t abi;              ///< kNativeEnvAbi (1)
        uint32_t flags;            ///< NativeEnvFlags
        uint32_t reserved[2];      ///< 0
        float    sunDir[4];        ///< world-space unit vector towards sun; w = sunDir.z (elevation) or attenuation
        float    moonDir[4];       ///< world-space unit vector towards moon/secondary light; w = sunMoonPath
        float    sunColor[4];      ///< linear RGB, w = glow
        float    directColor[4];   ///< linear RGB, w = shadowOpacity
        float    ambientColor[4];  ///< linear RGB, w = cloudDensity
        float    skyTop[4];        ///< linear RGB, w = 0
        float    skyMiddle[4];     ///< linear RGB, w = 0
        float    skyBand1[4];      ///< linear RGB, w = 0
        float    skyBand2[4];      ///< linear RGB, w = 0
        float    skySmog[4];       ///< linear RGB, w = 0
        float    skyFog[4];        ///< linear RGB, w = 0
        float    fogColor[4];      ///< linear RGB, w = interiorFogBlend
        float    fogParams[4];     ///< fogStart, fogEnd, fogDensity, farClip
        float    weather[4];       ///< weatherIntensity, stormBlend, showSky, dayProgression
        uint32_t skybox[4];        ///< skyboxFdid, celestialSkyboxFdid, skyboxFlags, envFlags
    };
    static_assert(sizeof(NativeEnvRecord) == 256, "NativeEnvRecord is part of the stream's format");
    static_assert(offsetof(NativeEnvRecord, sunDir) == 16 && offsetof(NativeEnvRecord, skybox) == 240);

    inline const char* NativeEnvInvalid(const NativeEnvRecord& record) {
        if (record.abi != kNativeEnvAbi) return "unknown environment block version (abi)";
        if (record.flags & ~static_cast<uint32_t>(kNativeEnvKnownFlags)) return "unknown environment block flags";
        if (record.reserved[0] != 0 || record.reserved[1] != 0) return "environment block reserved words not 0";
        const float* rows[] = {
            record.sunDir, record.moonDir, record.sunColor, record.directColor, record.ambientColor,
            record.skyTop, record.skyMiddle, record.skyBand1, record.skyBand2, record.skySmog, record.skyFog,
            record.fogColor, record.fogParams, record.weather
        };
        for (const float* row : rows)
            for (int i = 0; i < 4; ++i)
                if (!(row[i] == row[i]) || row[i] > 3.0e38f || row[i] < -3.0e38f) return "environment block float not finite";
        return nullptr;
    }

    inline bool DecodeNativeEnv(const uint8_t* body, size_t size, NativeEnvRecord& out, const char*& why) {
        why = nullptr;
        out = {};
        if (size != sizeof(NativeEnvRecord)) {
            why = size < sizeof(NativeEnvRecord) ? "environment block shorter than its record" : "environment block longer than its record";
            return false;
        }
        std::memcpy(&out, body, sizeof out);
        return (why = NativeEnvInvalid(out)) == nullptr;
    }

    inline void WriteNativeEnv(Writer& out, const NativeEnvRecord& record) {
        const size_t start = out.Begin(kChunkNativeEnv);
        out.PutRecord(record);
        out.End(start);
    }

    inline constexpr uint32_t kNativeLightsAbi      = 1;
    inline constexpr uint32_t kNativeLightsMaxCount = 2048;

    /// kChunkNativeLights ('NLGT') header, followed by count * NativePointLight.
    struct NativeLightsHeader {
        uint32_t abi;         ///< kNativeLightsAbi (1)
        uint32_t count;       ///< 0..kNativeLightsMaxCount
        uint32_t reserved[2]; ///< 0
    };
    static_assert(sizeof(NativeLightsHeader) == 16, "NativeLightsHeader is part of the stream's format");

    /// Shared GPU point/spot light record (48 bytes, exact layout match with wxl::host::render::frame::GpuPointLight).
    struct NativePointLight {
        float    position[3]; ///< world-space position (yards)
        float    radius;      ///< influence radius (yards; <= 0 disables)
        float    color[3];    ///< linear RGB
        float    intensity;   ///< luminous intensity multiplier
        uint32_t flags;       ///< light type and behavior flags
        uint32_t pad[3];      ///< reserved / spot cone parameters
    };
    static_assert(sizeof(NativePointLight) == 48, "NativePointLight is part of the stream's format");

    inline bool DecodeNativeLights(const uint8_t* body, size_t size, const NativePointLight*& lights, uint32_t& count, const char*& why) {
        why    = nullptr;
        lights = nullptr;
        count  = 0;
        if (size < sizeof(NativeLightsHeader)) {
            why = "lights chunk shorter than its header";
            return false;
        }
        NativeLightsHeader hdr = {};
        std::memcpy(&hdr, body, sizeof hdr);
        if (hdr.abi != kNativeLightsAbi) {
            why = "unknown lights chunk version (abi)";
            return false;
        }
        if (hdr.reserved[0] != 0 || hdr.reserved[1] != 0) {
            why = "lights chunk reserved words not 0";
            return false;
        }
        if (hdr.count > kNativeLightsMaxCount) {
            why = "lights chunk exceeds maximum count";
            return false;
        }
        const size_t expected = sizeof(NativeLightsHeader) + static_cast<size_t>(hdr.count) * sizeof(NativePointLight);
        if (size != expected) {
            why = size < expected ? "lights chunk shorter than its count" : "lights chunk longer than its count";
            return false;
        }
        count  = hdr.count;
        lights = count ? reinterpret_cast<const NativePointLight*>(body + sizeof(NativeLightsHeader)) : nullptr;
        return true;
    }

    inline void WriteNativeLights(Writer& out, const NativePointLight* lights, uint32_t count) {
        NativeLightsHeader hdr = {};
        hdr.abi                = kNativeLightsAbi;
        hdr.count              = count;
        const size_t start     = out.Begin(kChunkNativeLights);
        out.PutRecord(hdr);
        if (count && lights) out.Put(lights, static_cast<size_t>(count) * sizeof(NativePointLight));
        out.End(start);
    }

} // namespace wxl::host::capture
