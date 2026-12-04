# Layer 4: protocol messages -> subsystem calls (wxl_docs: host/gateway.md): the host's side of the client's files and of
# the plugins. The plugin host is split by role (PluginHost.hpp lists the files).
set(wxl_host_gateway_sources src/FilesCalls.cpp src/FilesGateway.cpp src/FilesStats.cpp src/PluginFiles.cpp src/PluginHost.cpp
    src/PluginHostApi.cpp src/PluginScheduler.cpp src/PluginSettings.cpp src/PluginSlots.cpp)
set(wxl_host_gateway_link wxl-host-link wxl-host-runtime wxl-host-assets wxl-host-foundation psapi)
wxl_host_add_library(wxl-host-gateway SOURCES ${wxl_host_gateway_sources} LINK ${wxl_host_gateway_link})
