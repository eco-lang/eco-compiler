# The native backend's tests (the `test`, stress-test, mlir-equivalence and aot-e2e-runner binaries
# and their package links); the JVM backend's E2E targets follow, under ECO_JVM_BACKEND.
if(ECO_NATIVE_BACKEND)

include_directories(../runtime/src/allocator/)
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# ============================================================================
# Per-package build-tree shadows
#
# Each Elm test package has its own elm.json declaring dependencies and a
# src/ directory holding the test sources. We materialize a shadow of each
# package under ${CMAKE_BINARY_DIR}/test/<pkg>/ so that the compiler's
# `findRoot` (which walks up from cwd looking for elm.json) anchors its
# eco-stuff/ and elm-stuff/ caches inside the build tree instead of polluting
# the source tree. elm.json is copied verbatim (each package's
# source-directories is already ["src"]); src/ is a symlink back to source.
# ============================================================================
set(ELM_TEST_PACKAGES
    elm
    elm-bytes
    eco-kernel
    eco-system
    elm-core
    elm-html
    elm-http
    elm-json
    elm-parser
    elm-regex
    elm-time
    elm-url
    elm-conformance
    elm-compile-errors
    eco-divergence
    eco-mlir
    eco-elm
    eco-elm-bytes
    eco-elm-core
    eco-elm-json
    eco-elm-regex
    eco-elm-conformance
    elm-explorations
    eco-elm-explorations
    stress-elm
)
include(${CMAKE_SOURCE_DIR}/cmake/EcoCreateDirLink.cmake)
foreach(pkg IN LISTS ELM_TEST_PACKAGES)
    set(_shadow "${CMAKE_BINARY_DIR}/test/${pkg}")
    file(MAKE_DIRECTORY ${_shadow})
    file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/${pkg}/elm.json DESTINATION ${_shadow})
    # Re-run the configure step when a package's elm.json changes, so both shadow
    # copies (here and in the AOT loop below) never keep stale dependencies.
    set_property(DIRECTORY APPEND PROPERTY
            CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${pkg}/elm.json)
    eco_create_dir_link(${CMAKE_CURRENT_SOURCE_DIR}/${pkg}/src ${_shadow}/src)
    # `cmake --build build --target clean` wipes the per-package eco-stuff
    # and elm-stuff caches (compiler-managed, regenerated on next run). The
    # shadow's elm.json and src symlink are configure-time scaffold and must
    # survive clean.
    set_property(DIRECTORY APPEND PROPERTY
            ADDITIONAL_CLEAN_FILES
                "${_shadow}/eco-stuff"
                "${_shadow}/elm-stuff"
    )
endforeach()

# Suites whose sources live outside test/: a shadow named for the suite, as above, over the
# elm.json and src/ of another directory ("<suite>=<dir>"). JIT only: no AOT shadow. None at
# present: eco-tensor, the-sett/elm-max's programs on native code, left with the MAX spike for the
# elm-max repository.
set(ELM_TEST_EXTERNAL_PACKAGES)
foreach(entry IN LISTS ELM_TEST_EXTERNAL_PACKAGES)
    string(REPLACE "=" ";" _parts "${entry}")
    list(GET _parts 0 pkg)
    list(GET _parts 1 _src)
    set(_shadow "${CMAKE_BINARY_DIR}/test/${pkg}")
    file(MAKE_DIRECTORY ${_shadow})
    file(COPY ${_src}/elm.json DESTINATION ${_shadow})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_src}/elm.json)
    eco_create_dir_link(${_src}/src ${_shadow}/src)
    set_property(DIRECTORY APPEND PROPERTY
            ADDITIONAL_CLEAN_FILES
                "${_shadow}/eco-stuff"
                "${_shadow}/elm-stuff"
    )
endforeach()

# Parallel shadow tree for the AOT E2E runner (test/aot-e2e/<pkg>/) so its
# .mlir / ELF / run-capture outputs live alongside, but do not collide with,
# the JIT E2E suite's outputs under test/<pkg>/. Each AOT shadow holds the
# package's elm.json plus a src symlink to the canonical source tree.
foreach(pkg IN LISTS ELM_TEST_PACKAGES)
    set(_aot_shadow "${CMAKE_BINARY_DIR}/test/aot-e2e/${pkg}")
    file(MAKE_DIRECTORY ${_aot_shadow})
    file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/${pkg}/elm.json DESTINATION ${_aot_shadow})
    eco_create_dir_link(${CMAKE_CURRENT_SOURCE_DIR}/${pkg}/src ${_aot_shadow}/src)
    # Wipe the AOT shadow's per-package caches on clean. Only the inner
    # cache dirs — the elm.json and src symlink are configure-time scaffold
    # (see ADDITIONAL_CLEAN_FILES warning below for the whole-tree variant).
    set_property(DIRECTORY APPEND PROPERTY
            ADDITIONAL_CLEAN_FILES
                "${_aot_shadow}/eco-stuff"
                "${_aot_shadow}/elm-stuff"
    )
