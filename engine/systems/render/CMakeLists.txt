# engine/systems/render (layer 3): Vulkan off screen (wxl_docs: host/vulkan-design/overview.md): the core
# Vulkan 1.3 offscreen renderer (Rhi and Core, without its swapchain: the host presents nothing), the GPU chosen
# like Wow.exe's, the Vulkan 1.3 floor checked at start, and the host's side of the image handed to Wow.exe (a D3D11
# texture shared by NT handle with a keyed mutex). See wxl_docs: host/render.md.
include(${PROJECT_SOURCE_DIR}/cmake/Hlsl.cmake)
include(${PROJECT_SOURCE_DIR}/cmake/NativeShaders.cmake)

# Internal acyclic split of engine/systems/render so native Vulkan renderers (frame/HDR/G-Buffer,
# terrain, wmo, m2, shadows) and tools depend only on the layers they need without pulling in the DX9 replay:
#   wxl-host-render-core   : Vulkan 1.3 RHI, VMA allocator, bindless descriptors, frames, pipelines, shared image
#   wxl-host-render-frame  : off-screen TargetPool (HDR RGBA16F, G-Buffer normals/motion, depth) & FrameGraph
#   wxl-host-render-legacy : CPU-only DX9 shader translator + fixed-function SPIR-V (no Vulkan dependency)
#   wxl-host-render-native : native SPIR-V shader registry & file loader (no replay dependency)
#   wxl-host-render        : replay & session facade (GxReplay, GxSession, src/replay/*) linking all four PUBLIC
wxl_host_add_library(wxl-host-render-core
    SOURCES
        src/rhi/Adapter.cpp
        src/rhi/Device.cpp
        src/rhi/Instance.cpp
        src/rhi/Memory.cpp
        src/core/Bindless.cpp
        src/core/Blp2.cpp
        src/core/Frames.cpp
        src/core/GpuTrail.cpp
        src/core/Pipelines.cpp
        src/core/Ring.cpp
        src/core/Timeline.cpp
        src/GpuChoice.cpp
        src/GpuTelemetry.cpp
        src/Probe.cpp
        src/SharedImage.cpp
    LINK
        wxl-host-dep-volk
        wxl-host-dep-unordered-dense
        wxl-host-protocol)
# The pipelines' keys hashed with XXH3 (wxl-host-kernels), in flat tables (Pipelines.hpp, GxReplay.cpp).
target_link_libraries(wxl-host-render-core PRIVATE wxl-host-dep-vma wxl-host-kernels)
target_compile_definitions(wxl-host-render-core PRIVATE UNICODE _UNICODE)

wxl_host_add_library(wxl-host-render-frame
    SOURCES
        src/frame/AutoExposure.cpp
        src/frame/RenderTargets.cpp
        src/frame/FrameGraph.cpp
        src/frame/PostProcess.cpp
        src/frame/FrameTools.cpp
        src/frame/LightGrid.cpp
    LINK
        wxl-host-render-core)
# Embedded HDR post-process shaders (Dual-Kawase / Jimenez bloom + ACES/AgX/Neutral tonemap).
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/PostProcess.hlsl ENTRY VsFullscreen STAGE vs NAME kPostProcessVs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/PostProcess.hlsl ENTRY PsBloomPrefilter STAGE ps NAME kPostBloomPrefilterPs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/PostProcess.hlsl ENTRY PsBloomDownsample STAGE ps NAME kPostBloomDownsamplePs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/PostProcess.hlsl ENTRY PsBloomUpsample STAGE ps NAME kPostBloomUpsamplePs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/PostProcess.hlsl ENTRY PsTonemap STAGE ps NAME kPostTonemapPs)
# Embedded frame utility shaders (Half-Res Depth, Joint Bilateral Upsample, SceneColorPyramid).
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/FrameTools.hlsl ENTRY VsFullscreen STAGE vs NAME kFrameToolsVs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/FrameTools.hlsl ENTRY PsHalfResDepth STAGE ps NAME kFrameToolsHalfResDepthPs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/FrameTools.hlsl ENTRY PsBilateralUpsample STAGE ps NAME kFrameToolsBilateralUpsamplePs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/FrameTools.hlsl ENTRY PsColorPyramidDownsample STAGE ps NAME kFrameToolsColorPyramidDownsamplePs)
# Embedded adaptive Auto-Exposure compute shaders (256-bin log-luminance histogram + EV100 temporal average).
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/AutoExposure.hlsl ENTRY CsHistogramBuild STAGE cs NAME kAutoExposureHistogramCs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/AutoExposure.hlsl ENTRY CsExposureAverage STAGE cs NAME kAutoExposureAverageCs)
# Embedded Clustered Forward+ 3D light grid compute shaders (cluster AABBs + shared-memory light culling).
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/LightGrid.hlsl ENTRY CsBuildClusters STAGE cs NAME kLightGridBuildClustersCs)
wxl_host_add_hlsl(wxl-host-render-frame SOURCE src/frame/LightGrid.hlsl ENTRY CsCullLights STAGE cs NAME kLightGridCullLightsCs)
target_compile_definitions(wxl-host-render-frame PRIVATE UNICODE _UNICODE)

