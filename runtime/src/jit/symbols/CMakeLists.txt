# The JIT symbol table (plans/eco-run-jit-03-symbol-table.md): every runtime and kernel archive
# symbol JIT code may call, generated from the archives, plus the libcall list. Added after the
# kernel directories so every kernel target exists here. A JIT host links EcoJitSymbols and
# nothing else for symbols.
set(_archives EcoRuntimeStatic)
foreach(mod ${ECO_ELM_KERNEL_MODS})
    list(APPEND _archives ElmKernel_${mod})
endforeach()
foreach(mod ${ECO_KERNEL_MODS})
    # Windows: no weak eco_native_* stand-ins link there (eco_native_stub.cpp is POSIX-only).
    if(WIN32 AND mod STREQUAL "NativeDriver")
        continue()
    endif()
    list(APPEND _archives EcoKernel_${mod})
endforeach()
foreach(mod ${ECO_SYSTEM_MODS})
    if(TARGET EcoSystem_${mod})
        list(APPEND _archives EcoSystem_${mod})
    endif()
endforeach()
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    if(TARGET EcoExperimental_${mod})
        list(APPEND _archives EcoExperimental_${mod})
    endif()
endforeach()
# The elm-explorations kernels (elm-explorations-kernel/) and eco/test's (eco-test/package/cpp/):
# compiled Elm code calls their Elm_Kernel_* / Eco_Kernel_* entries like any other kernel's.
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    if(TARGET ElmExplorations_${mod})
        list(APPEND _archives ElmExplorations_${mod})
    endif()
endforeach()
foreach(mod ${ECO_TEST_MODS})
    if(TARGET EcoTest_${mod})
        list(APPEND _archives EcoTest_${mod})
    endif()
endforeach()

set(_files "")
foreach(t ${_archives})
    list(APPEND _files "$<TARGET_FILE:${t}>")
endforeach()
string(JOIN "\n" _list_content ${_files})
set(_list "${CMAKE_CURRENT_BINARY_DIR}/jit-symbol-archives.txt")
file(GENERATE OUTPUT "${_list}" CONTENT "${_list_content}\n")

if(APPLE)
    set(_fmt MACHO)
elseif(WIN32)
    set(_fmt COFF)
else()
    set(_fmt ELF)
endif()

set(_out "${CMAKE_CURRENT_BINARY_DIR}/EcoJitArchiveSymbols.cpp")
set(ECO_JIT_STRONG_SYMBOLS "${CMAKE_CURRENT_BINARY_DIR}/jit-symbols-strong.txt")
add_custom_command(
    OUTPUT "${_out}" "${ECO_JIT_STRONG_SYMBOLS}"
    COMMAND "${CMAKE_COMMAND}" "-DNM=${ECO_LLVM_NM}" "-DARCHIVE_LIST=${_list}"
            "-DOUT=${_out}" "-DSTRONG_OUT=${ECO_JIT_STRONG_SYMBOLS}" "-DOBJECT_FORMAT=${_fmt}"
            -P "${CMAKE_SOURCE_DIR}/cmake/EcoGenJitSymbols.cmake"
    DEPENDS ${_archives} "${CMAKE_SOURCE_DIR}/cmake/EcoGenJitSymbols.cmake" "${_list}"
    COMMENT "Generating the JIT symbol table from the runtime and kernel archives"
    VERBATIM)

# The libcall probe, run whenever it or the libcall list is rebuilt.
set(_probe_ok "${CMAKE_CURRENT_BINARY_DIR}/jit-libcall-probe.ok")
add_custom_command(
    OUTPUT "${_probe_ok}"
    COMMAND eco-jit-libcall-probe
    COMMAND "${CMAKE_COMMAND}" -E touch "${_probe_ok}"
    DEPENDS eco-jit-libcall-probe
    COMMENT "Checking the JIT libcall list against what LLVM emits"
    VERBATIM)
add_custom_target(eco-jit-libcall-probe-run DEPENDS "${_probe_ok}")

add_library(EcoJitSymbols STATIC
    "${_out}"
    "${CMAKE_SOURCE_DIR}/runtime/src/codegen/JitLibcSymbols.cpp")
add_dependencies(EcoJitSymbols eco-jit-libcall-probe-run)
target_include_directories(EcoJitSymbols PUBLIC "${CMAKE_SOURCE_DIR}/runtime/src/codegen")
target_compile_features(EcoJitSymbols PRIVATE cxx_std_20)
# Every kernel archive, so a host linking the table gets the members it names and their own
# dependencies. Not EcoRuntimeStatic: ecoc and EcoRunner compile the runtime sources
# themselves, and eco-run links EcoRuntimeStatic directly. No archive group: every JIT host
# links with lld, ld64 or lld-link.
if(WIN32)
    target_link_libraries(EcoJitSymbols PUBLIC ElmKernel EcoSystem EcoExperimental
        EcoKernel_MVar EcoKernel_Hash EcoKernel_GC EcoKernel_Crash)
else()
    target_link_libraries(EcoJitSymbols PUBLIC ElmKernel EcoKernel EcoSystem EcoExperimental)
endif()
foreach(lib ElmExplorations EcoTest)
    if(TARGET ${lib})
        target_link_libraries(EcoJitSymbols PUBLIC ${lib})
    endif()
endforeach()

# Checks over the built JIT hosts and the probe (plans/eco-run-jit-03-symbol-table.md): no weak
# definition in a host shadows an archive symbol, and the probe covers every intrinsic the
# lowering creates. Builds nothing itself; run by `check` and `full` after `test` is built.
set(_hosts "")
foreach(t ecoc test stress-test eco-run)
    if(TARGET ${t})
        list(APPEND _hosts "$<TARGET_FILE:${t}>")
    endif()
endforeach()
string(JOIN "|" _hosts_arg ${_hosts})
add_custom_target(check-jit-symbols
    COMMAND "${CMAKE_COMMAND}" "-DNM=${ECO_LLVM_NM}" "-DSTRONG=${ECO_JIT_STRONG_SYMBOLS}"
            "-DHOSTS=${_hosts_arg}" "-DOBJECT_FORMAT=${_fmt}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckJitWeakShadow.cmake"
    COMMAND sh "${CMAKE_SOURCE_DIR}/test/scripts/check-jit-libcall-probe.sh"
            "${CMAKE_SOURCE_DIR}" "${ECO_MLIR_INTRINSIC_OPS_INC}"
    DEPENDS "${ECO_JIT_STRONG_SYMBOLS}"
    COMMENT "Checking the JIT hosts' symbols and the libcall probe's coverage"
    VERBATIM)
