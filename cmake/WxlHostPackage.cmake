# The installable package WarcraftXLHost: the headers and libraries an x64 host plugin and an x86 extension build against from outside
# this tree (wxl_docs: host/package.md). Needs WXL_HOST_ARCH (the root CMakeLists.txt).
#
# One install prefix holds both architectures. The headers are shared; each architecture's tree installs its own libraries
# (lib/<arch>/) and its own export file (WarcraftXLHostTargets-<arch>.cmake), and both install the same package config, which picks the
# export file that matches the consumer's pointer size.
#
# The targets of this tree stay under their own names; each one also gets the alias WarcraftXLHost::<name>, the name a consumer sees
# once the package is found, so the CMake of a plugin or an extension is the same in and out of this tree.

set(WXL_HOST_PACKAGE_VERSION ${PROJECT_VERSION})
set(WXL_HOST_PACKAGE_SDK_VERSION 1.2)
set(WXL_HOST_PACKAGE_LIB_DIR "lib/${WXL_HOST_ARCH}")
set(WXL_HOST_PACKAGE_CMAKE_DIR "lib/cmake/WarcraftXLHost")

# wxl_host_package_target(<target> <name>): the target joins the export set as WarcraftXLHost::<name> and gets that alias in this tree.
function(wxl_host_package_target target name)
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${name})
    add_library(WarcraftXLHost::${name} ALIAS ${target})
    install(TARGETS ${target} EXPORT WarcraftXLHostTargets ARCHIVE DESTINATION "${WXL_HOST_PACKAGE_LIB_DIR}")
endfunction()

# wxl_host_package_headers(<directory> <destination>): the headers of <directory> go to <prefix>/include/<destination>.
function(wxl_host_package_headers directory destination)
    install(DIRECTORY "${directory}" DESTINATION "include/${destination}" FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")
endfunction()

# wxl_host_package_install(): the export file of this architecture, the package config and its version file.
function(wxl_host_package_install)
    include(CMakePackageConfigHelpers)
    install(EXPORT WarcraftXLHostTargets
        FILE "WarcraftXLHostTargets-${WXL_HOST_ARCH}.cmake"
        NAMESPACE WarcraftXLHost::
        DESTINATION "${WXL_HOST_PACKAGE_CMAKE_DIR}")

    configure_package_config_file("${PROJECT_SOURCE_DIR}/cmake/WarcraftXLHostConfig.cmake.in"
        "${PROJECT_BINARY_DIR}/WarcraftXLHostConfig.cmake"
        INSTALL_DESTINATION "${WXL_HOST_PACKAGE_CMAKE_DIR}")
    # The version file does not look at the pointer size: the config does, per architecture.
    write_basic_package_version_file("${PROJECT_BINARY_DIR}/WarcraftXLHostConfigVersion.cmake"
        VERSION ${WXL_HOST_PACKAGE_VERSION}
        COMPATIBILITY SameMajorVersion
        ARCH_INDEPENDENT)
    install(FILES "${PROJECT_BINARY_DIR}/WarcraftXLHostConfig.cmake" "${PROJECT_BINARY_DIR}/WarcraftXLHostConfigVersion.cmake"
        DESTINATION "${WXL_HOST_PACKAGE_CMAKE_DIR}")
endfunction()
