# Layer 1: platform, errors, log, memory, handles, hashing, maths, time.
wxl_host_add_library(wxl-host-foundation SOURCES src/AtomicFile.cpp src/BuildInfo.cpp src/Log.cpp LINK wxl-host-protocol)
