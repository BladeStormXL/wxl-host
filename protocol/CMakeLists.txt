# Layer 0: the protocol and the transport, header-only, compiled as is by the terminal (x86) and the engine (x64).
add_library(wxl-host-protocol INTERFACE)
target_include_directories(wxl-host-protocol INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(wxl-host-protocol INTERFACE cxx_std_20)
target_link_libraries(wxl-host-protocol INTERFACE advapi32)

# The generator (LuaJIT). The generated header is committed: the target rewrites it, the test checks it is current.
find_program(WXL_HOST_LUAJIT NAMES luajit HINTS "E:/World of Warcraft/Tools/lua/bin")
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
