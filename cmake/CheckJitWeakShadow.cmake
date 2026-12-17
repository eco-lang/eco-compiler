# Fails if a JIT host has a weak definition of a name that a runtime or kernel archive defines
# strongly: the table's reference is then satisfied by the weak stand-in and the linker never
# fetches the archive member for it (plans/eco-run-jit-03-symbol-table.md, "Linking").
#
#   cmake -DNM=<llvm-nm> -DSTRONG=<jit-symbols-strong.txt> -DHOSTS=<path|path|...>
#         -DOBJECT_FORMAT=<ELF|MACHO|COFF> -P CheckJitWeakShadow.cmake
# A host that is not built is skipped.
cmake_minimum_required(VERSION 3.20)
file(STRINGS "${STRONG}" _strong)
string(REPLACE "|" ";" _hosts "${HOSTS}")
set(_bad "")
foreach(_h IN LISTS _hosts)
    if(NOT EXISTS "${_h}")
        message(STATUS "CheckJitWeakShadow: ${_h} not built, skipped")
        continue()
    endif()
    execute_process(COMMAND "${NM}" --defined-only --extern-only --format=posix "${_h}"
                    OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "CheckJitWeakShadow: ${NM} failed on ${_h}")
    endif()
    string(REPLACE "\n" ";" _lines "${_out}")
    set(_n 0)
    foreach(_line IN LISTS _lines)
        if(NOT _line MATCHES "^_?(eco_|elm_|Elm_Kernel_|Eco_Kernel_|Eco_System_|Eco_Runtime_)[^ ]* [WV] ")
            continue()
        endif()
        string(REGEX REPLACE " .*" "" _name "${_line}")
        if(OBJECT_FORMAT STREQUAL "MACHO")
            string(REGEX REPLACE "^_" "" _name "${_name}")
        endif()
        if(_name IN_LIST _strong)
            list(APPEND _bad "${_h}: ${_name}")
            math(EXPR _n "${_n} + 1")
        endif()
    endforeach()
    message(STATUS "CheckJitWeakShadow: ${_h}: ${_n} shadowed")
endforeach()
if(_bad)
    list(JOIN _bad "\n  " _text)
    message(FATAL_ERROR "CheckJitWeakShadow: weak definitions shadow the runtime/kernel archives' "
        "strong ones (delete the weak stand-in, or link the archive member):\n  ${_text}")
endif()
