# engine/systems/assets (layer 3): the game files. The archive chain of the client's Data folder (MPQ through
# StormLib, folders named like archives read loose), one merged index of every path, reads from any thread.
# See wxl_docs: host/assets.md.
include(${PROJECT_SOURCE_DIR}/deps/StormLib.cmake)

# Header-only dependencies, defined here until deps/CMakeLists.txt defines them.
if(NOT TARGET wxl-host-dep-unordered-dense)
    add_library(wxl-host-dep-unordered-dense INTERFACE)
    target_include_directories(wxl-host-dep-unordered-dense SYSTEM INTERFACE "${PROJECT_SOURCE_DIR}/deps/unordered_dense/include")
endif()
if(NOT TARGET wxl-host-dep-doctest)
    add_library(wxl-host-dep-doctest INTERFACE)
    target_include_directories(wxl-host-dep-doctest SYSTEM INTERFACE "${PROJECT_SOURCE_DIR}/deps/doctest")
endif()

wxl_host_add_library(wxl-host-assets
    SOURCES
        src/Core.cpp
        src/ClientFiles.cpp
        src/ClientFilesChain.cpp
        src/ClientFilesDiagnosis.cpp
        src/ClientFilesLookup.cpp
        src/ArchiveChain.cpp
        src/FileSystem.cpp
        src/m2/M2ModelParser.cpp
        src/m2/M2SkinParser.cpp
        src/m2/M2SkelAnimParser.cpp
        src/Path.cpp
        src/Internal/ChainMount.cpp
        src/Internal/DiskHash.cpp
        src/Internal/DiskReads.cpp
        src/Internal/FileIndex.cpp
        src/Internal/HandlePool.cpp
        src/Internal/Inflate.cpp
        src/Internal/LooseFolder.cpp
        src/Internal/MountedChain.cpp
        src/Internal/MpqArchive.cpp
        src/Internal/MpqHeader.cpp
        src/Internal/Win32Files.cpp
    LINK
        wxl-host-dep-unordered-dense)
# libdeflate inflates the zlib sectors in place of StormLib's zlib (Inflate.hpp).
target_link_libraries(wxl-host-assets PRIVATE wxl-host-dep-stormlib wxl-host-dep-libdeflate psapi)
# StormLib takes wide paths (TCHAR is wchar_t on both sides).
target_compile_definitions(wxl-host-assets PRIVATE UNICODE _UNICODE)

# Tests: tests/assets. TinyMpq.hpp compresses with the zlib bundled in StormLib; the tests that look inside
# (handle pool, loose folders) see src/.
set(wxl_host_assets_tests ${PROJECT_SOURCE_DIR}/tests/assets)
wxl_host_add_test(wxl-host-assets-tests
    SOURCES
        ${wxl_host_assets_tests}/TestMain.cpp
        ${wxl_host_assets_tests}/ArchiveChainTest.cpp
        ${wxl_host_assets_tests}/ClientFilesTest.cpp
        ${wxl_host_assets_tests}/ClientRangesTest.cpp
        ${wxl_host_assets_tests}/HandlePoolTest.cpp
        ${wxl_host_assets_tests}/HostileArchiveTest.cpp
        ${wxl_host_assets_tests}/InflateTest.cpp
        ${wxl_host_assets_tests}/LooseFolderTest.cpp
        ${wxl_host_assets_tests}/M2AssetTest.cpp
        ${wxl_host_assets_tests}/PathTest.cpp
        ${wxl_host_assets_tests}/MountTest.cpp
        ${wxl_host_assets_tests}/MutatedArchiveTest.cpp
        ${wxl_host_assets_tests}/RangeReadTest.cpp
        ${wxl_host_assets_tests}/RealDataTest.cpp
    LINK
        wxl-host-assets wxl-host-dep-doctest wxl-host-dep-stormlib)
target_compile_definitions(wxl-host-assets-tests PRIVATE UNICODE _UNICODE)
target_include_directories(wxl-host-assets-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/deps/StormLib/src/zlib")
