# wxl-host: the x64 engine and its x86 terminal, in one repository.
#
# A build tree targets only one architecture:
#   x64 -> the engine (engine/), the protocol and their tests;
#   x86 -> the terminal (terminal/) and the Vulkan switch's in-game half (vulkan/), two WarcraftXL extensions, the protocol and
#          their tests.
# Two ways to build both: the presets of CMakePresets.json (MSVC, -A x64 and -A Win32), or build.sh from Linux
# (clang for mingw-w64, cmake/toolchain/mingw-x86_64.cmake and the SDK's mingw-i686.cmake). See wxl_docs: host/build.md.
cmake_minimum_required(VERSION 3.25)
# MSVC_RUNTIME_CHECKS (CMake 4.0): the engine's launcher, without a C runtime, takes no /RTC checks.
if(POLICY CMP0184)
    cmake_policy(SET CMP0184 NEW)
endif()
project(wxl-host VERSION 1.2.0 LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(WxlHostTargets)

if(NOT MSVC AND NOT (MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"))
    message(FATAL_ERROR "wxl-host is built with MSVC (Visual Studio 18) or clang for mingw-w64 (build.sh).")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WXL_HOST_ARCH x64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(WXL_HOST_ARCH x86)
else()
    message(FATAL_ERROR "unknown architecture (CMAKE_SIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P})")
endif()
message(STATUS "wxl-host: ${WXL_HOST_ARCH} tree")
# The installable package WarcraftXLHost (wxl_docs: host/package.md): protocol, capture, kernels and, in x86, settings.
include(WxlHostPackage)

# Vulkan is optional. OFF: neither tree has any Vulkan code (the renderer, the switch with its wxl-vulkan extension, volk, VMA,
# the shaders), DXC is not looked for, and the host runs with the client's Direct3D 9. The protocol is the same in both builds.
option(WXL_HOST_VULKAN "Build the Vulkan renderer and the switch (OFF: the host and the Direct3D 9 mode only)" ON)
message(STATUS "wxl-host: Vulkan ${WXL_HOST_VULKAN}")

# A DLL is named after its target with every compiler: the launcher loads wxl-host-engine64.dll by that name, where
# mingw-w64 would write libwxl-host-engine64.dll.
set(CMAKE_SHARED_LIBRARY_PREFIX "")

enable_testing()

add_subdirectory(deps)
add_subdirectory(protocol)
add_subdirectory(kernels)         # both trees: the variants per instruction set
add_subdirectory(terminal/link)   # both trees: the extension, the tests and the bench share it

# The x64 tree the x86 tree's integration tests and bench use (configure and build x64 first). Its programs sit
# in a Release folder with a multi-config generator (Visual Studio), directly in their folder otherwise (Ninja).
set(WXL_HOST_X64_BUILD_DIR "${CMAKE_SOURCE_DIR}/build/x64" CACHE PATH "The x64 tree's build folder, for the x86 tests and bench")
get_property(wxl_host_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(wxl_host_multi_config)
    set(wxl_host_x64_config "/Release")
else()
    set(wxl_host_x64_config "")
endif()
set(WXL_HOST_ENGINE_EXE "${WXL_HOST_X64_BUILD_DIR}/engine/app${wxl_host_x64_config}/wxl-host64.exe" CACHE FILEPATH
    "wxl-host64.exe used by the x86 tests and bench")
# The Vulkan plugin sits beside the engine (engine/plugins/vulkan); the x86 tests and bench load it into that engine.
set(WXL_HOST_VULKAN_PLUGIN "${WXL_HOST_X64_BUILD_DIR}/engine/app${wxl_host_x64_config}/wxl-host-vulkan64.dll" CACHE FILEPATH
    "wxl-host-vulkan64.dll used by the x86 tests and bench")

if(WXL_HOST_ARCH STREQUAL "x64")
    add_subdirectory(engine)
else()
    # The two x86 extensions: the terminal (wxl-host) and the Vulkan switch's in-game half (wxl-vulkan, only with Vulkan).
    add_subdirectory(settings)
    add_subdirectory(terminal)
    if(WXL_HOST_VULKAN)
        add_subdirectory(vulkan)
    endif()
endif()

wxl_host_package_install()

add_subdirectory(tests)
add_subdirectory(bench)