endforeach()

# Find MLIR for codegen tests (EcoRunner depends on it)
find_package(MLIR REQUIRED CONFIG)
list(APPEND CMAKE_MODULE_PATH "${MLIR_CMAKE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${LLVM_CMAKE_DIR}")
include_directories(${LLVM_INCLUDE_DIRS})
include_directories(${MLIR_INCLUDE_DIRS})
# LLVM_DEFINITIONS may be a single space-joined string (see the note in
# runtime/src/codegen/CMakeLists.txt); split it so each -D is its own flag.
separate_arguments(_llvm_defs NATIVE_COMMAND "${LLVM_DEFINITIONS}")
add_definitions(${_llvm_defs})

# Include codegen headers (for EcoRunner)
include_directories(../runtime/src/codegen)
include_directories(${CMAKE_BINARY_DIR}/runtime/src/codegen/include)

# Note: Allocator sources (Allocator.cpp, NurserySpace.cpp, etc.) are NOT included here
# because they are already compiled into the EcoRunner library. This ensures there's
# only one Allocator singleton so GC stats accumulate correctly across all tests.
add_executable(test
        main.cpp
        allocator/HeapGenerators.cpp
        allocator/TestHelpers.cpp
        allocator/NurserySpaceTest.cpp
        allocator/OldGenSpaceTest.cpp
        allocator/OldGenCapacityTest.cpp
        allocator/LargeBodyChurnTest.cpp
        allocator/ExternalBodyTest.cpp
        allocator/BoxCensusTest.cpp
        allocator/NurseryLogJamTest.cpp
        allocator/LargeObjectSpaceTest.cpp
        allocator/OldGenLazySweepTest.cpp
        allocator/OldGenSweepOnDemandTest.cpp
        allocator/OldGenSweepBudgetTest.cpp
        allocator/OldGenSmallClassBudgetTest.cpp
        allocator/AllocatorTest.cpp
        allocator/AllocatorCommonTest.cpp
        allocator/ElmTest.cpp
        allocator/HeapHelpersTest.cpp
        allocator/Utf8Test.cpp
        allocator/Utf8StringTest.cpp
        allocator/StringOpsTest.cpp
        allocator/GcSafetyReproTest.cpp
        allocator/TaggedWordGcTest.cpp
        allocator/HashSlotViewTest.cpp
        allocator/ReviewBugGuardsTest.cpp
        codegen/RuntimeSymbolMapTest.cpp
        allocator/CaseMapTest.cpp
        allocator/StringFormsCompareTest.cpp
        allocator/StringRopeSearchTest.cpp
        allocator/ListOpsTest.cpp
        allocator/ChunkedListTest.cpp
        allocator/BytesOpsTest.cpp
        allocator/StringHashSlotTest.cpp
        allocator/StringHashComposeTest.cpp
        allocator/HashedValueTest.cpp
        allocator/TensorObjectTest.cpp
        allocator/RootedSlotsTest.cpp
        allocator/TypeGraphTest.cpp
        allocator/SnapshotTest.cpp
        allocator/StackUnwindTest.cpp
        allocator/StackMapTest.cpp
        support/NoCfiThunk.cpp
        embed/EcoValueTest.cpp
        embed/EcoBuilderTest.cpp
        embed/EcoJsonDriverTest.cpp
        embed/EcoCppTest.cpp
        allocator/RuntimeExportsTest.cpp
        allocator/GenericApplyBoxingTest.cpp
        allocator/WideObjectPinsTest.cpp
        allocator/WideKindsTest.cpp
        allocator/WideObjectTest.cpp
        allocator/WideClosureTest.cpp
        allocator/EcoApplyClosureTypedTest.cpp
        allocator/EcoApplyClosureEvalChainTest.cpp
        allocator/GCPressureTest.cpp
        allocator/EnsureHeadroomTest.cpp
        allocator/NurseryFillerTest.cpp
        allocator/ParallelMinorTest.cpp
        allocator/RegionMinorTest.cpp
        allocator/ConcurrentTenureTest.cpp
        allocator/TenureAgeingTest.cpp
        allocator/TenureGrantTest.cpp
        allocator/PromoBufferTest.cpp
        allocator/FreeListBackLinkTest.cpp
        allocator/ReservedArrayTest.cpp
        allocator/OldGenScaleTest.cpp
        allocator/BitmapScanTest.cpp
        allocator/GCHelperTest.cpp
        allocator/P1CensusTest.cpp
        allocator/LargePtrPlacementTest.cpp
        allocator/IncrementalMarkTest.cpp
        allocator/ParallelMarkTest.cpp
        allocator/ConcurrentMarkTest.cpp
        allocator/TriggerPacingTest.cpp
        allocator/OldGenBitmapAllocTest.cpp
        allocator/GCPauseStatsTest.cpp
        allocator/NurseryContiguityTest.cpp
        allocator/SliceRepresentationTest.cpp
        allocator/AddressSpaceReservationTest.cpp
        allocator/HPointerLayoutTest.cpp
        allocator/ConcurrencyRegisterTest.cpp
        allocator/ResolveConstantTest.cpp
        kernel/BrowserKernelTest.cpp
        kernel/BytesKernelTest.cpp
        kernel/DebugKernelTest.cpp
        kernel/IntArithTest.cpp
        kernel/ListSortKernelTest.cpp
        kernel/JsArrayKernelTest.cpp
        kernel/KernelExportsTest.cpp
        kernel/RegexKernelTest.cpp
        kernel/TaskEffectManagerTest.cpp
        kernel/UtilsAppendEqualityTest.cpp
        kernel/UtilsCompareTest.cpp
        kernel/VirtualDomKernelTest.cpp
        kernel/JsonKernelTest.cpp
        kernel/MJSKernelTest.cpp
        kernel/HtmlAsJsonKernelTest.cpp
        kernel/TestRunnerKernelTest.cpp
        kernel/MarkdownTreeTest.cpp
        kernel/TensorOpsTest.cpp
        platform/PlatformServicesTest.cpp
        platform/SpawnTest.cpp
        platform/SchedulerPidTest.cpp
        platform/HeapResetKernelStateTest.cpp
        platform/ComposeTaggersTest.cpp
        platform/TaskBindingTest.cpp
        platform/PortBytesTest.cpp
        platform/PortDirectTest.cpp
        platform/TimerServiceTest.cpp
        platform/WaitServiceTest.cpp
)