# Native Vulkan 1.3 ADT terrain renderer (strictly acyclic: no wxl-host-render/legacy/native dependency).
wxl_host_add_library(wxl-host-render-terrain
    SOURCES
        src/terrain/TerrainRenderer.cpp
    LINK
        wxl-host-render-core
        wxl-host-render-frame
        wxl-host-world)
target_link_libraries(wxl-host-render-terrain PRIVATE wxl-host-dep-vma)
wxl_host_add_hlsl(wxl-host-render-terrain SOURCE src/terrain/Terrain.hlsl ENTRY VsTerrain STAGE vs NAME kTerrainVs)
wxl_host_add_hlsl(wxl-host-render-terrain SOURCE src/terrain/Terrain.hlsl ENTRY PsTerrain STAGE ps NAME kTerrainPs)
target_compile_definitions(wxl-host-render-terrain PRIVATE UNICODE _UNICODE)

# Native x64 async M2AssetCache, LOD selector, and Vulkan M2Renderer.
wxl_host_add_library(wxl-host-render-m2
    SOURCES
        src/m2/M2AssetCache.cpp
        src/m2/M2AssetCacheAnim.cpp
        src/m2/M2AssetCacheGpu.cpp
        src/m2/M2AssetCacheLod.cpp
        src/m2/M2AssetCacheTex.cpp
        src/m2/M2AssetCacheUpload.cpp
        src/m2/M2Combiner.cpp
        src/m2/M2LodSelector.cpp
        src/m2/M2Renderer.cpp
        src/m2/M2RendererAnim.cpp
        src/m2/M2RendererMaterials.cpp
        src/m2/M2RendererPassCommon.cpp
        src/m2/M2RendererPhysics.cpp
        src/m2/M2RendererSetup.cpp
        src/m2/M2RendererTextures.cpp
        src/m2/M2RendererTransparent.cpp
    LINK
        wxl-host-render-core
        wxl-host-assets
        wxl-host-world
        wxl-host-animation)
target_link_libraries(wxl-host-render-m2 PRIVATE wxl-host-dep-vma wxl-host-dep-unordered-dense)
wxl_host_add_hlsl(wxl-host-render-m2 SOURCE src/m2/M2.hlsl ENTRY VsM2 STAGE vs NAME kM2Vs)
wxl_host_add_hlsl(wxl-host-render-m2 SOURCE src/m2/M2.hlsl ENTRY PsM2 STAGE ps NAME kM2Ps)
target_compile_definitions(wxl-host-render-m2 PRIVATE UNICODE _UNICODE)

wxl_host_add_library(wxl-host-render-legacy
    SOURCES
        src/legacy/Dx9Arithmetic.cpp
        src/legacy/Dx9Bls.cpp
        src/legacy/Dx9Emitter.cpp
        src/legacy/Dx9Fixed.cpp
        src/legacy/Dx9Flow.cpp
        src/legacy/Dx9Program.cpp
        src/legacy/Dx9ShaderLibrary.cpp
        src/legacy/Dx9ShaderPack.cpp
        src/legacy/Dx9Texture.cpp
        src/legacy/SpirvWriter.cpp
    LINK
        wxl-host-dep-spirv-headers
        wxl-host-dep-unordered-dense)
target_link_libraries(wxl-host-render-legacy PRIVATE wxl-host-kernels)
# The fixed-function DX9 pipeline compiled to SPIR-V.
set(wxl_host_fixed_headers
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Shared.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Dx9Interface.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Dx9Fixed.h)
wxl_host_add_hlsl(wxl-host-render-legacy SOURCE src/legacy/Dx9Fixed.hlsl ENTRY FixedVs STAGE vs NAME kDx9FixedVs
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${wxl_host_fixed_headers})
wxl_host_add_hlsl(wxl-host-render-legacy SOURCE src/legacy/Dx9Fixed.hlsl ENTRY FixedPs STAGE ps NAME kDx9FixedPs
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${wxl_host_fixed_headers})
target_compile_definitions(wxl-host-render-legacy PRIVATE UNICODE _UNICODE)

