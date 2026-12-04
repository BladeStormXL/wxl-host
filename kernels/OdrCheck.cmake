# wxl-host-kernels-odr: reads the symbols of every kernel object compiled with an /arch above the base (dumpbin /symbols
# with MSVC, llvm-nm with clang) and fails on any external symbol they define besides the variants
# (wxl::host::kernels::variants::*) and the compiler's constants (__real@, __xmm@, __ymm@, __zmm@: named by their
# value, so every copy is the same bytes).
#   cmake -DOBJECTS=<arch-objects-<config>.txt> [-DDUMPBIN=<dumpbin.exe>] [-DNM=<llvm-nm>] -P OdrCheck.cmake
file(READ "${OBJECTS}" objects)
string(STRIP "${objects}" objects)
set(bad "")
set(count 0)
set(files 0)
foreach(object IN LISTS objects)
    if(NOT object)
        continue()
    endif()
    if(DUMPBIN)
        execute_process(COMMAND "${DUMPBIN}" /nologo /symbols "${object}" OUTPUT_VARIABLE out RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0 OR NOT out MATCHES "COFF SYMBOL TABLE")
            message(FATAL_ERROR "dumpbin could not read the symbols of ${object}")
        endif()
        # A defined external symbol, one per line:
        #   068 00000000 SECT4  notype ()    External     | ?Hash64Avx2@variants@kernels@host@wxl@@YA_KPEBX_K1@Z (...)
        # An undefined one says UNDEF instead of SECTn: a call out of the unit, to code built for the base.
        string(REGEX MATCHALL "SECT[0-9A-F]+ [^\n|]*External +[|] [^ \r\n]+" defined "${out}")
        list(TRANSFORM defined REPLACE "^.*[|] " "")
    elseif(NM)
        # One defined external symbol per line, its name only:
        #   _ZN3wxl4host7kernels8variants10Hash64Avx2EPKvyy (a leading underscore more in 32-bit objects).
        execute_process(COMMAND "${NM}" --defined-only --extern-only --format=just-symbols "${object}"
            OUTPUT_VARIABLE out RESULT_VARIABLE rc)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "llvm-nm could not read the symbols of ${object}")
        endif()
        string(REGEX MATCHALL "[^\r\n]+" defined "${out}")
    else()
        message(FATAL_ERROR "no symbol reader: pass -DDUMPBIN=<dumpbin.exe> or -DNM=<llvm-nm>")
    endif()
    math(EXPR files "${files} + 1")
    foreach(name IN LISTS defined)
        math(EXPR count "${count} + 1")
        if(name MATCHES "@variants@kernels@host@wxl@@" OR name MATCHES "^_?_ZN3wxl4host7kernels8variants"
           OR name MATCHES "^__(real|xmm|ymm|zmm|mask)@")
            continue()
        endif()
        get_filename_component(file "${object}" NAME)
        list(APPEND bad "${file}: ${name}")
    endforeach()
endforeach()
if(files EQUAL 0)
    message(FATAL_ERROR "no kernel object listed in ${OBJECTS}")
endif()
if(bad)
    list(JOIN bad "\n  " text)
    message(FATAL_ERROR "kernel objects built with an /arch define shared symbols (ODR):\n  ${text}")
endif()
message(STATUS "kernel objects: ${files} files, ${count} external definitions, all of them variants or constants")