target_compile_features(test PRIVATE cxx_std_20)
target_compile_options(test PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
# The embedding headers, as a host includes them: <eco/eco_embed.h>, <eco/eco_embed.hpp>.
target_include_directories(test PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
# KernelExportsTest and BytesKernelTest catch Elm::BytesDecodeFailure thrown from the extern "C"
# Elm_Kernel_Bytes_read_* exports, and RegexKernelTest catches a replacer's exception thrown
# through the extern "C" Elm_Kernel_Regex_replaceAtMost. Under /EHsc ("extern C functions never
# throw") those try/catch blocks are optimised away and the throw escapes as an
# unknown exception, so these files use /EHs /EHc- as ElmKernel_Bytes does.
if(MSVC)
    set_source_files_properties(kernel/KernelExportsTest.cpp kernel/BytesKernelTest.cpp
        kernel/RegexKernelTest.cpp PROPERTIES
        COMPILE_OPTIONS "/EHs;/EHc-")
endif()
# Windows: provide our minimal getopt_long shim before <getopt.h> resolves —
# the MSVC CRT has no getopt and main.cpp's command-line parsing relies on
# it. See test/win32/getopt.h. Also bake the weak-symbol /alternatename TU
# directly into the binary so Eco_Kernel_Order_register_gc_roots resolves
# without ElmKernel_Utils being linked (the JIT test binary deliberately
# omits ElmKernel — see eco_order_weak_stub_win32.cpp for the full story).
if(WIN32)
    target_include_directories(test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/win32)
    target_sources(test PRIVATE
        ${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_order_weak_stub_win32.cpp)
endif()
# BUILD_DIR locates the per-package shadow directories (test/<pkg>/elm.json +
# src symlink) materialized at configure time above. ElmE2ETestBase::findTestDir
# uses this to anchor the compiler's cwd, so eco-stuff/ and elm-stuff/ land
# under ${CMAKE_BINARY_DIR}/test/<pkg>/ rather than in the source tree.
#
# REPO_ROOT locates the in-tree eco/elm kernel packages (eco-kernel/,
# elm-kernel/) so EcoKernelTest / StressElmTest can pass them via
# --local-package eco/kernel=... — replaces an older hardcoded /work path
# (the Docker image's source root) that fails outside the container.
target_compile_definitions(test PRIVATE
    BUILD_DIR="${CMAKE_BINARY_DIR}"
    REPO_ROOT="${CMAKE_SOURCE_DIR}"
)
# Use --whole-archive for EcoRunner so that Scheduler/PlatformRuntime symbols
# are available when ElmKernel transitive dependencies are processed by the linker.
#
# Also whole-archive EcoKernel_MVar (which also holds the eco/kernel GC root hook) so the JIT's
# DynamicLibrarySearchGenerator can dlsym the `Eco_Kernel_MVar_*` kernel
# symbols (test/eco-kernel E2E suite drives the MVar kernel directly).
# EcoKernel_GC: test/eco-kernel/src/GcReportTest.elm calls Eco.GC.
# EcoKernel_Crash: the eco-kernel Crash E2E tests (plans/kernel-lib-bug-fixes.md).
# EcoKernel_NativeDriver (POSIX): test/eco-kernel/src/NativeDriverEmptyBytesTest.elm (HEAP-02). The driver itself
# is not linked; runtime/src/codegen/eco_native_stub.cpp's weak stand-ins (return -1) satisfy its references.
if(APPLE)
    # ld64 has no --whole-archive; -force_load takes one archive path per
    # flag. The plain target names afterwards keep the CMake dependency
    # edges (build ordering + transitive link interface).
    target_link_libraries(test rapidcheck
        -Wl,-force_load,$<TARGET_FILE:EcoRunner>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_MVar>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_Hash>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_GC>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_Crash>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_NativeDriver>
        EcoRunner
        EcoKernel_MVar
        EcoKernel_Hash
        EcoKernel_GC
        EcoKernel_Crash
        EcoKernel_NativeDriver
    )
    target_sources(test PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_native_stub.cpp)
elseif(WIN32)
    # /WHOLEARCHIVE: needs the .lib filename — bare target names get
    # passed to lld-link verbatim and fail. Use the TARGET_FILE generator
    # expression so the full path (including the .lib extension) lands
    # on the link line; same trick as the APPLE -force_load branch above.
    target_link_libraries(test rapidcheck
        EcoRunner
        EcoKernel_MVar
        EcoKernel_Hash
        EcoKernel_GC
        EcoKernel_Crash
    )
    target_link_options(test PRIVATE
        /WHOLEARCHIVE:$<TARGET_FILE:EcoRunner>
        /WHOLEARCHIVE:$<TARGET_FILE:EcoKernel_MVar>
        /WHOLEARCHIVE:$<TARGET_FILE:EcoKernel_Hash>
        /WHOLEARCHIVE:$<TARGET_FILE:EcoKernel_GC>
        /WHOLEARCHIVE:$<TARGET_FILE:EcoKernel_Crash>
    )
else()
    target_link_libraries(test rapidcheck
        -Wl,--whole-archive
            EcoRunner
            EcoKernel_MVar
            EcoKernel_Hash
            EcoKernel_GC
            EcoKernel_Crash
            EcoKernel_NativeDriver
        -Wl,--no-whole-archive
    )
    target_sources(test PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_native_stub.cpp)
endif()
# Export symbols so the JIT can find them via dlsym.
set_target_properties(test PROPERTIES ENABLE_EXPORTS ON)

# eco/system kernels (plans/eco-system-library.md Phase 1 step 8e): every
# EcoSystem_${mod} archive is whole-archived into `test` (and `stress-test`
# below) so the JIT can dlsym its `Eco_Kernel_*` / `Eco_System_*` symbols.
# ECO_SYSTEM_MODS is defined in runtime/src/codegen/CMakeLists.txt, which the
# top-level CMakeLists adds AFTER this directory, so on a fresh configure the
# list (a CACHE INTERNAL variable) is not yet set here, and on a re-configure
# it may be stale. The link is therefore deferred to the end of the top-level
# directory, when the list and the EcoSystem_* targets exist.
function(eco_test_link_eco_system tgt)
    if(NOT TARGET ${tgt})
        return()
    endif()
    set(_libs "")
    foreach(mod ${ECO_SYSTEM_MODS})
        if(TARGET EcoSystem_${mod})
            list(APPEND _libs EcoSystem_${mod})
        endif()
    endforeach()
    # eco/experimental's kernels (Dynamic, Json.Auto) the same way (plans/eco-experimental-package.md).
    foreach(mod ${ECO_EXPERIMENTAL_MODS})
        if(TARGET EcoExperimental_${mod})
            list(APPEND _libs EcoExperimental_${mod})
        endif()
    endforeach()
    # The elm-explorations kernels (ElmExplorations_*, elm-explorations-kernel/) the same way: the JIT
    # finds their Elm_Kernel_* symbols by dlsym, with no KERNEL_SYM rows.
    foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
        if(TARGET ElmExplorations_${mod})
            list(APPEND _libs ElmExplorations_${mod})
        endif()
    endforeach()
    # eco/test's kernels (EcoTest_*, eco-test/package/cpp/) the same way.
    foreach(mod ${ECO_TEST_MODS})
        if(TARGET EcoTest_${mod})
            list(APPEND _libs EcoTest_${mod})
        endif()
    endforeach()
    if(NOT _libs)
        return()
    endif()
    if(APPLE)
        set(_force "")
        foreach(lib ${_libs})
            list(APPEND _force -Wl,-force_load,$<TARGET_FILE:${lib}>)
        endforeach()
        target_link_libraries(${tgt} ${_force} ${_libs})
    elseif(WIN32)
        target_link_libraries(${tgt} ${_libs})
        foreach(lib ${_libs})
            target_link_options(${tgt} PRIVATE /WHOLEARCHIVE:$<TARGET_FILE:${lib}>)
        endforeach()
    else()
        target_link_libraries(${tgt} -Wl,--whole-archive ${_libs} -Wl,--no-whole-archive)
    endif()
endfunction()
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL eco_test_link_eco_system test)

# Stress test runner — a separate binary so these can be built/run independently
# of the main E2E suite. Reuses ElmE2ETestBase/TestSuite/IsolatedTestRunner.
# On Windows the stress-elm/main.cpp hits the same Elm-E2E fork code paths the
# main suite stubs out; deferred until a CreateProcessW port lands.
if(NOT WIN32)
add_executable(stress-test
        stress-elm/main.cpp
        support/NoCfiThunk.cpp
)
target_compile_features(stress-test PRIVATE cxx_std_20)
target_include_directories(stress-test PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)  # <eco/eco_embed.hpp>, via ElmE2ETestBase.hpp
target_compile_options(stress-test PRIVATE -fexceptions)
target_compile_definitions(stress-test PRIVATE
    BUILD_DIR="${CMAKE_BINARY_DIR}"
    REPO_ROOT="${CMAKE_SOURCE_DIR}"
)
# Mirror the kernel wiring on stress-test so stress-elm MVar cases work.
if(APPLE)
    target_link_libraries(stress-test
        -Wl,-force_load,$<TARGET_FILE:EcoRunner>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_MVar>
        -Wl,-force_load,$<TARGET_FILE:EcoKernel_Hash>
        EcoRunner
        EcoKernel_MVar
        EcoKernel_Hash
    )
else()
    target_link_libraries(stress-test
        -Wl,--whole-archive
            EcoRunner
            EcoKernel_MVar
            EcoKernel_Hash
        -Wl,--no-whole-archive
    )
endif()
set_target_properties(stress-test PROPERTIES ENABLE_EXPORTS ON)
# eco/system kernels for EcoSystem*.elm stress programs (Phase 1 step 8e/h).
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL eco_test_link_eco_system stress-test)
endif() # NOT WIN32 (stress-test)

# mlir-equivalence — compares Stage 2 (eco-boot.js) vs Stage 6 (eco-compiler
# native ELF) MLIR output across all Elm E2E test sources. Opt-in: requires
# the bootstrap chain through Stage 6 to be built first. `run-mlir-equivalence`
# DEPENDS on the relevant bootstrap outputs so a clean+run sequence rebuilds
# them automatically; the binary itself still preflights at startup and aborts
# with a diagnostic if anything is missing.
#
# Usage:
#     cmake --build build --target mlir-equivalence     # builds the binary
#     cmake --build build --target run-mlir-equivalence # builds + runs the suite
#     TEST_FILTER=Record cmake --build build --target run-mlir-equivalence
#
# mlir-equivalence and aot-e2e are gated off on Windows: both use the same
# fork-based test infrastructure as ElmE2ETestBase and the run-* targets
# wrap their invocation in `sh -c`. Porting them lands with the
# CreateProcessW pass that brings stress-elm back too.
if(NOT WIN32)
# plans/spawn-not-fork.md: the spawn primitive, compiled into the runners that
# link no runtime library (the same addchdir_np feature check as the runtime).
if(ECO_SPAWN_HAVE_ADDCHDIR_NP)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp
        PROPERTIES COMPILE_DEFINITIONS ECO_SPAWN_HAVE_ADDCHDIR_NP=1)