wxl_host_add_library(wxl-host-render-native
    SOURCES
        src/native/NativeFiles.cpp
        src/native/NativeShaders.cpp
    LINK
        wxl-host-dep-unordered-dense)
target_link_libraries(wxl-host-render-native PRIVATE wxl-host-kernels)
target_compile_definitions(wxl-host-render-native PRIVATE UNICODE _UNICODE)

wxl_host_add_library(wxl-host-render
    SOURCES
        src/GxReplay.cpp
        src/GxSession.cpp
        src/replay/Copies.cpp
        src/replay/DeviceFault.cpp
        src/replay/Draws.cpp
        src/replay/DrawState.cpp
        src/replay/FixedPipeline.cpp
        src/replay/FrameStats.cpp
        src/replay/LiveFrames.cpp
        src/replay/NativeImages.cpp
        src/replay/NativeM2Host.cpp
        src/replay/NativePasses.cpp
        src/replay/NativeScene.cpp
        src/replay/NativeStamps.cpp
        src/replay/NativeVolumes.cpp
        src/replay/OfflineReplay.cpp
        src/replay/Pools.cpp
        src/replay/SceneDepth.cpp
        src/replay/Setup.cpp
        src/replay/Shaders.cpp
        src/replay/SkinBlpParser.cpp
        src/replay/SkinSheetCache.cpp
        src/replay/SkinSheetHost.cpp
        src/replay/StreamState.cpp
        src/replay/Targets.cpp
        src/replay/TexelFormats.cpp
        src/replay/Textures.cpp
    LINK
        wxl-host-render-core
        wxl-host-render-frame
        wxl-host-render-legacy
        wxl-host-render-m2
        wxl-host-render-native)
target_link_libraries(wxl-host-render PRIVATE wxl-host-dep-vma wxl-host-kernels)
# The native passes' vertex program (a full-screen triangle from SV_VertexID), a utility embedded like the
# copies; their pixel programs are files (below).
wxl_host_add_hlsl(wxl-host-render SOURCE src/native/NativeFullscreen.hlsl ENTRY VsMain STAGE vs NAME kNativeFullscreenVs)
# The linear depth and its Hi-Z (wxl.gxnative v3), the engine's own utilities, embedded as the copies are.
wxl_host_add_hlsl(wxl-host-render SOURCE src/native/NativeScene.hlsl ENTRY PsLinearDepth STAGE ps NAME kNativeLinearDepthPs
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Shared.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/native/NativeInterface.h)
wxl_host_add_hlsl(wxl-host-render SOURCE src/native/NativeScene.hlsl ENTRY CsHiz STAGE cs NAME kNativeHizCs
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Shared.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/native/NativeInterface.h)
wxl_host_add_hlsl(wxl-host-render SOURCE src/replay/SkinCompose.hlsl ENTRY PsSkinCompose STAGE ps NAME kSkinComposePs
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Shared.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/replay/SkinComposeInterface.h)
target_compile_definitions(wxl-host-render PRIVATE UNICODE _UNICODE)

# The host's own native programs (its test program, identity), every native/*.hlsl compiled by DXC
# (SM 6.6) into FILES, <build>/Extensions/wxl-host/shaders/<name>.spv, the layout of the game's Extensions folder.
# Nothing is embedded in the DLL. Each file is checked by spirv-val as a ctest test.
set(wxl_host_native_headers
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/legacy/Shared.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/render/native/NativeInterface.h)
wxl_host_add_native_shaders(wxl-host-native-shaders EXTENSION wxl-host DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/native
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/include DEPENDS ${wxl_host_native_headers})

