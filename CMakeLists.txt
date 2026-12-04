# wxl-host: the x64 engine and its x86 terminal, in one repository.
#
# A build tree targets only one architecture (MSVC):
#   -A x64   -> the engine (engine/), the protocol and their tests;
#   -A Win32 -> the terminal (terminal/, the WarcraftXL extension), the protocol and its tests.
# The presets of CMakePresets.json build both. See ARCHITECTURE.md.
cmake_minimum_required(VERSION 3.25)
# MSVC_RUNTIME_CHECKS (CMake 4.0): the engine's launcher, without a C runtime, takes no /RTC checks.
if(POLICY CMP0184)
    cmake_policy(SET CMP0184 NEW)
endif()
project(wxl-host VERSION 0.0.1 LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(WxlHostTargets)

if(NOT MSVC)
    message(FATAL_ERROR "wxl-host is built with MSVC (Visual Studio 18).")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WXL_HOST_ARCH x64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(WXL_HOST_ARCH x86)
else()
    message(FATAL_ERROR "unknown architecture (CMAKE_SIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P})")
endif()
message(STATUS "wxl-host: ${WXL_HOST_ARCH} tree")

enable_testing()

add_subdirectory(deps)
add_subdirectory(protocol)
add_subdirectory(kernels)         # both trees: the variants per instruction set
add_subdirectory(terminal/link)   # both trees: the extension, the tests and the bench share it

# The engine the x86 tree's integration tests and bench start: the x64 tree's build (configure and build x64 first).
set(WXL_HOST_ENGINE_EXE "${CMAKE_SOURCE_DIR}/build/x64/engine/app/Release/wxl-host64.exe" CACHE FILEPATH
    "wxl-host64.exe used by the x86 tests and bench")

if(WXL_HOST_ARCH STREQUAL "x64")
    add_subdirectory(engine)
else()
    add_subdirectory(terminal)
endif()

add_subdirectory(tests)
add_subdirectory(bench)
