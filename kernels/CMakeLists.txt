# Kernels with one variant per instruction set, chosen once at start (Kernels.hpp, README.md). Built in both
# trees: the terminal (x86) and the engine (x64) link the same library.
#
# Each variant is a unit of its own, compiled with its /arch, in an object library per level; nothing else of the
# program gets that /arch. A variant's unit includes only Variants.hpp (declarations), the C headers and the
# intrinsics, and keeps every helper static: an inline function emitted there with AVX2 code could be the copy the
# linker keeps for every caller (ODR), and crash a machine without AVX2. The wxl-host-kernels-odr test reads the objects
# and fails on any external symbol they define besides the variants themselves.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(/arch:SSE4.2 WXL_HOST_ARCH_FLAG_SSE42)
check_cxx_compiler_flag(/arch:AVX2 WXL_HOST_ARCH_FLAG_AVX2)
check_cxx_compiler_flag(/arch:AVX512 WXL_HOST_ARCH_FLAG_AVX512)
if(NOT WXL_HOST_ARCH_FLAG_AVX2 OR NOT WXL_HOST_ARCH_FLAG_AVX512)
    message(FATAL_ERROR "the kernels need MSVC's /arch:AVX2 and /arch:AVX512")
endif()

function(wxl_host_kernel_level name arch)
    add_library(${name} OBJECT ${ARGN})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_include_directories(${name} SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/deps/xxHash")
    wxl_host_target_options(${name} STANDARD 20)
    if(arch)
        target_compile_options(${name} PRIVATE ${arch})
    endif()
endfunction()

wxl_host_kernel_level(wxl-host-kernels-sse2 "" src/Hash64Sse2.cpp src/Crc32cSse2.cpp src/CopyStreamSse2.cpp src/CullFrustumScalar.cpp src/CullFrustumSse2.cpp)
if(WXL_HOST_ARCH_FLAG_SSE42)
    wxl_host_kernel_level(wxl-host-kernels-sse42 /arch:SSE4.2 src/Crc32cSse42.cpp)
else()
    # The CRC32 intrinsic compiles without /arch in MSVC; only the code around it stays SSE2.
    wxl_host_kernel_level(wxl-host-kernels-sse42 "" src/Crc32cSse42.cpp)
endif()
wxl_host_kernel_level(wxl-host-kernels-avx2 /arch:AVX2 src/Hash64Avx2.cpp src/CopyStreamAvx2.cpp src/CullFrustumAvx2.cpp)
wxl_host_kernel_level(wxl-host-kernels-avx512 /arch:AVX512 src/Hash64Avx512.cpp src/CopyStreamAvx512.cpp src/CullFrustumAvx512.cpp)

add_library(wxl-host-kernels STATIC src/Kernels.cpp
    $<TARGET_OBJECTS:wxl-host-kernels-sse2> $<TARGET_OBJECTS:wxl-host-kernels-sse42>
    $<TARGET_OBJECTS:wxl-host-kernels-avx2> $<TARGET_OBJECTS:wxl-host-kernels-avx512>)
target_include_directories(wxl-host-kernels PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(wxl-host-kernels PUBLIC wxl-host-protocol)
wxl_host_target_options(wxl-host-kernels STANDARD 20)

# The objects built with an /arch above the base, for the wxl-host-kernels-odr test (tests/CMakeLists.txt).
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/arch-objects-$<CONFIG>.txt"
     CONTENT "$<TARGET_OBJECTS:wxl-host-kernels-sse42>;$<TARGET_OBJECTS:wxl-host-kernels-avx2>;$<TARGET_OBJECTS:wxl-host-kernels-avx512>")
get_filename_component(wxl_host_msvc_bin "${CMAKE_LINKER}" DIRECTORY)
find_program(WXL_HOST_DUMPBIN dumpbin HINTS "${wxl_host_msvc_bin}" NO_DEFAULT_PATH)
find_program(WXL_HOST_DUMPBIN dumpbin)
