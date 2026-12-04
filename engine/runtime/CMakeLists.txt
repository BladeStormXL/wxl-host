# Layer 2: scheduler (enkiTS) and its task-set table, threads, topology and the thread plan, frame, system life cycle.
wxl_host_add_library(wxl-host-runtime SOURCES src/Topology.cpp src/Scheduler.cpp src/Storage.cpp src/TaskSets.cpp LINK wxl-host-foundation wxl-host-protocol wxl-host-dep-enkits)
