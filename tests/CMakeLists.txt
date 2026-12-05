# Tests (ctest). The protocol and transport tests are built in both architectures: MSVC x86 and MSVC x64 check
# the layout written by the generator, and the rings, slots and arena run on both.
if(WXL_HOST_ARCH STREQUAL "x64")
    set(wxl_host_engine_exe "$<TARGET_FILE:wxl-host64>")
else()
    set(wxl_host_engine_exe "${WXL_HOST_ENGINE_EXE}")
endif()

# Every kernel variant this machine runs is compared with a reference, byte for byte; the objects built with an
# /arch above the base define nothing but the variants (ODR, kernels/OdrCheck.cmake).
wxl_host_add_test(wxl-host-kernels-tests-${WXL_HOST_ARCH} SOURCES kernels/KernelsTest.cpp LINK wxl-host-kernels wxl-host-dep-doctest STANDARD 20)
target_include_directories(wxl-host-kernels-tests-${WXL_HOST_ARCH} SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/deps/xxHash")
add_test(NAME wxl-host-kernels-odr-${WXL_HOST_ARCH}
    COMMAND "${CMAKE_COMMAND}" "-DOBJECTS=${PROJECT_BINARY_DIR}/kernels/arch-objects-$<CONFIG>.txt" "-DDUMPBIN=${WXL_HOST_DUMPBIN}"
            "-DNM=${WXL_HOST_NM}" -P "${PROJECT_SOURCE_DIR}/kernels/OdrCheck.cmake")

wxl_host_add_test(wxl-host-protocol-layout-${WXL_HOST_ARCH} SOURCES protocol/LayoutTest.cpp LINK wxl-host-protocol STANDARD 20)
wxl_host_add_test(wxl-host-transport-${WXL_HOST_ARCH} SOURCES protocol/TransportTest.cpp LINK wxl-host-protocol wxl-host-dep-doctest STANDARD 20)
# The native pass chunk (NativePass.hpp) and StreamControl v5, in both architectures.
wxl_host_add_test(wxl-host-native-pass-${WXL_HOST_ARCH} SOURCES protocol/NativePassTest.cpp
    protocol/NativeComputePassTest.cpp protocol/NativeFrameChunksTest.cpp LINK wxl-host-protocol wxl-host-dep-doctest STANDARD 20)

# The real engine, started by the real terminal link: handshake, calls, messages, the engine's death, no orphan.
add_executable(wxl-host-link-${WXL_HOST_ARCH} terminal/LinkTest.cpp)
target_link_libraries(wxl-host-link-${WXL_HOST_ARCH} PRIVATE wxl-host-terminal-link wxl-host-dep-doctest shell32)
wxl_host_target_options(wxl-host-link-${WXL_HOST_ARCH} STANDARD 20)
add_test(NAME wxl-host-link-${WXL_HOST_ARCH} COMMAND wxl-host-link-${WXL_HOST_ARCH} --engine "${wxl_host_engine_exe}")
if(WXL_HOST_ARCH STREQUAL "x64")
    add_dependencies(wxl-host-link-${WXL_HOST_ARCH} wxl-host64)
    wxl_host_add_test(wxl-host-engine-plan SOURCES engine/PlanTest.cpp LINK wxl-host-runtime wxl-host-dep-doctest)
    wxl_host_add_test(wxl-host-task-table SOURCES engine/TaskTableTest.cpp LINK wxl-host-runtime wxl-host-dep-doctest)
    wxl_host_add_test(wxl-host-foundation-tests SOURCES engine/AtomicFileTest.cpp LINK wxl-host-foundation wxl-host-dep-doctest)

    add_library(wxl-host-sample-plugin64 SHARED engine/SampleHostPlugin.cpp engine/SamplePluginFiles.cpp engine/SamplePluginScheduler.cpp)
    target_link_libraries(wxl-host-sample-plugin64 PRIVATE wxl-host-protocol)
    wxl_host_target_options(wxl-host-sample-plugin64)

    add_executable(wxl-host-plugin-tests engine/HostPluginTest.cpp)
    target_link_libraries(wxl-host-plugin-tests PRIVATE wxl-host-terminal-link wxl-host-dep-doctest)
    wxl_host_target_options(wxl-host-plugin-tests STANDARD 20)
    wxl_host_wide_main(wxl-host-plugin-tests)
    add_dependencies(wxl-host-plugin-tests wxl-host64 wxl-host-sample-plugin64)
    add_test(NAME wxl-host-plugin-tests COMMAND wxl-host-plugin-tests --engine "${wxl_host_engine_exe}"
        --plugin "$<TARGET_FILE:wxl-host-sample-plugin64>")
endif()

# The file calls through the real link and engine, on the game data named by WXL_HOST_TEST_GAME (skipped
# without it).
add_executable(wxl-host-files-link-${WXL_HOST_ARCH} terminal/FilesLinkTest.cpp)
target_link_libraries(wxl-host-files-link-${WXL_HOST_ARCH} PRIVATE wxl-host-terminal-link wxl-host-dep-doctest)
wxl_host_target_options(wxl-host-files-link-${WXL_HOST_ARCH} STANDARD 20)
add_test(NAME wxl-host-files-link-${WXL_HOST_ARCH} COMMAND wxl-host-files-link-${WXL_HOST_ARCH} --engine "${wxl_host_engine_exe}")
if(WXL_HOST_ARCH STREQUAL "x64")
    add_dependencies(wxl-host-files-link-${WXL_HOST_ARCH} wxl-host64)
endif()

# The log text helpers (a line is never cut without a trace) and the timing sample, in both architectures.
wxl_host_add_test(wxl-host-log-text-${WXL_HOST_ARCH} SOURCES protocol/LogTextTest.cpp LINK wxl-host-protocol wxl-host-dep-doctest STANDARD 20)

# The installable package (cmake/WxlHostPackage.cmake) installed into the build folder, then a consumer project outside the tree
# built against it alone: a dummy host plugin (x64) or extension (x86).
add_subdirectory(package)
