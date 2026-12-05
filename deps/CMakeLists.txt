# Vendored third-party libraries (deps/README.md), as targets. Header-only ones exist in both trees;
# the compiled ones only in the x64 (engine) tree.

# --- Header-only, both architectures -------------------------------------------------------------------
add_library(wxl-host-dep-doctest INTERFACE)
target_include_directories(wxl-host-dep-doctest SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/doctest")

add_library(wxl-host-dep-nanobench INTERFACE)
target_include_directories(wxl-host-dep-nanobench SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/nanobench/include")

if(NOT WXL_HOST_ARCH STREQUAL "x64")
    return()
endif()

add_library(wxl-host-dep-unordered-dense INTERFACE)
target_include_directories(wxl-host-dep-unordered-dense SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/unordered_dense/include")

# --- Compiled, x64 only -------------------------------------------------------------------------------
function(wxl_host_dep_options target)
    set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    wxl_host_arch_flags(arch sse42)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W0 ${arch})
    else()
        target_compile_options(${target} PRIVATE -w ${arch})
    endif()
endfunction()

# libdeflate: the zlib sectors of the MPQ archives (wxl-host-assets, Inflate.hpp), decompression only. Its x86
# variants are picked at run time by its own cpuid (lib/x86/cpu_features.c).
add_library(wxl-host-dep-libdeflate STATIC libdeflate/lib/utils.c libdeflate/lib/adler32.c libdeflate/lib/deflate_decompress.c
            libdeflate/lib/zlib_decompress.c libdeflate/lib/x86/cpu_features.c)
target_include_directories(wxl-host-dep-libdeflate SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/libdeflate")
wxl_host_dep_options(wxl-host-dep-libdeflate)

# enkiTS, three priorities (its default).
add_library(wxl-host-dep-enkits STATIC enkiTS/src/TaskScheduler.cpp)
target_include_directories(wxl-host-dep-enkits SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/enkiTS/src")
target_compile_definitions(wxl-host-dep-enkits PUBLIC ENKITS_TASK_PRIORITIES_NUM=3)
set_target_properties(wxl-host-dep-enkits PROPERTIES CXX_STANDARD 17)
wxl_host_dep_options(wxl-host-dep-enkits)

# C sources (libdeflate).
enable_language(C)
