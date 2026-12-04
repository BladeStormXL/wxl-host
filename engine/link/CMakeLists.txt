# Layer 2: the engine's end of the transport (section, rings, wake-up, synchronous slots, arena, heartbeat, watch).
# It reads the thread plan of wxl-host-runtime (spare cores, power) to choose the spin level.
wxl_host_add_library(wxl-host-link SOURCES src/EngineLink.cpp LINK wxl-host-foundation wxl-host-runtime wxl-host-protocol)
