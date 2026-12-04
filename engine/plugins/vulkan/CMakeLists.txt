# The Vulkan plugin of the engine (wxl-host-vulkan64.dll): the Vulkan side the engine core knows nothing of. The wxl-vulkan
# extension (x86) has the engine load it through the plugin host when Render.VulkanBackend or Render.Probe is on. It holds the
# switch's gateway and session, the GPU probe and its reply, the game's shader build and the periodic lines; it links the render
# libraries statically and reaches the host only through wxl/HostPluginApi.h (the files and scheduler services, the settings,
# the messages and the log). Its sources include nothing of the engine core: only the render libraries and the protocol headers.
#
# Built when WXL_HOST_VULKAN is ON (engine/CMakeLists.txt), and written beside wxl-host64.exe: wxl-vulkan finds it there through the host extension's folder.
add_library(wxl-host-vulkan64 SHARED
    src/GameShaders.cpp
    src/GxSwitchGateway.cpp
    src/HostAccess.cpp
    src/NativeFiles.cpp
    src/PathText.cpp
    src/Plugin.cpp
    src/Settings.cpp
    src/VulkanPlugin.cpp
    src/switch/SwitchRing.cpp
    src/switch/SwitchSession.cpp
    src/switch/SwitchStats.cpp
    src/switch/SwitchStatus.cpp)
target_include_directories(wxl-host-vulkan64 PRIVATE src)
# wxl-host-foundation: the histogram header of the switch's statistics (the plugin never calls the engine's log).
# WarcraftXLHost::protocol and ::capture are the package's targets (cmake/WxlHostPackage.cmake); the render libraries and the foundation
# are the engine's own.
target_link_libraries(wxl-host-vulkan64 PRIVATE wxl-host-render wxl-host-foundation WarcraftXLHost::protocol WarcraftXLHost::capture)
wxl_host_target_options(wxl-host-vulkan64)
set_target_properties(wxl-host-vulkan64 PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:wxl-host64>")

# The game's shader build before the game ever starts: the plugin's pack of translated programs, made from a game folder.
add_executable(wxl-host-vulkan-shaders64 tools/BuildShadersMain.cpp)
target_link_libraries(wxl-host-vulkan-shaders64 PRIVATE wxl-host-render wxl-host-assets)
wxl_host_target_options(wxl-host-vulkan-shaders64)
wxl_host_wide_main(wxl-host-vulkan-shaders64)
set_target_properties(wxl-host-vulkan-shaders64 PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:wxl-host64>")
