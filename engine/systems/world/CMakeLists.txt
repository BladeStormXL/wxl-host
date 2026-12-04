# engine/systems/world (layer 3): EnTT-backed ECS registry with 32-bit generational handles
# matching wxl::host::protocol::Handle (20-bit index + 12-bit generation), parent->child Attachment hierarchy,
# batched x86->x64 command ingestion, and 64-byte aligned BoundsSoA ready for SIMD culling.

wxl_host_add_library(wxl-host-world
    SOURCES
        src/WorldRegistry.cpp
        src/Culling.cpp
        src/AdtTile.cpp
    LINK
        wxl-host-dep-entt
        wxl-host-kernels
        wxl-host-protocol)
target_compile_definitions(wxl-host-world PRIVATE UNICODE _UNICODE)

wxl_host_add_test(wxl-host-world-tests
    SOURCES
        ${PROJECT_SOURCE_DIR}/tests/world/WorldRegistryTest.cpp
        ${PROJECT_SOURCE_DIR}/tests/world/CullingTest.cpp
        ${PROJECT_SOURCE_DIR}/tests/world/CullingParallelTest.cpp
        ${PROJECT_SOURCE_DIR}/tests/world/AdtTileTest.cpp
    LINK wxl-host-world wxl-host-runtime wxl-host-dep-doctest)
