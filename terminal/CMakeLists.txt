# The terminal: the WarcraftXL extension (Win32) that starts the x64 engine and talks with it.
# Built like the other extensions (SDK 1.2, which imposes Win32 and C++20): wxl_docs: host/architecture/terminal.md.
find_package(WarcraftXL 1.2 CONFIG REQUIRED)

# The GX stream observer's core and the GX capture (split by responsibility in capture/), without the SDK.
add_library(wxl-host-terminal-gx STATIC src/bridges/gx/GxStream.cpp
    src/bridges/gx/capture/CaptureCosts.cpp
    src/bridges/gx/capture/CaptureDraws.cpp
    src/bridges/gx/capture/CaptureEvents.cpp
    src/bridges/gx/capture/CaptureFrame.cpp
    src/bridges/gx/capture/CaptureNative.cpp
    src/bridges/gx/capture/CaptureSession.cpp
    src/bridges/gx/capture/FrameStream.cpp
    src/bridges/gx/capture/Pools.cpp
    src/bridges/gx/capture/Readback.cpp
    src/bridges/gx/capture/SessionFiles.cpp
    src/bridges/gx/capture/Shaders.cpp
    src/bridges/gx/capture/StateDeltas.cpp
    src/bridges/gx/capture/TexelBlocks.cpp
    src/bridges/gx/capture/TexelLevels.cpp
    src/bridges/gx/capture/TextureRecords.cpp)
target_include_directories(wxl-host-terminal-gx PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(wxl-host-terminal-gx PUBLIC wxl-host-protocol)
wxl_host_target_options(wxl-host-terminal-gx STANDARD 20)
wxl_host_ms_asm(wxl-host-terminal-gx)

# The extension's sources. SwitchHost.hpp is the terminal's side of the Vulkan switch as Module.cpp sees it, with one
# implementation per build: SwitchHostVulkan.cpp, or SwitchHostNone.cpp when WXL_HOST_VULKAN is OFF.
set(wxl_host_terminal_sources src/Module.cpp src/bridges/FilesBridge.cpp src/bridges/HostBridge.cpp src/bridges/gx/GxBridge.cpp)
set(wxl_host_terminal_link wxl-host-terminal-link wxl-host-terminal-gx wxl-host-kernels)
# The hooks of wxl.json that only the switch uses (wxl.json.in): none without Vulkan.
set(wxl_host_vulkan_hooks "")

if(WXL_HOST_VULKAN)
    # The display device, the engine's session of the Vulkan switch and the load of the engine's Vulkan plugin, without the
    # SDK: the extension and its test without Wow.exe (tests/terminal/GxSwitchTest.cpp) share it.
    add_library(wxl-host-terminal-switch STATIC src/bridges/gx/switch/SwitchDiagnostics.cpp src/bridges/gx/switch/SwitchDisplay.cpp
        src/bridges/gx/switch/SwitchDisplayEngine.cpp src/bridges/gx/switch/SwitchLatency.cpp
        src/bridges/gx/switch/VulkanPlugin.cpp)
    target_include_directories(wxl-host-terminal-switch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(wxl-host-terminal-switch PUBLIC wxl-host-terminal-link wxl-host-protocol d3d11 dxgi)
    wxl_host_target_options(wxl-host-terminal-switch STANDARD 20)

    list(APPEND wxl_host_terminal_sources src/SwitchHostVulkan.cpp src/bridges/gx/GxDeviceVk.cpp
            src/bridges/gx/device/GxDeviceCheck.cpp src/bridges/gx/device/GxDeviceCursor.cpp
            src/bridges/gx/device/GxDeviceOptions.cpp src/bridges/gx/device/GxDevicePresent.cpp
            src/bridges/gx/device/GxDeviceResources.cpp src/bridges/gx/GxNative.cpp src/bridges/gx/NativeM2.cpp
            src/bridges/gx/nativem2/NativeM2AnimSync.cpp src/bridges/gx/nativem2/NativeM2Attachments.cpp
            src/bridges/gx/nativem2/NativeM2Eligibility.cpp src/bridges/gx/nativem2/NativeM2Flush.cpp
            src/bridges/gx/nativem2/NativeM2Lighting.cpp src/bridges/gx/nativem2/NativeM2Textures.cpp
            src/bridges/gx/SceneTags.cpp)
    list(APPEND wxl_host_terminal_link wxl-host-terminal-switch d3d11 dxgi dwmapi)
    set(wxl_host_vulkan_hooks ",\r\n      {\r\n        \"target\": \"CGxDeviceD3d::Draw\"\r\n      }")
else()
    list(APPEND wxl_host_terminal_sources src/SwitchHostNone.cpp)
endif()

# The manifest, made at configure time: the switch's hooks are declared only in a build with the switch.
configure_file(wxl.json.in "${CMAKE_CURRENT_BINARY_DIR}/wxl.json" @ONLY)

wxl_add_extension(wxl-host
    SOURCES ${wxl_host_terminal_sources}
    MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/wxl.json"
    LINK ${wxl_host_terminal_link})
if(MSVC)
    target_compile_options(wxl-host PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
    target_compile_options(wxl-host PRIVATE -Wall -Wextra -finput-charset=UTF-8 -fexec-charset=UTF-8 -ffp-contract=off)
endif()
target_compile_definitions(wxl-host PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(wxl-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
