# The terminal's end of the link, without the WarcraftXL SDK: built in both trees, so the extension (x86),
# the integration tests and LinkBench (x86 and x64) share it.
add_library(wxl-host-terminal-link STATIC src/TerminalLink.cpp)
target_include_directories(wxl-host-terminal-link PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(wxl-host-terminal-link PUBLIC wxl-host-protocol)
wxl_host_target_options(wxl-host-terminal-link STANDARD 20)
