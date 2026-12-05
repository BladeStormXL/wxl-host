# Run by ctest (tests/package/CMakeLists.txt) with cmake -P: install, then configure and build the consumer against the prefix.
cmake_minimum_required(VERSION 3.25)

foreach(required TREE PREFIX WORK SOURCE ARCH GENERATOR)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "wxl-host-package: -D${required}= is missing")
    endif()
endforeach()
if(NOT CONFIG)
    set(CONFIG Release)
endif()

# Runs one command. On failure it stops with what the command printed, unless <skip_pattern> matches that output: the toolchain
# cannot do the step, which is reported as a skip (the caller sees wxl_host_package_skipped).
function(wxl_host_package_run step skip_pattern)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(result EQUAL 0)
        return()
    endif()
    if(skip_pattern AND "${out}\n${err}" MATCHES "${skip_pattern}")
        message(STATUS "wxl-host-package: skipped (${step}: the toolchain cannot build a project of its own)\n${err}")
        set(wxl_host_package_skipped TRUE PARENT_SCOPE)
        return()
    endif()
    message(FATAL_ERROR "wxl-host-package: ${step} failed (${result})\n${out}\n${err}")
endfunction()

# 1. Install the tree's package into a prefix of its own.
file(REMOVE_RECURSE "${PREFIX}" "${WORK}")
wxl_host_package_run("install" "" "${CMAKE_COMMAND}" --install "${TREE}" --prefix "${PREFIX}" --config "${CONFIG}")
foreach(expected
        include/wxl/HostPluginApi.h
        include/wxl/host/protocol/VulkanOpcodes.hpp
        include/wxl/host/capture/Format.hpp
        include/wxl/host/capture/NativeFrameBlock.hpp
        include/wxl/host/capture/NativeM2.hpp
        include/wxl/host/capture/NativeM2Encoding.hpp
        include/wxl/host/capture/NativeM2Instances.hpp
        include/wxl/host/capture/NativeM2SlotState.hpp
        include/wxl/host/capture/NativePass.hpp
        include/wxl/host/capture/NativeSceneData.hpp
        include/wxl/host/kernels/Kernels.hpp
        include/wxl/host/terminal/TerminalLink.hpp
        lib/cmake/WarcraftXLHost/WarcraftXLHostConfig.cmake
        lib/cmake/WarcraftXLHost/WarcraftXLHostConfigVersion.cmake
        lib/cmake/WarcraftXLHost/WarcraftXLHostTargets-${ARCH}.cmake)
    if(NOT EXISTS "${PREFIX}/${expected}")
        message(FATAL_ERROR "wxl-host-package: the install has no ${expected}")
    endif()
endforeach()
if(ARCH STREQUAL "x86" AND NOT EXISTS "${PREFIX}/include/wxl/host/settings/MultiSettings.hpp")
    message(FATAL_ERROR "wxl-host-package: the x86 install has no wxl/host/settings/MultiSettings.hpp")
endif()

# 2. Configure the consumer with the tree's toolchain. The package is found through the prefix; the SDK (x86) comes from the
# tree's own prefix path. The search path goes in an initial cache file, which keeps its list separators.
string(REPLACE "|" ";" prefix_path "${PREFIX_PATH}")
# Forward slashes: a Windows path's backslashes would be escapes in the file written below.
file(TO_CMAKE_PATH "${prefix_path}" prefix_path)
set(initial_cache "${WORK}-init.cmake")
file(WRITE "${initial_cache}" "set(CMAKE_PREFIX_PATH \"${PREFIX};${prefix_path}\" CACHE STRING \"\")\n")
set(configure "${CMAKE_COMMAND}" -S "${SOURCE}" -B "${WORK}" -G "${GENERATOR}" -C "${initial_cache}")
if(PLATFORM)
    list(APPEND configure -A "${PLATFORM}")
endif()
if(TOOLSET)
    list(APPEND configure -T "${TOOLSET}")
endif()
if(TOOLCHAIN)
    list(APPEND configure "-DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN}")
endif()
if(MAKE_PROGRAM)
    list(APPEND configure "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
endif()
list(APPEND configure "-DCMAKE_BUILD_TYPE=${CONFIG}")

set(wxl_host_package_skipped FALSE)
wxl_host_package_run("configure"
    "No CMAKE_CXX_COMPILER could be found|is not able to compile a simple test program|unable to find a build program|could not find any instance of Visual Studio|does not support platform specification"
    ${configure})
if(wxl_host_package_skipped)
    return()
endif()

# 3. Build it.
wxl_host_package_run("build" "" "${CMAKE_COMMAND}" --build "${WORK}" --config "${CONFIG}")

# 4. The x64 plugin has to export the host's entry point.
if(ARCH STREQUAL "x64")
    file(GLOB_RECURSE plugin "${WORK}/*wxl-host-package-plugin64.dll")
    if(NOT plugin)
        message(FATAL_ERROR "wxl-host-package: the consumer's plugin was not built")
    endif()
    list(GET plugin 0 plugin)
    file(READ "${plugin}" bytes HEX)
    string(HEX "WXL_HostPluginEntry" entry)
    string(FIND "${bytes}" "${entry}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "wxl-host-package: ${plugin} does not export WXL_HostPluginEntry")
    endif()
endif()
message(STATUS "wxl-host-package: ${ARCH} consumer built against the installed package")
