# A project outside the wxl-host tree that builds against the installed package WarcraftXLHost and nothing else of the tree
# (tests/package/CMakeLists.txt configures it with the install prefix on CMAKE_PREFIX_PATH). It has the same CMake an out-of-tree
# plugin or extension has: x64, a host plugin that exports WXL_HostPluginEntry; x86, an extension of the SDK.
cmake_minimum_required(VERSION 3.25)
project(wxl-host-package-consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The package's libraries use the static C runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# A DLL is named after its target with every compiler.
set(CMAKE_SHARED_LIBRARY_PREFIX "")

find_package(WarcraftXLHost 1.2 CONFIG REQUIRED)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    # The x64 host plugin: the C ABI, the opcodes of a plugin's protocol, the capture format and a kernel. The terminal's link is
    # linked only to check that the target imports.
    add_library(wxl-host-package-plugin64 SHARED Plugin.cpp)
    target_link_libraries(wxl-host-package-plugin64 PRIVATE WarcraftXLHost::protocol WarcraftXLHost::capture WarcraftXLHost::kernels
        WarcraftXLHost::terminal-link)
    target_compile_definitions(wxl-host-package-plugin64 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(NOT MSVC)
        target_link_options(wxl-host-package-plugin64 PRIVATE -static)
    endif()
else()
    # The x86 extension: the SDK, the settings helper, the protocol headers and the terminal's link (linked only to check that
    # the target imports).
    find_package(WarcraftXL 1.2 CONFIG REQUIRED)
    wxl_add_extension(wxl-host-package-extension
        SOURCES Extension.cpp
        MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/wxl.json"
        LINK WarcraftXLHost::protocol WarcraftXLHost::capture WarcraftXLHost::terminal-link WarcraftXLHost::settings)
    target_compile_definitions(wxl-host-package-extension PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
