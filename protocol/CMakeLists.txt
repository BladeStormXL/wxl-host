# Layer 0: the protocol and the transport, header-only, compiled as is by the terminal (x86) and the engine (x64).
add_library(wxl-host-protocol INTERFACE)
target_include_directories(wxl-host-protocol INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>")
target_compile_features(wxl-host-protocol INTERFACE cxx_std_20)
target_link_libraries(wxl-host-protocol INTERFACE advapi32)

# The capture format (wxl/host/capture/): header-only, each header includes only its siblings, so a consumer links it without the
# protocol. It sits in the protocol's include folder and is a target of its own so that a tool that only reads or writes captures says so.
add_library(wxl-host-capture INTERFACE)
target_include_directories(wxl-host-capture INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>")
target_compile_features(wxl-host-capture INTERFACE cxx_std_20)

# The installable package (cmake/WxlHostPackage.cmake): WarcraftXLHost::protocol and WarcraftXLHost::capture, in both trees.
wxl_host_package_target(wxl-host-protocol protocol)
wxl_host_package_target(wxl-host-capture capture)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/HostPluginApi.h" DESTINATION include/wxl)
wxl_host_package_headers("${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/protocol" wxl/host)
wxl_host_package_headers("${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/transport" wxl/host)
wxl_host_package_headers("${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/cpu" wxl/host)
wxl_host_package_headers("${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/capture" wxl/host)

# The generator (LuaJIT). The generated header is committed: the target rewrites it, the test checks it is current.
find_program(WXL_HOST_LUAJIT NAMES luajit)
set(wxl_host_schema "${CMAKE_CURRENT_SOURCE_DIR}/schema/protocol.lua")
set(wxl_host_generator "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_protocol.lua")
set(wxl_host_generated "${CMAKE_CURRENT_SOURCE_DIR}/include/wxl/host/protocol/Protocol.gen.hpp")
if(WXL_HOST_LUAJIT)
    add_custom_target(wxl-host-protocol-generate
        COMMAND "${WXL_HOST_LUAJIT}" "${wxl_host_generator}" "${wxl_host_schema}" "${wxl_host_generated}"
        COMMENT "Generating Protocol.gen.hpp from schema/protocol.lua"
        VERBATIM)
    add_test(NAME wxl-host-protocol-up-to-date
        COMMAND "${WXL_HOST_LUAJIT}" "${wxl_host_generator}" "${wxl_host_schema}" "${wxl_host_generated}" --check)
else()
    message(WARNING "luajit not found: no wxl-host-protocol-generate target and no wxl-host-protocol-up-to-date test")
endif()
