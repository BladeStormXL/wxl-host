// Capture format (version 2) of a GX frame.
// Little-endian: FileHeader followed by chunks (ChunkHeader + body + padding to 4 bytes).

#pragma once

#include <cstddef>
#include <cstdint>

namespace wxl::host::capture {

    /// "MSCP" in the first four bytes.
    inline constexpr uint32_t kMagic = 0x5043534Du;
    inline constexpr uint32_t kVersion = 2;

    inline constexpr uint32_t kRenderStates = 86;
    inline constexpr uint32_t kXforms = 11;
    inline constexpr uint32_t kTexGens = 8;
    inline constexpr uint32_t kClipPlanes = 6;
    inline constexpr uint32_t kLights = 4;
    inline constexpr uint32_t kVertexAttribs = 14;
    inline constexpr uint32_t kRegisterRows = 256;

    /// States whose value is an object (written to RenderState::object).
    inline constexpr uint32_t kFirstTextureState = 21;
    inline constexpr uint32_t kLastTextureState = 36;
    inline constexpr uint32_t kVertexShaderState = 77;
    inline constexpr uint32_t kPixelShaderState = 78;

    constexpr bool IsObjectState(uint32_t state) {
        return (state >= kFirstTextureState && state <= kLastTextureState) || state == kVertexShaderState || state == kPixelShaderState;
    }

    struct FileHeader {
        uint32_t magic;         ///< kMagic
        uint32_t version;       ///< kVersion
        uint32_t headerSize;    ///< sizeof(FileHeader): start of the chunks
        uint32_t api;           ///< the writer's EGxApi (1: D3D9)
        uint32_t width;         ///< back buffer width
        uint32_t height;        ///< back buffer height
        uint32_t engineFrame;   ///< CGxDevice::m_frameCount at the start of the frame
        uint32_t sessionFrame;  ///< index in the session (0..)
        uint32_t sessionFrames; ///< total requested for the session
        uint32_t mirror;        ///< 1: dynamic/stream pools mirrored since launch
        uint32_t reserved[2];
    };
    static_assert(sizeof(FileHeader) == 48, "FileHeader is part of the binary format");

    struct ChunkHeader {
        uint32_t id;   ///< a ChunkId
        uint32_t size; ///< body bytes before the padding
    };
    static_assert(sizeof(ChunkHeader) == 8, "ChunkHeader is part of the binary format");

