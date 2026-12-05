# The terminal: the WarcraftXL extension (Win32) that starts the x64 engine and talks with it.
# Built like the other extensions (SDK 1.2, which imposes Win32 and C++20): wxl_docs: host/architecture/terminal.md.
# The Vulkan switch is not here: it is another extension, built outside this repository, which reaches the engine through the
# wxl.host service this extension publishes (src/bridges/HostBridge.cpp).
find_package(WarcraftXL 1.2 CONFIG REQUIRED)

wxl_add_extension(wxl-host
    SOURCES src/Module.cpp src/bridges/FilesBridge.cpp src/bridges/FilesBridgeCalls.cpp src/bridges/HostBridge.cpp
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/wxl.json"
    LINK wxl-host-terminal-link wxl-host-multi-settings wxl-host-kernels)
if(MSVC)
    target_compile_options(wxl-host PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
    target_compile_options(wxl-host PRIVATE -Wall -Wextra -finput-charset=UTF-8 -fexec-charset=UTF-8 -ffp-contract=off)
endif()
target_compile_definitions(wxl-host PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(wxl-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
