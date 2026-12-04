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

# EnTT: ECS registry (sparse-sets, 20-bit index + 12-bit version 32-bit entities matching wxl::host::protocol::Handle).
add_library(wxl-host-dep-entt INTERFACE)
target_include_directories(wxl-host-dep-entt SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/entt/include")

# DirectXMath: the SSE4 path is only derived from AVX by DirectXMath.h (lines 45-85), so the engine's
# /arch:SSE4.2 base asks for it explicitly (wxl_docs: host/architecture/instruction-sets.md#baseline-and-floor).
add_library(wxl-host-dep-directxmath INTERFACE)
target_include_directories(wxl-host-dep-directxmath SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/DirectXMath/Inc")
target_compile_definitions(wxl-host-dep-directxmath INTERFACE _XM_SSE4_INTRINSICS_)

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

# xxHash, with its runtime dispatch (scalar, SSE2, AVX2, AVX-512 picked by cpuid).
add_library(wxl-host-dep-xxhash STATIC xxHash/xxhash.c xxHash/xxh_x86dispatch.c)
target_include_directories(wxl-host-dep-xxhash SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/xxHash")
wxl_host_dep_options(wxl-host-dep-xxhash)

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

# Tracy client, on demand: nothing is recorded until a viewer connects. Localhost only and no
# broadcast, so no firewall prompt; our crash handler, not Tracy's; the timer falls back when the TSC is not
# invariant instead of exiting (Tracy manual v0.14.1, "TRACY_TIMER_FALLBACK").
option(WXL_HOST_TRACY "Build the Tracy client into the engine (on demand)" ON)
add_library(wxl-host-dep-tracy STATIC tracy/public/TracyClient.cpp)
target_include_directories(wxl-host-dep-tracy SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tracy/public")
if(WXL_HOST_TRACY)
    target_compile_definitions(wxl-host-dep-tracy PUBLIC TRACY_ENABLE TRACY_ON_DEMAND TRACY_ONLY_LOCALHOST TRACY_NO_BROADCAST
                               TRACY_NO_CRASH_HANDLER TRACY_TIMER_FALLBACK TRACY_NO_SYSTEM_TRACING)
endif()
wxl_host_dep_options(wxl-host-dep-tracy)

# mimalloc, static. new/delete are replaced in the engine executable (mimalloc-new-delete.h); malloc is not
# overridden (no redirect DLL). MI_OPT_ARCH stays OFF so the build machine's CPU is not targeted.
set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MI_OPT_ARCH OFF CACHE BOOL "" FORCE)
set(MI_INSTALL_TOPLEVEL OFF CACHE BOOL "" FORCE)
add_subdirectory(mimalloc EXCLUDE_FROM_ALL)
set_target_properties(mimalloc-static PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_library(wxl-host-dep-mimalloc ALIAS mimalloc-static)

# C sources (xxHash, libdeflate, volk).
enable_language(C)

# Vulkan (wxl_docs: host/vulkan-design/libraries.md): the headers, volk (the loader found at run time: the engine starts on a
# machine without Vulkan and says so) and the Vulkan Memory Allocator, pinned to tested releases. Not defined when the
# build has no Vulkan (WXL_HOST_VULKAN OFF).
if(WXL_HOST_VULKAN)
    add_library(wxl-host-dep-vulkan-headers INTERFACE)
    target_include_directories(wxl-host-dep-vulkan-headers SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Vulkan-Headers/include")
    target_compile_definitions(wxl-host-dep-vulkan-headers INTERFACE VK_USE_PLATFORM_WIN32_KHR)

    add_library(wxl-host-dep-volk STATIC volk/volk.c)
    target_include_directories(wxl-host-dep-volk SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/volk")
    target_link_libraries(wxl-host-dep-volk PUBLIC wxl-host-dep-vulkan-headers)
    target_compile_definitions(wxl-host-dep-volk PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    # Device entry points live in each device's table (volk's VolkDeviceTable): their global prototypes are hidden from
    # our code, so calling one by mistake does not compile (a global device call crashes).
    target_compile_definitions(wxl-host-dep-volk INTERFACE VOLK_NO_DEVICE_PROTOTYPES)
    wxl_host_dep_options(wxl-host-dep-volk)

    add_library(wxl-host-dep-vma INTERFACE)
    target_include_directories(wxl-host-dep-vma SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/VulkanMemoryAllocator/include")
    target_link_libraries(wxl-host-dep-vma INTERFACE wxl-host-dep-volk)

    add_library(wxl-host-dep-spirv-headers INTERFACE)
    target_include_directories(wxl-host-dep-spirv-headers SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/spirv-headers/include")
endif()