    constexpr uint32_t FourCc(char a, char b, char c, char d) {
        return static_cast<uint32_t>(static_cast<uint8_t>(a)) | (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
               (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
    }

    enum ChunkId : uint32_t {
        kChunkState        = FourCc('S', 'T', 'A', 'T'),
        kChunkRenderStates = FourCc('R', 'S', 'T', 'S'),
        kChunkRegisters    = FourCc('R', 'E', 'G', 'S'),
        kChunkConstants    = FourCc('C', 'O', 'N', 'S'),
        kChunkGamma        = FourCc('G', 'A', 'M', 'A'),
        kChunkShader       = FourCc('S', 'H', 'D', 'R'),
        kChunkTexture      = FourCc('T', 'E', 'X', ' '),
        kChunkPool         = FourCc('P', 'O', 'O', 'L'),
        kChunkBuffer       = FourCc('B', 'U', 'F', ' '),
        kChunkData         = FourCc('D', 'A', 'T', 'A'),
        kChunkClear        = FourCc('C', 'L', 'R', ' '),
        kChunkDraw         = FourCc('D', 'R', 'A', 'W'),
        kChunkTarget       = FourCc('R', 'T', 'G', 'T'),
        kChunkCopy         = FourCc('C', 'O', 'P', 'Y'),
        kChunkStretch      = FourCc('S', 'T', 'R', 'C'),
        kChunkShot         = FourCc('S', 'H', 'O', 'T'),
        kChunkEnd          = FourCc('E', 'N', 'D', ' '),
        kChunkMirrorFrame  = FourCc('M', 'F', 'R', 'M'), ///< live mirror / switch: { uint32_t frame, w, h, slot; uint64_t qpc; }
        kChunkDestroyPool  = FourCc('D', 'P', 'O', 'L'), ///< live mirror: uint64_t poolId
        kChunkDestroyTex   = FourCc('D', 'T', 'E', 'X'), ///< live mirror: uint64_t texId
        /// Live: bytes the client wrote into a pool, of which only those that differ from what the host
        /// holds at that place: DataRecord (the whole range written, known 1), uint32_t runs, then each run
        /// { uint32_t offset in the range, uint32_t length, its bytes } unpadded. The host applies the runs to its copy
        /// of the pool, then takes the whole range as written (a DATA chunk of the range).
        kChunkDataPatch    = FourCc('D', 'P', 'A', 'T'),
        /// A native pass (a program of the host's own, by name) at this point of the stream: NativePass.hpp.
        kChunkNativePass   = FourCc('N', 'P', 'A', 'S'),
        /// The world's frame block (its view, projection, depth range and viewport, the clock), written at the
        /// world's begin and end: NativePass.hpp NativeFrameRecord.
        kChunkNativeFrame  = FourCc('N', 'F', 'R', 'M'),
        /// Semantic 8-bit stencil tag for subsequent backbuffer draws (NativePass.hpp SceneTagRecord).
        kChunkSceneTag     = FourCc('S', 'T', 'A', 'G'),
        /// Per-frame environment block (sun/moon/sky/fog/skybox, NativePass.hpp NativeEnvRecord).
        kChunkNativeEnv    = FourCc('N', 'E', 'N', 'V'),
        /// Per-frame shared point/spot light list (NativePass.hpp NativeLightsHeader + NativePointLight[]).
        kChunkNativeLights = FourCc('N', 'L', 'G', 'T'),
        /// Native Vulkan static M2 model registration (paths only, zero mesh/BLP bytes: NativeM2.hpp).
        kChunkNativeM2Model     = FourCc('M', '2', 'M', 'D'),
        /// Delta-only static M2 doodad instance upserts (64-byte POD records: NativeM2.hpp).
        kChunkNativeM2Instances = FourCc('M', '2', 'I', 'N'),
        /// Per-frame visible static M2 instance bitset emitted at CM2Scene::Draw(0) exit (NativeM2.hpp).
        kChunkNativeM2Draw      = FourCc('M', '2', 'D', 'R'),
        /// 0-byte reset chunk emitted on WorldLeave to clear active native M2 instances (NativeM2.hpp).
        kChunkNativeM2Clear     = FourCc('M', '2', 'C', 'L'),
        /// Delta-only per-slot 256-bit submesh visibility mask updates for native M2 instances (NativeM2.hpp).
        kChunkNativeM2SubmeshVis = FourCc('M', '2', 'S', 'V'),
        /// Delta-only per-slot live sequence and cross-fade state updates for native M2 instances (NativeM2.hpp).
        kChunkNativeM2Anim       = FourCc('M', '2', 'A', 'N'),
        /// Delta-only per-slot replaceable texture overrides (GX texture ID or BLP path) for native M2 instances.
        kChunkNativeM2TexOverrides  = FourCc('M', '2', 'T', 'X'),
        /// Delta-only per-slot split-body upper animation tracks and Follow-parent bindings for native M2 instances.
        kChunkNativeM2SplitAnim     = FourCc('M', '2', 'S', 'B'),
        /// Delta-only per-slot procedural bone transform overrides (FaceBones and look-at) for native M2 instances.
        kChunkNativeM2BoneOverrides = FourCc('M', '2', 'B', 'O'),
        /// Delta-only per-slot diffuse and emissive model color tint updates for native M2 instances.
        kChunkNativeM2ModelTint     = FourCc('M', '2', 'M', 'T'),
    };

    struct Matrix {
        float m[16]; ///< row-major (C44Matrix)
    };

    struct Light {
        float    dir[4];
        float    ambient[3];
        float    diffuse[3];
        float    specular[3];
        float    attenuation[3]; ///< constant, linear, quadratic
        uint32_t enable;
        uint32_t flags;
    };
    static_assert(sizeof(Light) == 72, "Light is part of the binary format");

    struct VertexAttrib {
        uint32_t attrib; ///< EGxVertexAttrib
        uint32_t type;
        uint32_t offset;
        uint32_t bufSize;
        uint64_t buffer; ///< CGxBuf id, 0 if unused
    };
    static_assert(sizeof(VertexAttrib) == 24, "VertexAttrib is part of the binary format");

    struct DeviceState {
        float        viewport[6];   ///< x_l, x_h, y_l, y_h, z_l, z_h
        float        scissor[4];    ///< minY, minX, maxY, maxX
        float        window[4];     ///< m_curWindowRect (minY, minX, maxY, maxX)
        Matrix       projection;
        Matrix       projNative;
        Matrix       xforms[kXforms];
        Matrix       texGen[kTexGens];
        uint32_t     clipPlaneMask;
        float        clipPlanes[kClipPlanes][4]; ///< n.x, n.y, n.z, d
        Light        lights[kLights];
        uint32_t     appMasterEnables;
        uint32_t     hwMasterEnables;
        uint32_t     reserved0;
        VertexAttrib attribs[kVertexAttribs];
        uint32_t     primVertexMask;
        uint32_t     primVertexFormat;
        uint32_t     primVertexSize;
        uint32_t     multisample;
        uint64_t     primVertexBuf;
        uint64_t     primIndexBuf;
        uint64_t     targetTexture[2]; ///< color, depth (0: back buffer)
        uint32_t     targetPlane[2];
    };
    static_assert(sizeof(DeviceState) == 2192, "DeviceState is part of the binary format");
    static_assert(offsetof(DeviceState, attribs) % 8 == 0, "DeviceState without implicit padding");

    struct RenderState {
        uint32_t words[3];
        uint32_t stackDepth;
        uint64_t object;
    };
    static_assert(sizeof(RenderState) == 24, "RenderState is part of the binary format");

    struct RegisterFile {
        float   rows[kRegisterRows][4];
        uint8_t known[kRegisterRows];
    };
    static_assert(sizeof(RegisterFile) == kRegisterRows * 17, "RegisterFile is part of the binary format");

    struct ShaderRecord {
        uint64_t id;
        int32_t  target; ///< 0 : vertex, 5 : pixel (EGxShTarget)
        uint32_t header[3];
        uint32_t nameLength;
        uint32_t codeSize;
    };
    static_assert(sizeof(ShaderRecord) == 32, "ShaderRecord is part of the binary format");

    struct TextureRecord {
        uint64_t id;
        uint32_t target; ///< EGxTexTarget
        uint32_t width;
        uint32_t height;
        uint32_t depth;
        uint32_t format;     ///< EGxTexFormat
        uint32_t dataFormat; ///< EGxTexFormat
        uint32_t flags;      ///< CGxTexFlags
        uint32_t levels;
        uint32_t unreadable;
        uint32_t reserved;
    };
    static_assert(sizeof(TextureRecord) == 48, "TextureRecord is part of the binary format");

    struct TextureLevel {
        uint32_t face;
        uint32_t mip;
        uint32_t width;
        uint32_t height;
        uint32_t pitch;
        uint32_t format;
        uint32_t size;
        uint32_t reserved;
    };
    static_assert(sizeof(TextureLevel) == 32, "TextureLevel is part of the binary format");

    struct PoolRecord {
        uint64_t id;
        uint32_t target; ///< 0 : vertex, 1 : index16, 2 : index32
        uint32_t usage;  ///< 0 : static, 1 : dynamic, 2 : stream
        uint32_t size;
        uint32_t hint;
    };
    static_assert(sizeof(PoolRecord) == 24, "PoolRecord is part of the binary format");

    struct BufferRecord {
        uint64_t id;
        uint64_t pool;
        uint32_t itemSize;
        uint32_t itemCount;
        uint32_t size;
        uint32_t index; ///< byte offset in the pool
    };
    static_assert(sizeof(BufferRecord) == 32, "BufferRecord is part of the binary format");

    struct DataRecord {
        uint64_t pool;
        uint32_t offset;
        uint32_t size;
        uint32_t known;  ///< 1: the bytes follow
        uint32_t source; ///< DataSource
    };
    static_assert(sizeof(DataRecord) == 24, "DataRecord is part of the binary format");

    enum DataSource : uint32_t {
        kDataWritten  = 0,
        kDataReadBack = 1,
        kDataMirror   = 2,
        kDataUnknown  = 3,
    };

    struct DrawRecord {
        uint32_t primType; ///< EGxPrim (0..5)
        uint32_t start;
        uint32_t count;
        uint32_t minIndex;
        uint32_t maxIndex;
        int32_t  batches;
    };
    static_assert(sizeof(DrawRecord) == 24, "DrawRecord is part of the binary format");

    struct EndRecord {
        uint32_t draws;
        uint32_t clears;
        uint32_t shaders;
        uint32_t textures;
        uint64_t bytesWritten;
        uint64_t bytesKnown;
        uint64_t bytesUnknown;
        uint32_t registersUnknown[2];
    };
    static_assert(sizeof(EndRecord) == 48, "EndRecord is part of the binary format");

} // namespace wxl::host::capture
