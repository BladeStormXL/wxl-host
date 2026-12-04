# engine/systems/animation (layer 3): native x64 multithreaded M2 animation engine.
# Pure CPU (zero Vulkan/render dependency): M2 math & GPU BoneMat3x4 ABI, track evaluation (inline & external .anim,
# global sequences, alias resolution, smoothstep cross-fades), full unlimited-bone skeleton hierarchy solver
# (IgnoreParent*, Spherical/Cylindrical billboards, FaceBones/Follow overrides, procedural wind sway),
# PFDC physics/pendulum chain solver, and lock-free batch animation system over the host scheduler table with distance LOD throttling.

wxl_host_add_library(wxl-host-animation
    SOURCES
        src/M2TrackEval.cpp
        src/M2MaterialEval.cpp
        src/M2SkeletonSolver.cpp
        src/M2PhysicsSolver.cpp
        src/M2AnimationSystem.cpp
    LINK
        wxl-host-assets
        wxl-host-dep-unordered-dense
        wxl-host-protocol)
target_compile_definitions(wxl-host-animation PRIVATE UNICODE _UNICODE)

wxl_host_add_test(wxl-host-animation-tests
    SOURCES
        ${PROJECT_SOURCE_DIR}/tests/animation/M2AnimationTest.cpp
        ${PROJECT_SOURCE_DIR}/tests/animation/M2AnimationBatchTest.cpp
    LINK
        wxl-host-animation
        wxl-host-runtime
        wxl-host-dep-doctest)
target_compile_definitions(wxl-host-animation-tests PRIVATE UNICODE _UNICODE)
