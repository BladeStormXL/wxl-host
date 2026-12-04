# Layer 2: scheduler (enkiTS), threads, topology and the thread plan, frame, system life cycle.
wxl_host_add_library(wxl-host-runtime SOURCES src/Topology.cpp src/Scheduler.cpp src/Storage.cpp LINK wxl-host-foundation wxl-host-dep-enkits)