# Tests: tests/render. The unit tests need no GPU; the GPU tests run every GPU that meets the floor under the
# validation layer and fail on any message; the producer is the host's side of the shared-image test, which the x86
# tree runs (tests/render/SharedImageTest.cpp, WXL_HOST_RENDER_PRODUCER_EXE).
set(wxl_host_render_tests ${PROJECT_SOURCE_DIR}/tests/render)
wxl_host_add_test(wxl-host-render-tests SOURCES ${wxl_host_render_tests}/ChoiceTest.cpp ${wxl_host_render_tests}/PipelineKeyTest.cpp ${wxl_host_render_tests}/GpuTrailReadTest.cpp ${wxl_host_render_tests}/SkinBlpParserTest.cpp LINK wxl-host-render wxl-host-kernels wxl-host-dep-doctest)
target_include_directories(wxl-host-render-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
wxl_host_add_test(wxl-host-skin-gpu-tests SOURCES ${wxl_host_render_tests}/SkinSheetGpuTest.cpp LINK wxl-host-render wxl-host-dep-doctest)

# The translated programs kept on disk (pack, library, background build of the game's .bls); no GPU.
# Linked directly to wxl-host-render-legacy to enforce zero dependency on Vulkan or replay.
wxl_host_add_test(wxl-host-render-shader-library-tests SOURCES ${wxl_host_render_tests}/ShaderLibraryTest.cpp LINK wxl-host-render-legacy wxl-host-dep-doctest)
target_include_directories(wxl-host-render-shader-library-tests PRIVATE ${wxl_host_render_tests})

# Device-free unit tests & GPU validation tests for wxl-host-render-frame (HDR/G-Buffer TargetPool & FrameGraph).
# Linked directly to wxl-host-render-frame (no legacy/replay dependency).
wxl_host_add_test(wxl-host-render-frame-tests SOURCES ${wxl_host_render_tests}/FrameGraphTest.cpp LINK wxl-host-render-frame wxl-host-dep-doctest)
wxl_host_add_test(wxl-host-render-frame-gpu-tests SOURCES ${wxl_host_render_tests}/FrameTargetsGpuTest.cpp LINK wxl-host-render-frame wxl-host-dep-doctest)
wxl_host_add_hlsl(wxl-host-render-frame-gpu-tests SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY VsMain STAGE vs NAME kTriangleVs)
wxl_host_add_hlsl(wxl-host-render-frame-gpu-tests SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY PsMain STAGE ps NAME kTrianglePs)
wxl_host_add_test(wxl-host-render-frame-tools-gpu-tests SOURCES ${wxl_host_render_tests}/FrameToolsGpuTest.cpp LINK wxl-host-render-frame wxl-host-dep-doctest)
wxl_host_add_test(wxl-host-render-frame-autoexp-gpu-tests SOURCES ${wxl_host_render_tests}/AutoExposureGpuTest.cpp LINK wxl-host-render-frame wxl-host-dep-doctest)
# CPU unit & Vulkan 1.3 GPU validation tests for Clustered Forward+ 3D LightGrid.
wxl_host_add_test(wxl-host-render-light-grid-gpu-tests SOURCES ${wxl_host_render_tests}/LightGridGpuTest.cpp LINK wxl-host-render-frame wxl-host-dep-doctest)
# Vulkan 1.3 MRT GPU validation tests for native ADT TerrainRenderer.
wxl_host_add_test(wxl-host-render-terrain-gpu-tests SOURCES ${wxl_host_render_tests}/TerrainGpuTest.cpp LINK wxl-host-render-terrain wxl-host-dep-doctest)
# Pure CPU unit tests for universal M2LodSelector & the debug tint protocol.
wxl_host_add_test(wxl-host-render-m2-lod-tests
    SOURCES
        ${wxl_host_render_tests}/M2LodTest.cpp
    LINK wxl-host-render-m2 wxl-host-dep-doctest)
target_include_directories(wxl-host-render-m2-lod-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Vulkan 1.3 GPU validation tests for M2AssetCache + M2Renderer + skinning + LOD/IGN dissolve.
wxl_host_add_test(wxl-host-render-m2-gpu-tests
    SOURCES
        ${wxl_host_render_tests}/M2AssetCacheGpuTest.cpp
        ${wxl_host_render_tests}/M2RendererGpuTest.cpp
        ${wxl_host_render_tests}/M2SkinningGpuTest.cpp
        ${wxl_host_render_tests}/M2LodGpuTest.cpp
        ${wxl_host_render_tests}/M2StateSyncGpuTest.cpp
        ${wxl_host_render_tests}/M2CharacterGpuTest.cpp
        ${wxl_host_render_tests}/M2MaterialsTranspGpuTest.cpp
    LINK wxl-host-render-m2 wxl-host-runtime wxl-host-dep-doctest)

wxl_host_add_test(wxl-host-render-gpu-tests SOURCES ${wxl_host_render_tests}/CoreGpuTest.cpp LINK wxl-host-render-core wxl-host-dep-doctest wxl-host-dep-vma)
wxl_host_add_hlsl(wxl-host-render-gpu-tests SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY VsMain STAGE vs NAME kTriangleVs)
wxl_host_add_hlsl(wxl-host-render-gpu-tests SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY PsMain STAGE ps NAME kTrianglePs)

# The registry of native programs: found by name, replaced by a file, reloaded, a bad file refused; no GPU.
# Linked directly to wxl-host-render-native to enforce zero dependency on Vulkan or replay.
wxl_host_add_test(wxl-host-render-native-shaders-tests SOURCES ${wxl_host_render_tests}/NativeShadersTest.cpp LINK wxl-host-render-native wxl-host-dep-doctest)
add_dependencies(wxl-host-render-native-shaders-tests wxl-host-native-shaders)
target_compile_definitions(wxl-host-render-native-shaders-tests PRIVATE "WXL_HOST_NATIVE_TEST_ROOT=\"${WXL_HOST_NATIVE_SHADER_ROOT}\"")
# The test starts spirv-val itself: only one its own system runs. A cross build (Windows programs run under wine) finds
# the build machine's, which the test cannot start; there the files the build made are checked by the spirv-val test.
if(WXL_HOST_SPIRV_VAL AND NOT CMAKE_CROSSCOMPILING)
    target_compile_definitions(wxl-host-render-native-shaders-tests PRIVATE "WXL_HOST_SPIRV_VAL=\"${WXL_HOST_SPIRV_VAL}\"")
endif()

# wxl-host-shaderc compiles a native program to <game>/Extensions/<extension>/shaders/<name>.spv (--watch: at every save).
add_executable(wxl-host-shaderc tools/ShaderCompilerMain.cpp)
target_link_libraries(wxl-host-shaderc PRIVATE wxl-host-render)
target_compile_definitions(wxl-host-shaderc PRIVATE "WXL_HOST_SHADERC_INCLUDE=L\"${CMAKE_CURRENT_SOURCE_DIR}/include\"")
wxl_host_target_options(wxl-host-shaderc)
wxl_host_wide_main(wxl-host-shaderc)

# CLI tool wxl-host-gx-replay and end-to-end GPU test, capture -> Vulkan replay.
add_executable(wxl-host-gx-replay tools/GxReplayMain.cpp)
target_link_libraries(wxl-host-gx-replay PRIVATE wxl-host-render wxl-host-kernels)
wxl_host_target_options(wxl-host-gx-replay)

# The same capture's programmable draws on Direct3D 9 itself, timed (the reference for wxl-host-gx-replay --draw-timings).
add_executable(wxl-host-gx-d3d9-time tools/GxD3d9TimeMain.cpp)
target_link_libraries(wxl-host-gx-d3d9-time PRIVATE wxl-host-render d3d9)
wxl_host_target_options(wxl-host-gx-d3d9-time)

wxl_host_add_test(wxl-host-gx-replay-tests SOURCES ${wxl_host_render_tests}/GxReplayTest.cpp LINK wxl-host-render wxl-host-dep-doctest d3d11 dxgi)
# The native passes' runner on a known image reads the host's own test programs, built into <build>/Extensions.
add_dependencies(wxl-host-gx-replay-tests wxl-host-native-shaders)
target_compile_definitions(wxl-host-gx-replay-tests PRIVATE "WXL_HOST_NATIVE_TEST_ROOT=\"${WXL_HOST_NATIVE_SHADER_ROOT}\"")
# The compute passes and the volumes, by test programs of the test's own (tests/render/native-volume, two
# compute programs and a pixel one) built into <build>/native-tests/wxl-host/shaders, never <build>/Extensions.
set(wxl_host_volume_root "${CMAKE_BINARY_DIR}/native-tests")
set(wxl_host_volume_dir "${wxl_host_volume_root}/wxl-host/shaders")
set(wxl_host_volume_spv "")
foreach(entry IN ITEMS "vtest_fill;cs;CsMain;.cs" "vtest_sum;cs;CsMain;.cs" "vtest_show;ps;PsMain;")
    list(GET entry 0 name)
    list(GET entry 1 stage)
    list(GET entry 2 main)
    list(LENGTH entry entry_length)
    set(suffix "")
    if(entry_length GREATER 3)
        list(GET entry 3 suffix)
    endif()
    set(out "${wxl_host_volume_dir}/${name}${suffix}.spv")
    add_custom_command(OUTPUT "${out}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${wxl_host_volume_dir}"
        COMMAND "${WXL_HOST_DXC_EXECUTABLE}" -spirv -fspv-target-env=vulkan1.3 -HV 2021 -Zpr -O3 -WX -I "${CMAKE_CURRENT_SOURCE_DIR}/include"
                -T ${stage}_6_6 -E ${main} -Fo "${out}" "${wxl_host_render_tests}/native-volume/${name}.hlsl"
        DEPENDS "${wxl_host_render_tests}/native-volume/${name}.hlsl" ${wxl_host_native_headers}
        COMMENT "native program wxl-host/${name} (volumetric test, ${stage}) -> SPIR-V"
        VERBATIM)
    list(APPEND wxl_host_volume_spv "${out}")
endforeach()
add_custom_target(wxl-host-native-volume-programs DEPENDS ${wxl_host_volume_spv})
add_dependencies(wxl-host-gx-replay-tests wxl-host-native-volume-programs)
target_compile_definitions(wxl-host-gx-replay-tests PRIVATE "WXL_HOST_NATIVE_VOLUME_TEST_ROOT=\"${wxl_host_volume_root}\"")

# wxl.gxnative v3: the frame block, the linear depth and its Hi-Z (on a real capture of the game:
# WXL_HOST_SCENE_CAPTURE), the frame before, the files and the shared volumes, read back through the test's own programs
# (tests/render/native-scene) built beside the native-volume ones: stest_show for wxl-host, stest_shared for a second
# extension, wxl-shared-test.
set(wxl_host_scene_spv "")
foreach(entry IN ITEMS "wxl-host;stest_show;ps;PsMain;" "wxl-shared-test;stest_shared;cs;CsMain;.cs"
                      "wxl-shared-test;stest_media;cs;CsMain;.cs" "wxl-shared-test;stest_layer;cs;CsMain;.cs")
    list(GET entry 0 ext)
    list(GET entry 1 name)
    list(GET entry 2 stage)
    list(GET entry 3 main)
    list(LENGTH entry entry_length)
    set(suffix "")
    if(entry_length GREATER 4)
        list(GET entry 4 suffix)
    endif()
    set(dir "${wxl_host_volume_root}/${ext}/shaders")
    set(out "${dir}/${name}${suffix}.spv")
    add_custom_command(OUTPUT "${out}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
        COMMAND "${WXL_HOST_DXC_EXECUTABLE}" -spirv -fspv-target-env=vulkan1.3 -HV 2021 -Zpr -O3 -WX -I "${CMAKE_CURRENT_SOURCE_DIR}/include"
                -T ${stage}_6_6 -E ${main} -Fo "${out}" "${wxl_host_render_tests}/native-scene/${name}.hlsl"
        DEPENDS "${wxl_host_render_tests}/native-scene/${name}.hlsl" ${wxl_host_native_headers}
        COMMENT "native program ${ext}/${name} (scene test, ${stage}) -> SPIR-V"
        VERBATIM)
    list(APPEND wxl_host_scene_spv "${out}")
endforeach()
add_custom_target(wxl-host-native-scene-programs DEPENDS ${wxl_host_scene_spv})
wxl_host_add_test(wxl-host-native-scene-tests SOURCES ${wxl_host_render_tests}/NativeSceneTest.cpp LINK wxl-host-render wxl-host-dep-doctest)
add_dependencies(wxl-host-native-scene-tests wxl-host-native-scene-programs wxl-host-native-volume-programs)
target_compile_definitions(wxl-host-native-scene-tests PRIVATE "WXL_HOST_NATIVE_SCENE_TEST_ROOT=\"${wxl_host_volume_root}\"")

# An extension's native program against its CPU twin. wxl-modern-scene's colour grading (its
# shaders/native/grade.hlsl built here with the flags of NativeShaders.cmake, the ones its own build uses, into a folder of
# the test's own, <build>/native-tests/wxl-modern-scene/shaders, never <build>/Extensions; its src/post/ColorGrade.cpp
# compiled into the test) run on a mosaic of known colours. WXL_HOST_MODERN_SCENE_DIR names a checkout of wxl-modern-scene
# (default: beside this repository); without one, or without the SDK's wxl/abi/Light.h on the prefix path, the test is not
# made. WXL_HOST_GRADE_BLP: a retail table it grades with too.
set(WXL_HOST_MODERN_SCENE_DIR "" CACHE PATH "A wxl-modern-scene checkout, for the colour grading's native program test")
if(NOT WXL_HOST_MODERN_SCENE_DIR AND EXISTS "${PROJECT_SOURCE_DIR}/../wxl-modern-scene/shaders/native")
    set(WXL_HOST_MODERN_SCENE_DIR "${PROJECT_SOURCE_DIR}/../wxl-modern-scene")
endif()
set(WXL_HOST_GRADE_BLP ""
    CACHE FILEPATH "A retail colour grading table (BLP2 strip) the colour grading test also grades with")
find_path(WXL_HOST_SDK_INCLUDE_DIR wxl/abi/Light.h DOC "The WarcraftXL SDK's include folder, for the colour grading test")
if(WXL_HOST_MODERN_SCENE_DIR AND EXISTS "${WXL_HOST_MODERN_SCENE_DIR}/shaders/native/grade.hlsl" AND WXL_HOST_SDK_INCLUDE_DIR)
    set(wxl_host_grade_root "${CMAKE_BINARY_DIR}/native-tests")
    set(wxl_host_grade_spv "${wxl_host_grade_root}/wxl-modern-scene/shaders/grade.spv")
    add_custom_command(OUTPUT "${wxl_host_grade_spv}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${wxl_host_grade_root}/wxl-modern-scene/shaders"
        COMMAND "${WXL_HOST_DXC_EXECUTABLE}" -spirv -fspv-target-env=vulkan1.3 -HV 2021 -Zpr -O3 -WX -T ps_6_6 -E PsMain
                -Fo "${wxl_host_grade_spv}" "${WXL_HOST_MODERN_SCENE_DIR}/shaders/native/grade.hlsl"
        DEPENDS "${WXL_HOST_MODERN_SCENE_DIR}/shaders/native/grade.hlsl"
        COMMENT "native program wxl-modern-scene/grade (colour grading test) -> SPIR-V"
        VERBATIM)
    add_custom_target(wxl-host-native-grade-program DEPENDS "${wxl_host_grade_spv}")
    wxl_host_add_test(wxl-host-native-grade-tests SOURCES ${wxl_host_render_tests}/NativeGradeTest.cpp "${WXL_HOST_MODERN_SCENE_DIR}/src/post/ColorGrade.cpp"
                LINK wxl-host-render wxl-host-dep-doctest)
    target_include_directories(wxl-host-native-grade-tests PRIVATE "${WXL_HOST_MODERN_SCENE_DIR}/src" "${WXL_HOST_SDK_INCLUDE_DIR}")
    add_dependencies(wxl-host-native-grade-tests wxl-host-native-grade-program)
    target_compile_definitions(wxl-host-native-grade-tests PRIVATE "WXL_HOST_NATIVE_TEST_ROOT=\"${wxl_host_grade_root}\"" "WXL_HOST_GRADE_BLP=\"${WXL_HOST_GRADE_BLP}\"")
    message(STATUS "wxl-host: colour grading test against ${WXL_HOST_MODERN_SCENE_DIR}")
endif()

# The same for wxl-modern-adt's retail height fog (its shaders/native/fog.hlsl, which includes its
# shaders/RetailFog.hlsli, into the same folder of the test's own), over a depth of known values, against its CPU twin
# (src/fog/RetailFogModel.cpp and RetailFogPixel.hpp, the fog style by src/fog/FogStyles.cpp).
if(WXL_HOST_MODERN_ADT_DIR AND EXISTS "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/fog.hlsl")
    set(wxl_host_fog_root "${CMAKE_BINARY_DIR}/native-tests")
    set(wxl_host_fog_spv "${wxl_host_fog_root}/wxl-modern-adt/shaders/fog.spv")
    add_custom_command(OUTPUT "${wxl_host_fog_spv}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${wxl_host_fog_root}/wxl-modern-adt/shaders"
        COMMAND "${WXL_HOST_DXC_EXECUTABLE}" -spirv -fspv-target-env=vulkan1.3 -HV 2021 -Zpr -O3 -WX -T ps_6_6 -E PsMain
                -Fo "${wxl_host_fog_spv}" "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/fog.hlsl"
        DEPENDS "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/fog.hlsl" "${WXL_HOST_MODERN_ADT_DIR}/shaders/RetailFog.hlsli"
        COMMENT "native program wxl-modern-adt/fog (fog test) -> SPIR-V"
        VERBATIM)
    add_custom_target(wxl-host-native-fog-program DEPENDS "${wxl_host_fog_spv}")
    wxl_host_add_test(wxl-host-native-fog-tests SOURCES ${wxl_host_render_tests}/NativeFogTest.cpp "${WXL_HOST_MODERN_ADT_DIR}/src/fog/RetailFogModel.cpp"
                "${WXL_HOST_MODERN_ADT_DIR}/src/fog/FogStyles.cpp" LINK wxl-host-render wxl-host-dep-doctest)
    target_include_directories(wxl-host-native-fog-tests PRIVATE "${WXL_HOST_MODERN_ADT_DIR}/src")
    add_dependencies(wxl-host-native-fog-tests wxl-host-native-fog-program)
    target_compile_definitions(wxl-host-native-fog-tests PRIVATE "WXL_HOST_NATIVE_TEST_ROOT=\"${wxl_host_fog_root}\"")
    message(STATUS "wxl-host: fog test against ${WXL_HOST_MODERN_ADT_DIR}")
endif()

# The same for wxl-modern-adt's volumetric fog (its four programs shaders/native/vfog_*.hlsl, three compute and a
# pixel one, which include its shaders/native/volumetric.hlsli and shaders/RetailFog.hlsli, into the same folder of the test's
# own), its passes described by its src/fog/VolumetricFog.cpp, against the plain wall's CPU twin of the same file.
if(WXL_HOST_MODERN_ADT_DIR AND EXISTS "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/vfog_apply.hlsl")
    set(wxl_host_vfog_root "${CMAKE_BINARY_DIR}/native-tests")
    set(wxl_host_vfog_dir "${wxl_host_vfog_root}/wxl-modern-adt/shaders")
    set(wxl_host_vfog_spv "")
    set(wxl_host_vfog_programs "vfog_noise|cs|CsMain|.cs" "vfog_inject|cs|CsMain|.cs" "vfog_integrate|cs|CsMain|.cs" "vfog_apply|ps|PsMain")
    # wxl.fog v3's hooks (a checkout that has them): another extension's media in vfog_integrate_media.
    if(EXISTS "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/vfog_integrate_media.hlsl")
        list(APPEND wxl_host_vfog_programs "vfog_integrate_media|cs|CsMain|.cs")
        set(wxl_host_vfog_hooks ON)
    endif()
    foreach(entry_text IN LISTS wxl_host_vfog_programs)
        string(REPLACE "|" ";" entry "${entry_text}")
        list(GET entry 0 name)
        list(GET entry 1 stage)
        list(GET entry 2 main)
        list(LENGTH entry entry_length)
        set(suffix "")
        if(entry_length GREATER 3)
            list(GET entry 3 suffix)
        endif()
        set(out "${wxl_host_vfog_dir}/${name}${suffix}.spv")
        add_custom_command(OUTPUT "${out}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${wxl_host_vfog_dir}"
            COMMAND "${WXL_HOST_DXC_EXECUTABLE}" -spirv -fspv-target-env=vulkan1.3 -HV 2021 -Zpr -O3 -WX -T ${stage}_6_6 -E ${main}
                    -Fo "${out}" "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/${name}.hlsl"
            DEPENDS "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/${name}.hlsl" "${WXL_HOST_MODERN_ADT_DIR}/shaders/native/volumetric.hlsli"
                    "${WXL_HOST_MODERN_ADT_DIR}/shaders/RetailFog.hlsli"
            COMMENT "native program wxl-modern-adt/${name} (volumetric fog test, ${stage}) -> SPIR-V"
            VERBATIM)
        list(APPEND wxl_host_vfog_spv "${out}")
    endforeach()
    add_custom_target(wxl-host-native-volumetric-programs DEPENDS ${wxl_host_vfog_spv})
    wxl_host_add_test(wxl-host-native-volumetric-tests SOURCES ${wxl_host_render_tests}/NativeVolumetricTest.cpp "${WXL_HOST_MODERN_ADT_DIR}/src/fog/VolumetricFog.cpp"
                "${WXL_HOST_MODERN_ADT_DIR}/src/fog/FogWallShape.cpp" LINK wxl-host-render wxl-host-dep-doctest)
    target_include_directories(wxl-host-native-volumetric-tests PRIVATE "${WXL_HOST_MODERN_ADT_DIR}/src")
    add_dependencies(wxl-host-native-volumetric-tests wxl-host-native-volumetric-programs)
    if(wxl_host_vfog_hooks)
        target_compile_definitions(wxl-host-native-volumetric-tests PRIVATE WXL_HOST_VFOG_HOOKS)
        add_dependencies(wxl-host-native-volumetric-tests wxl-host-native-scene-programs)
    endif()
    target_compile_definitions(wxl-host-native-volumetric-tests PRIVATE "WXL_HOST_NATIVE_TEST_ROOT=\"${wxl_host_vfog_root}\"")
    # A checkout with the volumetric fog's other sources (VFOG, liquid fog volumes) gets their cases too.
    file(STRINGS "${WXL_HOST_MODERN_ADT_DIR}/src/fog/VolumetricFog.hpp" wxl_host_vfog_sources REGEX "struct Sources")
    if(wxl_host_vfog_sources)
        target_compile_definitions(wxl-host-native-volumetric-tests PRIVATE WXL_HOST_VFOG_SOURCES=1)
    endif()
    message(STATUS "wxl-host: volumetric fog test against ${WXL_HOST_MODERN_ADT_DIR}")
endif()

add_executable(wxl-host-render-producer ${wxl_host_render_tests}/SharedProducer.cpp)
target_link_libraries(wxl-host-render-producer PRIVATE wxl-host-render)
wxl_host_target_options(wxl-host-render-producer)
target_include_directories(wxl-host-render-producer PRIVATE ${wxl_host_render_tests})
wxl_host_add_hlsl(wxl-host-render-producer SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY VsMain STAGE vs NAME kTriangleVs)
wxl_host_add_hlsl(wxl-host-render-producer SOURCE ${wxl_host_render_tests}/Triangle.hlsl ENTRY PsMain STAGE ps NAME kTrianglePs)
