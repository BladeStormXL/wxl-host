# Layer 5: the composition root and main(). The only place that knows every module.
#
# The engine is a DLL (wxl-host-engine64.dll) run by a launcher that never changes
# (wxl-host64.exe, Launcher.cpp). Windows' antivirus holds the start of an exe it does not know yet (0.4 to
# 10 s, measured), not a DLL loaded by a known one: with the engine in the DLL, a new build costs no such hold.
#
# The engine's Vulkan side (the shader library, the native programs, the probe, the switch) is one interface, RenderHost.hpp,
# with one implementation per build: RenderHostVulkan.cpp, or RenderHostNone.cpp when WXL_HOST_VULKAN is OFF.
set(wxl_host_engine_sources src/Main.cpp src/Bench.cpp)
set(wxl_host_engine_link wxl-host-foundation wxl-host-runtime wxl-host-link wxl-host-gateway wxl-host-assets wxl-host-kernels dbghelp)
if(WXL_HOST_VULKAN)
    list(APPEND wxl_host_engine_sources src/GameShaders.cpp src/RenderHostVulkan.cpp)
    list(APPEND wxl_host_engine_link wxl-host-render)
else()
    list(APPEND wxl_host_engine_sources src/RenderHostNone.cpp)
endif()
add_library(wxl-host-engine64 SHARED ${wxl_host_engine_sources})
target_link_libraries(wxl-host-engine64 PRIVATE ${wxl_host_engine_link})
wxl_host_target_options(wxl-host-engine64)

# The launcher: no C runtime, no debug directory, no time stamp (/Brepro), so the same source gives the same bytes,
# build after build; only its own source or the linker changing it makes it a new exe for the antivirus.
# A console program: the terminal starts it with CREATE_NO_WINDOW, and it can still be run by hand (--version).
add_executable(wxl-host64 src/Launcher.cpp)
set_target_properties(wxl-host64 PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded MSVC_RUNTIME_CHECKS "")
target_compile_definitions(wxl-host64 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
    target_compile_options(wxl-host64 PRIVATE /W4 /permissive- /utf-8 /GS- /Od /Brepro)
    target_link_options(wxl-host64 PRIVATE /NODEFAULTLIB /ENTRY:LauncherEntry /SUBSYSTEM:CONSOLE /Brepro /DEBUG:NONE
                        /INCREMENTAL:NO /MANIFEST:NO)
else()
    # The same with clang and lld: no stack cookie or probe, no runtime call made up by the compiler (memcpy for a
    # loop), no C runtime nor its startup code, the entry point named, no time stamp, no debug directory.
    target_compile_options(wxl-host64 PRIVATE -Wall -Wextra -finput-charset=UTF-8 -O0 -fno-stack-protector
                           -fno-stack-check -mno-stack-arg-probe -ffreestanding -fno-builtin -fno-exceptions
                           -fno-asynchronous-unwind-tables)
    target_link_options(wxl-host64 PRIVATE -nostdlib -nostartfiles -Wl,-e,LauncherEntry -Wl,--subsystem,console
                        -Wl,--no-insert-timestamp -s)
endif()
target_link_libraries(wxl-host64 PRIVATE kernel32)
add_dependencies(wxl-host64 wxl-host-engine64)
