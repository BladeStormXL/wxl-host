# StormLib v9.40 (MIT; bundled zlib, BZip2, LZMA SDK, LibTomCrypt, LibTomMath, lookup3: zlib, BSD-style or
# public domain), ladislav-zezula/StormLib. Vendored files: src/ without DllMain.*, SBaseDumpData.cpp, wdk/, lzma/C/LzFindMt.c,
# lzma/C/Threads.c, pklib/crc32.c, zlib/compress_zlib.c; archive SHA-256 f80b08bae168888702a4251312d6c2279f487673df611c2b5ef4f395e810c3b1.
# MPQ archives, read only: wxl-host-assets opens every archive with MPQ_OPEN_READ_ONLY and keeps every StormLib
# type inside its src/Internal. x64 only (the engine). Built with UNICODE: archive paths are wide strings.
enable_language(C)
if(TARGET wxl-host-dep-stormlib)
    return()
endif()
file(GLOB_RECURSE wxl_host_stormlib_sources CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_LIST_DIR}/StormLib/src/*.c
    ${CMAKE_CURRENT_LIST_DIR}/StormLib/src/*.cpp)
add_library(wxl-host-dep-stormlib STATIC ${wxl_host_stormlib_sources})
target_include_directories(wxl-host-dep-stormlib SYSTEM PUBLIC ${CMAKE_CURRENT_LIST_DIR}/StormLib/src)
target_compile_definitions(wxl-host-dep-stormlib PRIVATE _7ZIP_ST BZ_STRICT_ANSI _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_definitions(wxl-host-dep-stormlib PUBLIC __STORMLIB_NO_STATIC_LINK__)
target_link_libraries(wxl-host-dep-stormlib PUBLIC wininet)
set_target_properties(wxl-host-dep-stormlib PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
    target_compile_options(wxl-host-dep-stormlib PRIVATE /W0)
else()
    target_compile_options(wxl-host-dep-stormlib PRIVATE -w)
endif()
