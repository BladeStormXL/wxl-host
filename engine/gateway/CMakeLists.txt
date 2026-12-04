# Layer 4: protocol messages -> subsystem calls (wxl_docs: host/gateway.md): the host's side of the client's files and of
# the plugins and, in a build with Vulkan, of the Vulkan switch. The plugin host is split by role (PluginHost.hpp lists
# the files); the switch's gateway too (GxSwitchGateway.hpp).
set(wxl_host_gateway_sources src/FilesGateway.cpp src/FilesStats.cpp src/PluginFiles.cpp src/PluginHost.cpp
    src/PluginHostApi.cpp src/PluginScheduler.cpp src/PluginSettings.cpp src/PluginSlots.cpp)
set(wxl_host_gateway_link wxl-host-link wxl-host-runtime wxl-host-assets wxl-host-foundation psapi)
if(WXL_HOST_VULKAN)
    list(APPEND wxl_host_gateway_sources src/GxSwitchGateway.cpp src/switch/SwitchSession.cpp src/switch/SwitchRing.cpp
         src/switch/SwitchStats.cpp src/switch/SwitchStatus.cpp)
    list(APPEND wxl_host_gateway_link wxl-host-render)
endif()
wxl_host_add_library(wxl-host-gateway SOURCES ${wxl_host_gateway_sources} LINK ${wxl_host_gateway_link})
