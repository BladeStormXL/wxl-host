# LinkBench: the real terminal link against the real engine, in both trees (x86 is the real pairing).
add_executable(wxl-host-link-bench-${WXL_HOST_ARCH} LinkBench.cpp)
target_link_libraries(wxl-host-link-bench-${WXL_HOST_ARCH} PRIVATE wxl-host-terminal-link)
wxl_host_target_options(wxl-host-link-bench-${WXL_HOST_ARCH} STANDARD 20)

# KernelsBench: each kernel's variants timed, in both trees.
add_executable(wxl-host-kernels-bench-${WXL_HOST_ARCH} KernelsBench.cpp)
target_link_libraries(wxl-host-kernels-bench-${WXL_HOST_ARCH} PRIVATE wxl-host-kernels wxl-host-dep-nanobench)
target_include_directories(wxl-host-kernels-bench-${WXL_HOST_ARCH} SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/deps/xxHash")
wxl_host_target_options(wxl-host-kernels-bench-${WXL_HOST_ARCH} STANDARD 20)
if(WXL_HOST_ARCH STREQUAL "x86")
    wxl_host_large_address_aware(wxl-host-kernels-bench-${WXL_HOST_ARCH})
endif()

# FilesReplay: a file trace played again through the real link and engine, against the game folder.
add_executable(wxl-host-files-replay-${WXL_HOST_ARCH} FilesReplay.cpp FilesReplayTrace.cpp)
target_link_libraries(wxl-host-files-replay-${WXL_HOST_ARCH} PRIVATE wxl-host-terminal-link)
wxl_host_target_options(wxl-host-files-replay-${WXL_HOST_ARCH} STANDARD 20)

# FilesCheck: the engine's file lookups against Storm's, on the game folder, outside the game.
if(WXL_HOST_ARCH STREQUAL "x64")
    add_executable(wxl-host-files-check FilesCheck.cpp)
    target_link_libraries(wxl-host-files-check PRIVATE wxl-host-assets wxl-host-protocol)
    wxl_host_target_options(wxl-host-files-check)
    wxl_host_wide_main(wxl-host-files-check)
    target_compile_definitions(wxl-host-files-check PRIVATE UNICODE _UNICODE)

    # InflateBench: the zlib sectors of the game's archives through zlib and libdeflate, checked and timed.
    add_executable(wxl-host-inflate-bench InflateBench.cpp)
    target_link_libraries(wxl-host-inflate-bench PRIVATE wxl-host-assets)
    wxl_host_target_options(wxl-host-inflate-bench)
    wxl_host_wide_main(wxl-host-inflate-bench)
    target_compile_definitions(wxl-host-inflate-bench PRIVATE UNICODE _UNICODE)
endif()
