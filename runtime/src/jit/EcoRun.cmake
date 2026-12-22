# eco-run: runs a whole-program eco MLIR file in memory on the lazy JIT engine
# (plans/eco-run-jit-07-host-binary.md; engine: EcoProgramLoader, plans/eco-run-jit-05-lazy-engine.md).
# Included from runtime/src/codegen/CMakeLists.txt after EcoProgramLoader, whose LLVM/MLIR setup
# it uses. Every runtime and kernel symbol JIT code may call comes from the generated table
# (plans/eco-run-jit-03-symbol-table.md): no --whole-archive of kernels, no exported symbols,
# no dlsym. No archive holding eco_native_stub.cpp (EcoEntryStatic, EcoEmbedStatic) is linked
# (plans/eco-run-jit-03-symbol-table.md, H1); the stand-ins come as an object (below).
include(${CMAKE_SOURCE_DIR}/cmake/EcoMuslAllocator.cmake)

set(_eco_run_dir ${CMAKE_SOURCE_DIR}/runtime/src/jit)

# The string `eco --version` prints (cmake/EcoVersion.cmake, included by the top-level
# CMakeLists.txt; plans/eco-run-jit-15-tooling-and-release.md, D9).
set(_eco_run_version "${ECO_VERSION_USER_FACING}")

# The eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md, Design 5-11): LLVM Support
# only, no MLIR and no runtime.
add_library(EcoRunCache STATIC ${_eco_run_dir}/EcoRunCache.cpp ${_eco_run_dir}/EcoRunProfile.cpp)
target_include_directories(EcoRunCache PUBLIC ${_eco_run_dir})
target_link_libraries(EcoRunCache PUBLIC LLVMSupport Threads::Threads)
target_compile_features(EcoRunCache PUBLIC cxx_std_20)

