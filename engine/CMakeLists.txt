# The x64 engine, layer by layer (wxl_docs: host/architecture/layout.md#who-depends-on-whom). A layer depends only on the layers below it.
add_subdirectory(foundation)   # layer 1
add_subdirectory(runtime)      # layer 2
add_subdirectory(link)         # layer 2
add_subdirectory(systems/assets) # layer 3
add_subdirectory(systems/world)     # layer 3 (ECS foundation on EnTT)
add_subdirectory(systems/animation) # layer 3 (multithreaded x64 M2 animation)
if(WXL_HOST_VULKAN)
    add_subdirectory(systems/render)    # layer 3 (Vulkan foundation)
endif()
add_subdirectory(gateway)      # layer 4 (the files and the plugin host)
add_subdirectory(app)          # layer 5
if(WXL_HOST_VULKAN)
    add_subdirectory(plugins/vulkan) # a plugin of the host: wxl-host-vulkan64.dll, beside wxl-host64.exe
endif()
