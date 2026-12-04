# Functions shared by the repository's targets: compiler options, module libraries, tests.

# Options for all our own code (not the dependencies of deps/).
function(wxl_host_target_options target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "STANDARD" "")
    if(NOT arg_STANDARD)
        set(arg_STANDARD 23)
    endif()
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD ${arg_STANDARD}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /EHsc)
    target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
endfunction()

# wxl_host_add_library(<name> [SOURCES ...] [LINK ...]): an engine module, engine/<module>/{include,src}.
function(wxl_host_add_library name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LINK")
    add_library(${name} STATIC ${arg_SOURCES})
    target_include_directories(${name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(${name} PUBLIC ${arg_LINK})
    wxl_host_target_options(${name})
endfunction()

# wxl_host_add_test(<name> SOURCES ... [LINK ...] [STANDARD 20|23]): a test executable run by ctest.
function(wxl_host_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "STANDARD" "SOURCES;LINK")
    add_executable(${name} ${arg_SOURCES})
    target_link_libraries(${name} PRIVATE ${arg_LINK})
    if(arg_STANDARD)
        wxl_host_target_options(${name} STANDARD ${arg_STANDARD})
    else()
        wxl_host_target_options(${name})
    endif()
    add_test(NAME ${name} COMMAND ${name})
endfunction()
