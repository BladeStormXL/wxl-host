/// Cross-architecture (x86/x64) POD types, enums, and matrix packers for the native Vulkan M2 capture stream.
///
/// Zero vertex, index, or BLP texel bytes cross the x86-to-x64 ring:
///   - kChunkNativeM2Model        ('M2MD'): model registration sent once per unique modelKey.
///   - kChunkNativeM2Instances    ('M2IN'): delta-only batch of 64-byte POD instance upserts.
///   - kChunkNativeM2Draw         ('M2DR'): per-pass draw header and uint64_t visibility bitset.
///   - kChunkNativeM2Clear        ('M2CL'): 0-byte chunk emitted on scene reset to clear active slots.
///   - kChunkNativeM2SubmeshVis   ('M2SV'): per-slot 256-bit submesh visibility masks.
///   - kChunkNativeM2Anim         ('M2AN'): per-slot primary/secondary sequence clock and blend state.
///   - kChunkNativeM2TexOverrides ('M2TX'): per-slot replaceable texture overrides.
///   - kChunkNativeM2SplitAnim    ('M2SB'): per-slot upper-body animation track and Follow-parent link.
///   - kChunkNativeM2BoneOverrides('M2BO'): per-slot procedural bone transform overrides.
///   - kChunkNativeM2ModelTint    ('M2MT'): per-slot diffuse and emissive color tints.
///
/// Transform convention (WoW row-vector affine C44Matrix: p_world = p_local * M):
///   worldRow0 = { m[0], m[4], m[8],  m[12] }
///   worldRow1 = { m[1], m[5], m[9],  m[13] }
///   worldRow2 = { m[2], m[6], m[10], m[14] }

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wxl::host::capture {

    inline constexpr uint32_t kNativeM2Abi                     = 2u;
    inline constexpr uint32_t kNativeM2MaxSkins                = 8u;
    inline constexpr uint32_t kNativeM2MaxTextures             = 64u;
    inline constexpr uint32_t kNativeM2MaxPathBytes            = 512u;
    inline constexpr uint32_t kNativeM2MaxInstancesPerChunk    = 16384u;
    inline constexpr uint32_t kNativeM2MaxSubmeshVisPerChunk   = 16384u;
    inline constexpr uint32_t kNativeM2MaxAnimPerChunk         = 16384u;
    inline constexpr uint32_t kNativeM2MaxTexOverridesPerChunk = 16384u;
    inline constexpr uint32_t kNativeM2MaxSplitAnimPerChunk    = 16384u;
    inline constexpr uint32_t kNativeM2MaxBoneOverridesPerSlot = 256u;
    inline constexpr uint32_t kNativeM2MaxModelTintPerChunk    = 16384u;
    inline constexpr uint32_t kNativeM2MaxDrawWords            = 4096u; ///< up to 262,144 slots

    /// Kind of a per-slot replaceable texture override entry in kChunkNativeM2TexOverrides ('M2TX').
    enum NativeM2TexOverrideKind : uint8_t {
        kNativeM2TexOverrideClear   = 0u, ///< clears all texture overrides for slotId
        kNativeM2TexOverrideGxTexId = 1u, ///< binds a live host GX texture ID at texIndex
        kNativeM2TexOverrideBlpPath = 2u, ///< binds an async file-backed BLP path at texIndex
    };

    /// Flags for NativeM2SplitAnimRecord::flags.
    enum NativeM2SplitAnimFlags : uint8_t {
        kNativeM2SplitHasUpper      = 1u << 0, ///< upper-body secondary sequence track is active on upperBoneMask
        kNativeM2SplitUpperHasBlend = 1u << 1, ///< upper-body track cross-fades toward upperPrevSeqIndex
        kNativeM2SplitFollowParent  = 1u << 2, ///< skeleton follows parentSlotId via bone-name CRC matching
        kNativeM2SplitClear         = 1u << 3, ///< clears split-body and Follow-parent state for slotId
        kNativeM2SplitKnownFlags    = kNativeM2SplitHasUpper | kNativeM2SplitUpperHasBlend |
                                      kNativeM2SplitFollowParent | kNativeM2SplitClear,
    };

    /// Flags for NativeM2BoneOverrideEntry::flags.
    enum NativeM2BoneOverrideFlags : uint16_t {
        kNativeM2BoneOverrideReplace    = 1u << 0, ///< replaces the final model-space bone matrix instead of composing
        kNativeM2BoneOverrideKnownFlags = kNativeM2BoneOverrideReplace,
    };

    /// Flags for NativeM2ModelTintRecord::flags.
    enum NativeM2ModelTintFlags : uint32_t {
        kNativeM2TintClear      = 1u << 0, ///< restores neutral diffuse (1,1,1) and emissive (0,0,0) tint for slotId
        kNativeM2TintKnownFlags = kNativeM2TintClear,
    };

    /// Flags for NativeM2SubmeshVisRecord::flags.
    enum NativeM2SubmeshVisFlags : uint8_t {
        kNativeM2SubmeshVisAllVisible = 1u << 0, ///< clears custom visibility mask back to the all-visible fast path
        kNativeM2SubmeshVisKnownFlags = kNativeM2SubmeshVisAllVisible,
    };

    /// Flags for NativeM2AnimRecord::flags.
    enum NativeM2AnimFlags : uint8_t {
        kNativeM2AnimUseCustomTime = 1u << 0, ///< timeMs holds the live per-instance sequence clock (ms)
        kNativeM2AnimLoopSequence  = 1u << 1, ///< wraps timeMs by sequence duration on evaluation
        kNativeM2AnimHasBlend      = 1u << 2, ///< cross-fades toward prevSeqIndex/prevTimeMs using blendWeight
        kNativeM2AnimClear         = 1u << 3, ///< removes the explicit animation override for this slot
        kNativeM2AnimSteadyRate    = 1u << 4, ///< advances timeMs linearly at 1x scene clock on the host
        kNativeM2AnimKnownFlags    = kNativeM2AnimUseCustomTime | kNativeM2AnimLoopSequence |
                                     kNativeM2AnimHasBlend | kNativeM2AnimClear | kNativeM2AnimSteadyRate,
    };

    /// Flags for NativeM2InstanceRecord::flags.
    enum NativeM2InstanceFlags : uint8_t {
        kNativeM2InstIndoor          = 1u << 0, ///< instance belongs to an indoor lighting zone
        kNativeM2InstActive          = 1u << 1, ///< 1 = upsert/active, 0 = deactivate/remove slot
        kNativeM2InstHasDiffuseScale = 1u << 2, ///< diffuseScale holds baked terrain shadow scale (0..255)
        kNativeM2InstHasFadeAlpha    = 1u << 3, ///< fadeAlpha holds combined camera/distance fade alpha (0..255)
    };

    /// Flags for NativeM2DrawHeader::flags.
    enum NativeM2DrawFlags : uint32_t {
        kNativeM2DrawIndoor          = 1u << 0, ///< indoor lighting pass (stamps indoor bit into stencil)
        kNativeM2DrawHasLighting     = 1u << 1, ///< sunDir/sunDiffuse/sunAmbient captured live from CM2Lighting
        kNativeM2DrawViewSpaceSun    = 1u << 2, ///< sunDir is in view space pointing FROM light TO surface
        kNativeM2DrawHasFog          = 1u << 3, ///< fogColor/Start/End/Density captured from CM2Lighting
        kNativeM2DrawHasAnimTime     = 1u << 4, ///< animTimeMs carries live CM2Scene::m_time animation clock
        kNativeM2DrawDebugTintViolet = 1u << 5, ///< violet native-coverage diagnostic tint
        kNativeM2DrawDebugTintMode   = 1u << 6, ///< LOD/animated diagnostic tint mode
        kNativeM2DrawTransparent     = 1u << 7, ///< sorted transparent pass (blendMode 2..6) at CM2Scene::Draw(1) exit
        kNativeM2DrawKnownFlags      = kNativeM2DrawIndoor | kNativeM2DrawHasLighting |
                                       kNativeM2DrawViewSpaceSun | kNativeM2DrawHasFog |
                                       kNativeM2DrawHasAnimTime | kNativeM2DrawDebugTintViolet |
                                       kNativeM2DrawDebugTintMode | kNativeM2DrawTransparent,
    };

    /// Header of kChunkNativeM2Model ('M2MD'), followed by length-prefixed UTF-8 m2Path, skinPaths, and texturePaths.
    struct NativeM2ModelHeader {
        uint32_t abi;          ///< kNativeM2Abi
        uint32_t flags;        ///< reserved (0)
        uint64_t modelKey;     ///< deterministic 64-bit model key
        uint16_t m2PathLen;    ///< byte length of m2Path (no terminating NUL)
        uint16_t skinCount;    ///< 0..kNativeM2MaxSkins
        uint16_t textureCount; ///< 0..kNativeM2MaxTextures
        uint16_t reserved;     ///< 0
    };
    static_assert(sizeof(NativeM2ModelHeader) == 24, "NativeM2ModelHeader is part of the binary stream format");
    static_assert(offsetof(NativeM2ModelHeader, modelKey) == 8);

    /// Decoded view of kChunkNativeM2Model whose string_views reference the chunk payload for one callback.
    struct NativeM2ModelView {
        NativeM2ModelHeader header = {};
        std::string_view    m2Path;
        std::string_view    skinPaths[kNativeM2MaxSkins];
        std::string_view    texturePaths[kNativeM2MaxTextures];
    };

    /// Header of kChunkNativeM2Instances ('M2IN'), followed immediately by count * NativeM2InstanceRecord.
    struct NativeM2InstancesHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxInstancesPerChunk
    };
    static_assert(sizeof(NativeM2InstancesHeader) == 8, "NativeM2InstancesHeader is part of the binary stream format");

    /// Compact 64-byte POD static/animated M2 instance upsert.
    struct NativeM2InstanceRecord {
        uint32_t slotId;       ///< dense slot index 0..kMaxSlots-1
        uint8_t  lodLevel;     ///< 0 = base skin profile
        uint8_t  flags;        ///< NativeM2InstanceFlags
        uint8_t  diffuseScale; ///< baked terrain shadow multiplier (0..255 -> 0.0..1.0)
        uint8_t  fadeAlpha;    ///< combined camera/distance fade alpha (0..255 -> 0.0..1.0)
        uint64_t modelKey;     ///< model key previously registered via M2MD
        float    worldRow0[4]; ///< transposed affine row 0: { m[0], m[4], m[8],  m[12] }
        float    worldRow1[4]; ///< transposed affine row 1: { m[1], m[5], m[9],  m[13] }
        float    worldRow2[4]; ///< transposed affine row 2: { m[2], m[6], m[10], m[14] }
    };
    static_assert(sizeof(NativeM2InstanceRecord) == 64, "NativeM2InstanceRecord must be exactly 64 bytes");
    static_assert(offsetof(NativeM2InstanceRecord, fadeAlpha) == 7);
    static_assert(offsetof(NativeM2InstanceRecord, modelKey) == 8);
    static_assert(offsetof(NativeM2InstanceRecord, worldRow0) == 16);
    static_assert(offsetof(NativeM2InstanceRecord, worldRow1) == 32);
    static_assert(offsetof(NativeM2InstanceRecord, worldRow2) == 48);

    /// Header of kChunkNativeM2Draw ('M2DR'), followed immediately by uint64_t visibleBits[wordCount].
    /// Carries the live CM2Lighting snapshot from CM2Scene::Draw (80 bytes once per draw pass).
    struct NativeM2DrawHeader {
        uint32_t abi;           ///< kNativeM2Abi
        uint32_t flags;         ///< NativeM2DrawFlags
        uint32_t wordCount;     ///< 0..kNativeM2MaxDrawWords
        uint32_t animTimeMs;    ///< CM2Scene::m_time (ms) when kNativeM2DrawHasAnimTime is set; 0 otherwise
        float    sunDir[3];     ///< CM2Lighting::m_sunDir (view space FROM light TO surface when ViewSpaceSun)
        float    fogStart;      ///< CM2Lighting::m_fogStart
        float    sunDiffuse[3]; ///< sRGB CM2Lighting::m_sunDiffuse (clamped [0, 1])
        float    fogEnd;        ///< CM2Lighting::m_fogEnd
        float    sunAmbient[3]; ///< sRGB CM2Lighting::m_sunAmbient
        float    fogDensity;    ///< CM2Lighting::m_fogDensity (power exponent, typically 1.0)
        float    fogColor[3];   ///< sRGB CM2Lighting::m_fogColor
        float    fogPad;        ///< 0.0f
    };
    static_assert(sizeof(NativeM2DrawHeader) == 80, "NativeM2DrawHeader is part of the binary stream format");

    /// Header of kChunkNativeM2SubmeshVis ('M2SV'), followed by count * NativeM2SubmeshVisRecord.
    struct NativeM2SubmeshVisHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxSubmeshVisPerChunk
    };
    static_assert(sizeof(NativeM2SubmeshVisHeader) == 8, "NativeM2SubmeshVisHeader is part of the binary stream format");

    /// Compact 40-byte POD per-slot 256-bit submesh visibility mask upsert.
    struct NativeM2SubmeshVisRecord {
        uint32_t slotId;      ///< dense slot index 0..kMaxSlots-1
        uint8_t  flags;       ///< NativeM2SubmeshVisFlags
        uint8_t  reserved[3]; ///< 0
        uint64_t mask[4];     ///< visibility bits for submesh indices 0..255 (1 = visible)
    };
    static_assert(sizeof(NativeM2SubmeshVisRecord) == 40, "NativeM2SubmeshVisRecord must be exactly 40 bytes");
    static_assert(offsetof(NativeM2SubmeshVisRecord, mask) == 8);

    /// Header of kChunkNativeM2Anim ('M2AN'), followed by count * NativeM2AnimRecord.
    struct NativeM2AnimHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxAnimPerChunk
    };
    static_assert(sizeof(NativeM2AnimHeader) == 8, "NativeM2AnimHeader is part of the binary stream format");

    /// Compact 24-byte POD per-slot live sequence and cross-fade state upsert.
    struct NativeM2AnimRecord {
        uint32_t slotId;       ///< dense slot index 0..kMaxSlots-1
        uint16_t seqIndex;     ///< active primary sequence index
        uint16_t prevSeqIndex; ///< secondary cross-fade sequence index
        uint32_t timeMs;       ///< active primary sequence timestamp (ms)
        uint32_t prevTimeMs;   ///< secondary sequence timestamp (ms)
        float    blendWeight;  ///< linear cross-fade weight [0, 1] (0 = primary, 1 = secondary)
        uint8_t  flags;        ///< NativeM2AnimFlags
        uint8_t  reserved[3];  ///< 0
    };
    static_assert(sizeof(NativeM2AnimRecord) == 24, "NativeM2AnimRecord must be exactly 24 bytes");
    static_assert(offsetof(NativeM2AnimRecord, seqIndex) == 4);
    static_assert(offsetof(NativeM2AnimRecord, prevSeqIndex) == 6);
    static_assert(offsetof(NativeM2AnimRecord, timeMs) == 8);
    static_assert(offsetof(NativeM2AnimRecord, prevTimeMs) == 12);
    static_assert(offsetof(NativeM2AnimRecord, blendWeight) == 16);
    static_assert(offsetof(NativeM2AnimRecord, flags) == 20);

    /// Header of kChunkNativeM2TexOverrides ('M2TX'), followed by count variable-length entries.
    struct NativeM2TexOverridesHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxTexOverridesPerChunk
    };
    static_assert(sizeof(NativeM2TexOverridesHeader) == 8, "NativeM2TexOverridesHeader is part of the binary stream format");

    /// Fixed 24-byte header for one replaceable texture override entry in M2TX.
    /// When kind == kNativeM2TexOverrideBlpPath, pathLen UTF-8 bytes follow immediately (unpadded).
    struct NativeM2TexOverrideEntryHeader {
        uint32_t slotId;   ///< dense slot index 0..kMaxSlots-1
        uint16_t texIndex; ///< index into M2ModelData::textures (0..kNativeM2MaxTextures-1)
        uint8_t  kind;     ///< NativeM2TexOverrideKind
        uint8_t  reserved; ///< 0
        uint64_t gxTexId;  ///< live host GX texture ID when kind == kNativeM2TexOverrideGxTexId
        uint16_t pathLen;  ///< byte length of UTF-8 BLP path when kind == kNativeM2TexOverrideBlpPath
        uint16_t pad[3];   ///< 0
    };
    static_assert(sizeof(NativeM2TexOverrideEntryHeader) == 24, "NativeM2TexOverrideEntryHeader must be exactly 24 bytes");
    static_assert(offsetof(NativeM2TexOverrideEntryHeader, texIndex) == 4);
    static_assert(offsetof(NativeM2TexOverrideEntryHeader, kind) == 6);
    static_assert(offsetof(NativeM2TexOverrideEntryHeader, gxTexId) == 8);
    static_assert(offsetof(NativeM2TexOverrideEntryHeader, pathLen) == 16);

    /// Decoded non-owning view of one replaceable texture override entry (valid for one callback).
    struct NativeM2TexOverrideView {
        uint32_t         slotId   = 0u;
        uint16_t         texIndex = 0u;
        uint8_t          kind     = kNativeM2TexOverrideClear;
        uint64_t         gxTexId  = 0u;
        std::string_view blpPath;
    };

    /// Header of kChunkNativeM2SplitAnim ('M2SB'), followed by count * NativeM2SplitAnimRecord.
    struct NativeM2SplitAnimHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxSplitAnimPerChunk
    };
    static_assert(sizeof(NativeM2SplitAnimHeader) == 8, "NativeM2SplitAnimHeader is part of the binary stream format");

    /// Compact 64-byte POD per-slot split-body upper animation track and Follow-parent binding.
    struct NativeM2SplitAnimRecord {
        uint32_t slotId;            ///< dense slot index 0..kMaxSlots-1
        uint32_t followParentSlot;  ///< parent slot index when kNativeM2SplitFollowParent is set
        uint16_t upperSeqIndex;     ///< upper-body active sequence index
        uint16_t upperPrevSeqIndex; ///< upper-body secondary cross-fade sequence index
        uint32_t upperTimeMs;       ///< upper-body active sequence timestamp (ms)
        uint32_t upperPrevTimeMs;   ///< upper-body secondary sequence timestamp (ms)
        float    upperBlendWeight;  ///< linear cross-fade weight [0, 1] for upper-body track
        uint8_t  flags;             ///< NativeM2SplitAnimFlags
        uint8_t  reserved[3];       ///< 0
        uint64_t upperBoneMask[4];  ///< 256-bit mask: bit i set selects upper-body track for bone i
    };
    static_assert(sizeof(NativeM2SplitAnimRecord) == 64, "NativeM2SplitAnimRecord must be exactly 64 bytes");
    static_assert(offsetof(NativeM2SplitAnimRecord, followParentSlot) == 4);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperSeqIndex) == 8);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperPrevSeqIndex) == 10);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperTimeMs) == 12);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperPrevTimeMs) == 16);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperBlendWeight) == 20);
    static_assert(offsetof(NativeM2SplitAnimRecord, flags) == 24);
    static_assert(offsetof(NativeM2SplitAnimRecord, upperBoneMask) == 32);

    /// Header of kChunkNativeM2BoneOverrides ('M2BO'), followed by count * NativeM2BoneOverrideEntry.
    /// Sending count == 0 clears all procedural bone overrides for slotId.
    struct NativeM2BoneOverridesHeader {
        uint32_t abi;      ///< kNativeM2Abi
        uint32_t slotId;   ///< dense slot index 0..kMaxSlots-1
        uint16_t count;    ///< 0..kNativeM2MaxBoneOverridesPerSlot (0 clears overrides for slotId)
        uint16_t reserved; ///< 0
    };
    static_assert(sizeof(NativeM2BoneOverridesHeader) == 12, "NativeM2BoneOverridesHeader must be exactly 12 bytes");

    /// Compact 52-byte POD procedural bone transform entry (transposed 3x4 affine rows).
    struct NativeM2BoneOverrideEntry {
        uint16_t boneIndex; ///< skeleton bone index
        uint16_t flags;     ///< NativeM2BoneOverrideFlags
        float    row0[4];   ///< transposed affine row 0: { m[0], m[4], m[8],  m[12] }
        float    row1[4];   ///< transposed affine row 1: { m[1], m[5], m[9],  m[13] }
        float    row2[4];   ///< transposed affine row 2: { m[2], m[6], m[10], m[14] }
    };
    static_assert(sizeof(NativeM2BoneOverrideEntry) == 52, "NativeM2BoneOverrideEntry must be exactly 52 bytes");
    static_assert(offsetof(NativeM2BoneOverrideEntry, flags) == 2);
    static_assert(offsetof(NativeM2BoneOverrideEntry, row0) == 4);
    static_assert(offsetof(NativeM2BoneOverrideEntry, row1) == 20);
    static_assert(offsetof(NativeM2BoneOverrideEntry, row2) == 36);

    /// Header of kChunkNativeM2ModelTint ('M2MT'), followed by count * NativeM2ModelTintRecord.
    struct NativeM2ModelTintHeader {
        uint32_t abi;   ///< kNativeM2Abi
        uint32_t count; ///< 0..kNativeM2MaxModelTintPerChunk
    };
    static_assert(sizeof(NativeM2ModelTintHeader) == 8, "NativeM2ModelTintHeader is part of the binary stream format");

    /// Compact 32-byte POD per-slot diffuse and emissive color tint upsert.
    struct NativeM2ModelTintRecord {
        uint32_t slotId;      ///< dense slot index 0..kMaxSlots-1
        uint32_t flags;       ///< NativeM2ModelTintFlags
        float    diffuse[3];  ///< sRGB diffuse multiplier (neutral = 1, 1, 1)
        float    emissive[3]; ///< sRGB additive emissive tint (neutral = 0, 0, 0)
    };
    static_assert(sizeof(NativeM2ModelTintRecord) == 32, "NativeM2ModelTintRecord must be exactly 32 bytes");
    static_assert(offsetof(NativeM2ModelTintRecord, flags) == 4);
    static_assert(offsetof(NativeM2ModelTintRecord, diffuse) == 8);
    static_assert(offsetof(NativeM2ModelTintRecord, emissive) == 20);

    /// Packs a WoW row-major C44Matrix into transposed 3x4 affine rows on NativeM2BoneOverrideEntry.
    inline void PackNativeM2BoneMatrix(const float (&c44)[16], NativeM2BoneOverrideEntry& out) noexcept {
        out.row0[0] = c44[0]; out.row0[1] = c44[4]; out.row0[2] = c44[8];  out.row0[3] = c44[12];
        out.row1[0] = c44[1]; out.row1[1] = c44[5]; out.row1[2] = c44[9];  out.row1[3] = c44[13];
        out.row2[0] = c44[2]; out.row2[1] = c44[6]; out.row2[2] = c44[10]; out.row2[3] = c44[14];
    }

    /// Packs a WoW row-major C44Matrix (translation in m[12..14]) into NativeM2InstanceRecord::worldRow0..2.
    inline void PackNativeM2Matrix(const float (&c44)[16], NativeM2InstanceRecord& out) noexcept {
        out.worldRow0[0] = c44[0];
        out.worldRow0[1] = c44[4];
        out.worldRow0[2] = c44[8];
        out.worldRow0[3] = c44[12];
        out.worldRow1[0] = c44[1];
        out.worldRow1[1] = c44[5];
        out.worldRow1[2] = c44[9];
        out.worldRow1[3] = c44[13];
        out.worldRow2[0] = c44[2];
        out.worldRow2[1] = c44[6];
        out.worldRow2[2] = c44[10];
        out.worldRow2[3] = c44[14];
    }

} // namespace wxl::host::capture
