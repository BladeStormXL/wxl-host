# The x64 engine, layer by layer (wxl_docs: host/architecture/layout.md#who-depends-on-whom). A layer depends only on the layers below it.
add_subdirectory(foundation)   # layer 1
add_subdirectory(runtime)      # layer 2
add_subdirectory(link)         # layer 2
add_subdirectory(systems/assets) # layer 3
add_subdirectory(gateway)      # layer 4 (the files and the plugin host)
add_subdirectory(app)          # layer 5
