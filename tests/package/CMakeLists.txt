# The package check: installs this tree's WarcraftXLHost package into a prefix under the build folder, then configures and builds a
# consumer project (consumer/) outside the tree against that prefix alone: a dummy x64 host plugin in the x64 tree, a dummy x86
# extension in the x86 tree. The tree has to be built first (the install copies its libraries). The check says "skipped" when the
# toolchain cannot configure a project of its own, and fails on anything else.
#
# Values with a list separator are passed with '|' in place of ';'.
string(REPLACE ";" "|" wxl_host_package_prefix_path "${CMAKE_PREFIX_PATH}")
add_test(NAME wxl-host-package-${WXL_HOST_ARCH}
    COMMAND "${CMAKE_COMMAND}"
        "-DTREE=${PROJECT_BINARY_DIR}"
        "-DPREFIX=${CMAKE_CURRENT_BINARY_DIR}/prefix"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/consumer"
        "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-DARCH=${WXL_HOST_ARCH}"
        "-DCONFIG=$<CONFIG>"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DPLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DTOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        "-DTOOLCHAIN=${CMAKE_TOOLCHAIN_FILE}"
        "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        "-DPREFIX_PATH=${wxl_host_package_prefix_path}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/PackageCheck.cmake")
set_tests_properties(wxl-host-package-${WXL_HOST_ARCH} PROPERTIES SKIP_REGULAR_EXPRESSION "wxl-host-package: skipped")
