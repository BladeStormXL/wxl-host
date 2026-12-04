# The settings helper both x86 extensions (wxl-host and wxl-vulkan) use: MultiSettings.hpp, header-only. It needs the
# WarcraftXL SDK where it is included.
add_library(wxl-host-multi-settings INTERFACE)
target_include_directories(wxl-host-multi-settings INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
