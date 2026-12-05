# The settings helper of the x86 extensions (the terminal here, the extensions built against the package): MultiSettings.hpp,
# header-only. It needs the WarcraftXL SDK where it is included.
add_library(wxl-host-multi-settings INTERFACE)
target_include_directories(wxl-host-multi-settings INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>")
target_compile_features(wxl-host-multi-settings INTERFACE cxx_std_20)

# The installable package (cmake/WxlHostPackage.cmake): WarcraftXLHost::settings, in the x86 tree only. The SDK is the consumer's.
wxl_host_package_target(wxl-host-multi-settings settings)
wxl_host_package_headers("${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/settings" wxl/host)
