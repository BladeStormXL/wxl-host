# Layer 4: protocol messages -> subsystem calls (wxl_docs: host/gateway.md): the host's side of the Vulkan switch and of the client's
# files. The switch's gateway is split by role (GxSwitchGateway.hpp lists the files).
set(wxl_host_gateway_switch src/GxSwitchGateway.cpp src/switch/SwitchSession.cpp src/switch/SwitchRing.cpp src/switch/SwitchStats.cpp
    src/switch/SwitchStatus.cpp)
wxl_host_add_library(wxl-host-gateway SOURCES src/FilesGateway.cpp src/FilesStats.cpp src/PluginHost.cpp ${wxl_host_gateway_switch} LINK wxl-host-link wxl-host-runtime wxl-host-assets wxl-host-render wxl-host-foundation psapi)