endif()
add_executable(mlir-equivalence
        mlir_equivalence_main.cpp
        ${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp
)
target_compile_features(mlir-equivalence PRIVATE cxx_std_20)
target_include_directories(mlir-equivalence PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)  # <eco/eco_embed.hpp>, via ElmE2ETestBase.hpp
target_compile_options(mlir-equivalence PRIVATE -fexceptions)
target_compile_definitions(mlir-equivalence PRIVATE
        REPO_ROOT="${CMAKE_SOURCE_DIR}"
        BUILD_DIR="${CMAKE_BINARY_DIR}"
)

# `cmake --build build --target clean` should drop the per-run output tree
# (binary .mlir files and per-test --builddir scratch) alongside the regular
# object files. The directory is created on demand by the runner.
set_property(DIRECTORY APPEND PROPERTY
        ADDITIONAL_CLEAN_FILES "${CMAKE_BINARY_DIR}/test/mlir-equivalence-out"
)

# The three bootstrap outputs the runner needs at runtime. Listed as file
# dependencies (not target names) because `compiler/` is added after `test/`
# in the top-level CMakeLists, so the eco-boot / eco-compiler target names
# aren't yet visible here — file-level dependencies are resolved later, once
# both add_subdirectory calls have been processed.
set(MLIR_EQUIV_BOOTSTRAP_DEPS
        "${CMAKE_BINARY_DIR}/compiler/build-kernel/bin/eco-boot.js"
        "${CMAKE_BINARY_DIR}/compiler/build-kernel/bin/eco-boot-runner.js"
        "${CMAKE_BINARY_DIR}/compiler/build-kernel/bin/eco-compiler"
)

add_custom_target(run-mlir-equivalence
        COMMAND sh -c "$<TARGET_FILE:mlir-equivalence> $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
        DEPENDS mlir-equivalence ${MLIR_EQUIV_BOOTSTRAP_DEPS}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        USES_TERMINAL
        COMMENT "Running Stage 2 vs Stage 6 MLIR equivalence tests"
)

# aot-e2e — Phase 5 of the pipeline-convergence plan. Compiles each Elm E2E
# test via Stage 3's eco-boot-2.js, lowers to native ELF via eco-boot-native,
# runs the binary, and verifies stdout against `-- CHECK:` directives.
#
# Outputs land in ${CMAKE_BINARY_DIR}/test/aot-e2e/ so they do not collide
# with the JIT E2E suite's outputs in ${CMAKE_BINARY_DIR}/test/<pkg>/.
#
# Usage:
#     cmake --build build --target aot-e2e         # build the runner only
#     cmake --build build --target run-aot-e2e    # build + run the suite
#     TEST_FILTER=Add cmake --build build --target run-aot-e2e
add_executable(aot-e2e-runner
        aot_e2e_main.cpp
        ${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp
)
target_compile_features(aot-e2e-runner PRIVATE cxx_std_20)
target_include_directories(aot-e2e-runner PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)  # <eco/eco_embed.hpp>, via ElmE2ETestBase.hpp
target_compile_options(aot-e2e-runner PRIVATE -fexceptions)
# The port host of the AOT runner (aot_port_host.cpp): runs a test lowered to a
# shared library and echoes its `echoOut` port into `echoIn`, as the JIT harness does.
find_package(Threads REQUIRED)
# The embedding headers compile on their own, as a host includes them: C99 and C++20, warnings as errors,
# with only runtime/include on the include path (plans/native-bytes-ports-2.md §4 step 9).
add_library(embed-header-c OBJECT embed/header_check.c)
set_target_properties(embed-header-c PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(embed-header-c PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
add_library(embed-header-cxx OBJECT embed/header_check.cpp)
target_compile_features(embed-header-cxx PRIVATE cxx_std_20)
target_include_directories(embed-header-cxx PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
if(NOT MSVC)
    target_compile_options(embed-header-c PRIVATE -Wall -Wextra -Werror -pedantic)
    target_compile_options(embed-header-cxx PRIVATE -Wall -Wextra -Werror -pedantic)
else()
    target_compile_options(embed-header-c PRIVATE /W4 /WX)
    target_compile_options(embed-header-cxx PRIVATE /W4 /WX)
endif()
add_dependencies(test embed-header-c embed-header-cxx)

add_executable(aot-port-host aot_port_host.cpp)
target_compile_features(aot-port-host PRIVATE cxx_std_20)
target_link_libraries(aot-port-host PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
# eco_embed.h's declarations and the test JSON driver; nothing of the runtime is linked (the API comes from dlsym).
target_include_directories(aot-port-host PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include ${CMAKE_CURRENT_SOURCE_DIR})

target_compile_definitions(aot-e2e-runner PRIVATE
        REPO_ROOT="${CMAKE_SOURCE_DIR}"
        BUILD_DIR="${CMAKE_BINARY_DIR}"
        AOT_PORT_HOST="$<TARGET_FILE:aot-port-host>"
)
# TestHttpServer.hpp (included for the in-process elm-http + eco-kernel test
# server, mirroring ElmHttpTest/EcoKernelTest in the JIT runner) needs libssl
# + libcrypto for the throwaway self-signed TLS cert + SSL_accept loop.
find_package(OpenSSL REQUIRED)
target_link_libraries(aot-e2e-runner PRIVATE OpenSSL::SSL OpenSSL::Crypto)
# The JIT `test` binary includes the same TestHttpServer.hpp (via
# EcoKernelTest.hpp), and no archive it links carries OpenSSL's include path
# (brew's openssl@3 is keg-only on macOS). Link the imported targets so
# OpenSSL's INTERFACE include dir and libraries reach test/main.cpp on both
# platforms. On Windows there is no
# OpenSSL — TestHttpServer.hpp is stubbed out behind `#if !defined(_WIN32)`
# (see ElmHttpTest.hpp and EcoKernelTest.hpp) so the test binary does not
# pull in any libcrypto symbols.
if(NOT WIN32)
    target_link_libraries(test OpenSSL::SSL OpenSSL::Crypto)
endif()

# NB: do NOT add ${CMAKE_BINARY_DIR}/test/aot-e2e (the whole tree) to
# ADDITIONAL_CLEAN_FILES. That tree's per-package elm.json + src/ symlinks
# are materialised at CMake configure time (via file(COPY)/file(CREATE_LINK)
# above), so ninja clean would wipe the scaffold and leave the shadow
# without an elm.json — the next Elm compile then reports "NO elm.json FILE"
# and every AOT test fails. The per-package eco-stuff/ and elm-stuff/ cache
# dirs ARE registered for clean (see the AOT shadow foreach above) — only
# the configure-time scaffold is held back. Use `rm -rf build/test/aot-e2e/`
# for a manual full wipe.

# Bootstrap inputs the AOT runner needs at runtime. eco-boot-2.js is produced
# by Stages 1+2+3 of guides/bootstrap.md; eco-boot-native is produced by the
# runtime CMake build. Listed as file dependencies because `compiler/` is
# added after `test/` in the top-level CMakeLists, so target names aren't
# visible here yet — file-level dependencies are resolved after both
# add_subdirectory calls have been processed.
set(AOT_E2E_BOOTSTRAP_DEPS
        "${CMAKE_BINARY_DIR}/compiler/build-kernel/bin/eco-boot-2.js"
        "${CMAKE_BINARY_DIR}/compiler/build-kernel/bin/eco-boot-2-runner.js"
        "${CMAKE_BINARY_DIR}/runtime/src/codegen/eco-boot-native"
)

add_custom_target(run-aot-e2e
        COMMAND sh -c "$<TARGET_FILE:aot-e2e-runner> $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
        DEPENDS aot-e2e-runner aot-port-host ${AOT_E2E_BOOTSTRAP_DEPS}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        USES_TERMINAL
        COMMENT "Running AOT E2E tests via eco-boot-2.js + eco-boot-native"
)
endif() # NOT WIN32 (mlir-equivalence + aot-e2e-runner)

endif() # ECO_NATIVE_BACKEND (native tests)

# The JVM self-tests and the box census agent (test/jvm/CMakeLists.txt: jvm-selftest,
# jvm-box-census), before the E2E targets below that depend on jvm-box-census.
if(ECO_JVM_BACKEND)
    add_subdirectory(jvm)
endif()

# The JVM backend's E2E runner (plans/jvm-backend-07-e2e-runner.md, plans/jvm-phase2-03-runner.md),
# a sibling of run-js-e2e: test/scripts/run-jvm-e2e.js compiles each selected test of
# test/jvm/manifest.tsv under the JVM profile (through test/scripts/jvm-compile-corpus.sh, which
# verifies with ecoc, or with eco-jvmc in a tree without the native backend), lowers it with eco-jvmc, runs it on the pinned JDK with the in-process HTTP test server
# and the Java port hosts (test/jvm/hosts), and matches its directives; report in
# build/test-jvm/report.tsv (+ .suites.tsv, .buckets.txt, .kernels.tsv).
#   jvm-e2e          phase 1's gate G1 (961 tests)
#   jvm-e2e-full     tier e2e: the 22 suites the native `test` binary registers (1,919 tests)
#   jvm-e2e-stress   tier stress: stress-elm with small flags (-n 10 -m 50, seed 1)
#   jvm-e2e-compile  compile tiers e2e and stress only, what is stale, 8 at once (resumable)
#   jvm-e2e-forbid   tiers e2e and stress under the box census in forbid mode: a box outside the
#                    run-time allow-list (test/jvm/box-allowlist.md) fails its test.
#                    (phase 4 sub-plan 09; not in full)
# Not part of full/check until green (plans/jvm-phase2-06-e2e-full.md).
# Usage: cmake --build build --target jvm-e2e-full
#        TEST_FILTER=AddTest cmake --build build --target jvm-e2e   (comma-separated substrings)
# compiler/ and runtime/src/codegen/ are added after test/, so the tool targets are attached at
# the end of the configure, and only if they exist.
if(ECO_JVM_BACKEND AND NOT WIN32)
    find_program(NODE_EXECUTABLE node REQUIRED)
    set(_eco_jvm_e2e_cmd ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scripts/run-jvm-e2e.js
        --build-dir ${CMAKE_BINARY_DIR} --repo-root ${CMAKE_SOURCE_DIR}
        --java ${ECO_JAVA} --runtime-jar ${ECO_JVM_RUNTIME_JAR}
        --jvmc ${CMAKE_BINARY_DIR}/runtime/src/codegen/jvm/eco-jvmc)
    add_custom_target(jvm-e2e
        COMMAND ${_eco_jvm_e2e_cmd} --gate G1
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the JVM backend's E2E tests (test/jvm/manifest.tsv, gate G1)"
    )
    add_custom_target(jvm-e2e-full
        COMMAND ${_eco_jvm_e2e_cmd} --tier e2e
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the JVM backend's E2E tests (test/jvm/manifest.tsv, tier e2e)"
    )
    add_custom_target(jvm-e2e-stress
        COMMAND ${_eco_jvm_e2e_cmd} --tier stress --stress-flags n=10,m=50,seed=1
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the JVM backend's stress tier (stress-elm, -n 10 -m 50)"
    )
    add_custom_target(jvm-e2e-forbid
        COMMAND ${_eco_jvm_e2e_cmd} --tier e2e,stress --stress-flags n=10,m=50,seed=1 --box-forbid
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the JVM E2E and stress tiers in box forbid mode (test/jvm/box-allowlist.md)"
    )
    add_custom_target(jvm-e2e-compile
        COMMAND ${_eco_jvm_e2e_cmd} --tier e2e,stress --compile-only --compile-jobs 8
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Compiling the JVM E2E corpus (tiers e2e and stress; only what is stale)"
    )
    # The deferred call runs in the top-level directory's scope, so the target list is spelled
    # here rather than read from a variable set in this directory (which it would not see).
    function(_eco_jvm_e2e_deps)
        set(_eco_jvm_e2e_targets jvm-e2e jvm-e2e-full jvm-e2e-stress jvm-e2e-compile jvm-e2e-forbid)
        foreach(_t eco-jvmc jvm-runtime jvm-jdk guida ecoc jvm-box-census)
            if(TARGET ${_t})
                # jvm-box-census too: the runner enforces the `-- BOXES:` tests by default
                # (--enforce-boxes), which needs the agent on every run, not only in forbid mode.
                foreach(_e ${_eco_jvm_e2e_targets})
                    if(NOT _e STREQUAL "jvm-e2e-compile" OR _t STREQUAL "guida" OR _t STREQUAL "ecoc")
                        add_dependencies(${_e} ${_t})
                    endif()
                endforeach()
            else()
                message(STATUS "jvm-e2e: target ${_t} is not defined; jvm-e2e does not build it")
            endif()
        endforeach()
    endfunction()
    cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL _eco_jvm_e2e_deps)

    # The hand-written .mlir fixtures (test/codegen, test/span-codegen) on the JVM: the `run` rows of
    # test/jvm/fixtures-manifest.tsv through test/scripts/run-jvm-fixtures.js
    # (design_docs/jvm-backend/lowering.md §6). Not part of full/check.
    add_custom_target(jvm-fixtures
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scripts/run-jvm-fixtures.js
            --build-dir ${CMAKE_BINARY_DIR} --repo-root ${CMAKE_SOURCE_DIR}
            --java ${ECO_JAVA} --runtime-jar ${ECO_JVM_RUNTIME_JAR}
            --jvmc ${CMAKE_BINARY_DIR}/runtime/src/codegen/jvm/eco-jvmc
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the .mlir fixtures on the JVM (test/jvm/fixtures-manifest.tsv)"
    )
    function(_eco_jvm_fixtures_deps)
        foreach(_t eco-jvmc jvm-runtime jvm-jdk)
            if(TARGET ${_t})
                add_dependencies(jvm-fixtures ${_t})
            endif()
        endforeach()
    endfunction()
    cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL _eco_jvm_fixtures_deps)
endif()

# Weak-memory companions W1-W5 of the GC's TLA+ models: the genmc-check target
# (test/genmc/CMakeLists.txt; option ECO_GENMC).
if(ECO_NATIVE_BACKEND)
    add_subdirectory(genmc)
endif()