# The JIT code map and the crash reporter: no LLVM headers; Release builds without assertions,
# like the runtime eco-run hosts (plans/eco-run-jit-15-tooling-and-release.md D6). The runtime
# index reads 03's table (JitSymbolTable.h); its definitions come from EcoJitSymbols and
# JitEngineSymbols.cpp, which eco-run links.
add_library(EcoRunCrashReport STATIC ${_eco_run_dir}/JitCodeMap.cpp ${_eco_run_dir}/JitCrashReport.cpp)
target_include_directories(EcoRunCrashReport PUBLIC ${_eco_run_dir}
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(EcoRunCrashReport PRIVATE cxx_std_20)
eco_runtime_asserts(EcoRunCrashReport)

# The tooling switches, the code-map listener and the perf map (JitTooling.cpp), and under JITLink
# on Linux jitdump and debugger registration (JitDebugRegistration.cpp, LLVM's perf plugin and
# GDB JIT interface); plans/eco-run-jit-15-tooling-and-release.md D1-D5.
add_library(EcoRunDriver STATIC ${_eco_run_dir}/EcoRunDriver.cpp ${_eco_run_dir}/EcoRunBuildId.cpp
    ${_eco_run_dir}/JitTooling.cpp
    $<$<PLATFORM_ID:Linux>:${_eco_run_dir}/JitDebugRegistration.cpp>)
target_include_directories(EcoRunDriver PUBLIC ${_eco_run_dir})
target_include_directories(EcoRunDriver PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_link_libraries(EcoRunDriver PUBLIC EcoProgramLoader EcoJitSymbols EcoRunCrashReport
    LLVMOrcDebugging LLVMOrcTargetProcess)
target_link_libraries(EcoRunDriver PRIVATE EcoRunCache)
target_compile_features(EcoRunDriver PRIVATE cxx_std_20)
target_compile_options(EcoRunDriver PRIVATE -Wno-ambiguous-reversed-operator
    $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(EcoRunDriver)
target_compile_definitions(EcoRunDriver PRIVATE ECO_RUN_VERSION="${_eco_run_version}")

add_executable(eco-run ${_eco_run_dir}/eco_run_main.cpp)
# eco-run's own identity for the object cache (plans/eco-run-jit-13-warm-start-cache.md,
# Design 3). LLD and BFD accept it; the last --build-id on the line wins over the driver's default.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(eco-run PRIVATE "LINKER:--build-id=sha1")
endif()
target_compile_features(eco-run PRIVATE cxx_std_20)
target_link_libraries(eco-run PRIVATE EcoRunDriver EcoRuntimeStatic)
# HEAP_101: the GC stack walk's private unwinder copy (cmake/EcoPrivateUnwind.cmake).
target_link_libraries(eco-run PRIVATE eco::private_unwind)
# The table pulls EcoKernel_NativeDriver, which also calls eco_jvm_lower_to_jar. eco-run has no JVM
# backend, so the weak stand-ins of eco_native_stub.cpp are linked as an object, as for ecoc (never
# from an archive, where archive order could decide): eco_jvm_lower_to_jar stays the stand-in
# (returns -1 with a message), and eco_native_lower_and_link(_bytes) bind to EcoNativeDriver.cpp's
# strong definitions, which EcoRunDriver always pulls (initializeLLVMNativeTarget).
target_sources(eco-run PRIVATE
    $<$<NOT:$<PLATFORM_ID:Windows>>:${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_native_stub.cpp>)
if(ECO_STATIC AND NOT ECO_STATIC_MUSL)
    target_link_options(eco-run PRIVATE -static-libstdc++ -static-libgcc
        -Wl,--allow-multiple-definition)
endif()
eco_link_musl_memfuncs_and_allocator(eco-run)

# eco-run-tiertest: eco-run with the test host's tiering switches
# (plans/eco-run-tiering-06-tier-scheduler.md, Design 10; EcoTierTesting.h). The driver is compiled
# again with ECO_RUN_TIER_TESTING, which adds the ECO_RUN_TIER_TEST_* variables, the per-program
# check that tier-1 code ran and the check at exit that no tier work is in flight. The eco-run that
# is installed has none of them. Not built by ALL, not installed, never shipped.
add_library(EcoRunDriverTierTest STATIC EXCLUDE_FROM_ALL ${_eco_run_dir}/EcoRunDriver.cpp
    ${_eco_run_dir}/EcoRunBuildId.cpp ${_eco_run_dir}/JitTooling.cpp
    $<$<PLATFORM_ID:Linux>:${_eco_run_dir}/JitDebugRegistration.cpp>)
target_include_directories(EcoRunDriverTierTest PUBLIC ${_eco_run_dir})
target_include_directories(EcoRunDriverTierTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_link_libraries(EcoRunDriverTierTest PUBLIC EcoProgramLoader EcoJitSymbols EcoRunCrashReport
    LLVMOrcDebugging LLVMOrcTargetProcess)
# The test host's copy of the cache (tiering 12, ECO_RUN_TIER_TEST_CACHE_SETTLE): compiled again
# with ECO_RUN_CACHE_SETTLE, which adds `Cache::waitIdleForTest`, so a test host can wait for the
# writer before it exits. The EcoRunCache library that eco-run links has no such call (M8).
add_library(EcoRunCacheTierTest STATIC EXCLUDE_FROM_ALL ${_eco_run_dir}/EcoRunCache.cpp
    ${_eco_run_dir}/EcoRunProfile.cpp)
target_include_directories(EcoRunCacheTierTest PUBLIC ${_eco_run_dir})
target_link_libraries(EcoRunCacheTierTest PUBLIC LLVMSupport Threads::Threads)
target_compile_features(EcoRunCacheTierTest PUBLIC cxx_std_20)
target_compile_definitions(EcoRunCacheTierTest PRIVATE ECO_RUN_CACHE_SETTLE=1)
target_link_libraries(EcoRunDriverTierTest PRIVATE EcoRunCacheTierTest)
target_compile_features(EcoRunDriverTierTest PRIVATE cxx_std_20)
target_compile_options(EcoRunDriverTierTest PRIVATE -Wno-ambiguous-reversed-operator
    $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(EcoRunDriverTierTest)
target_compile_definitions(EcoRunDriverTierTest PRIVATE ECO_RUN_VERSION="${_eco_run_version}"
    ECO_RUN_TIER_TESTING=1 ECO_RUN_CACHE_SETTLE=1)

add_executable(eco-run-tiertest EXCLUDE_FROM_ALL ${_eco_run_dir}/eco_run_main.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(eco-run-tiertest PRIVATE "LINKER:--build-id=sha1")
endif()
target_compile_features(eco-run-tiertest PRIVATE cxx_std_20)
target_link_libraries(eco-run-tiertest PRIVATE EcoRunDriverTierTest EcoRuntimeStatic)
target_link_libraries(eco-run-tiertest PRIVATE eco::private_unwind)
target_sources(eco-run-tiertest PRIVATE
    $<$<NOT:$<PLATFORM_ID:Windows>>:${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_native_stub.cpp>)
if(ECO_STATIC AND NOT ECO_STATIC_MUSL)
    target_link_options(eco-run-tiertest PRIVATE -static-libstdc++ -static-libgcc
        -Wl,--allow-multiple-definition)
endif()
eco_link_musl_memfuncs_and_allocator(eco-run-tiertest)

# Release eco-run is stripped except the two symbols gdb uses to find JIT code
# (plans/eco-run-jit-15-tooling-and-release.md D5, D10; SYS_012). It is installed with
# install(PROGRAMS) (compiler/CMakeLists.txt), so CPack's strip (CPACK_STRIP_FILES) does not
# strip it again.
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT WIN32)
    if(APPLE)
        add_custom_command(TARGET eco-run POST_BUILD
            COMMAND ${CMAKE_STRIP} -S -x $<TARGET_FILE:eco-run> VERBATIM)
    else()
        add_custom_command(TARGET eco-run POST_BUILD
            COMMAND ${CMAKE_STRIP} --strip-all
                    --keep-symbol=__jit_debug_register_code
                    --keep-symbol=__jit_debug_descriptor
                    $<TARGET_FILE:eco-run>
            VERBATIM)
    endif()
endif()

# The archives check-run-cache-env.py scans (plans/eco-run-jit-13-warm-start-cache.md,
# Design 4.7, JITC_002): lowering code, and the engine and driver code around it.
if(TARGET EcoProgramLoader AND TARGET EcoRunDriver)
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt CONTENT
"lowering $<TARGET_FILE:EcoPasses>
lowering $<TARGET_FILE:EcoDialect>
lowering $<TARGET_FILE:EcoNativeDriverStatic>
loader $<TARGET_FILE:EcoProgramLoader>
loader $<TARGET_FILE:EcoRunDriver>
loader $<TARGET_FILE:EcoRunCache>
")
endif()

# The eco-run object cache's tests (plans/eco-run-jit-13-warm-start-cache.md): the store's unit
# tests, the digest tests and the entry tool the E2E tests use. None is built by ALL, installed
# or shipped. The cache's source is compiled again for its test with ECO_RUN_CACHE_TESTING, which
# adds the test seams; the EcoRunCache library that eco-run links has none (M8). Children are
# started with spawnChild (SYS_007, SYS_008), so Spawn.cpp is compiled in (with this directory's
# ECO_SPAWN_HAVE_ADDCHDIR_NP property).
if(NOT WIN32)
    add_executable(eco-run-cache-test EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/test/jit/EcoRunCacheTest.cpp ${_eco_run_dir}/EcoRunCache.cpp
        ${CMAKE_SOURCE_DIR}/test/jit/EcoRunProfileTest.cpp ${_eco_run_dir}/EcoRunProfile.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../platform/Spawn.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../platform/SignalReserve.cpp)
    target_compile_definitions(eco-run-cache-test PRIVATE ECO_RUN_CACHE_TESTING=1)
    target_include_directories(eco-run-cache-test PRIVATE ${_eco_run_dir}
        ${CMAKE_CURRENT_SOURCE_DIR}/../platform ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(eco-run-cache-test PRIVATE LLVMSupport Threads::Threads)
    target_compile_features(eco-run-cache-test PRIVATE cxx_std_20)
    target_compile_options(eco-run-cache-test PRIVATE -fexceptions)
    eco_drop_no_exceptions_define(eco-run-cache-test)

    add_executable(eco-run-cache-tool EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/test/jit/eco-run-cache-tool.cpp)
    target_link_libraries(eco-run-cache-tool PRIVATE EcoRunCache)

    # The digest and key sources are compiled in, with only the MLIR libraries they use: linking
    # EcoProgramLoader instead lets the linker pull its JIT members (and through the symbol table
    # every kernel) into a host without a runtime, whenever an LLVM archive member happens to
    # reference a weak inline function one of those members also defines (std::string::swap on
    # the LLVM built without assertions).
    add_executable(eco-unit-digest-test EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/test/jit/EcoUnitDigestTest.cpp ${_eco_run_dir}/EcoUnitDigest.cpp
        ${_eco_run_dir}/EcoUnitLoweringKey.cpp)
    target_include_directories(eco-unit-digest-test PRIVATE ${_eco_run_dir} ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(eco-unit-digest-test PRIVATE MLIRLLVMDialect MLIRParser MLIRIR LLVMSupport)
    target_compile_features(eco-unit-digest-test PRIVATE cxx_std_20)
    target_compile_options(eco-unit-digest-test PRIVATE -Wno-ambiguous-reversed-operator)

    add_custom_target(run-eco-run-cache-test
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        COMMAND $<TARGET_FILE:eco-run-cache-test> ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        DEPENDS eco-run-cache-test
        USES_TERMINAL)
    add_custom_target(run-eco-unit-digest-test
        COMMAND $<TARGET_FILE:eco-unit-digest-test>
        DEPENDS eco-unit-digest-test
        USES_TERMINAL)
endif()
