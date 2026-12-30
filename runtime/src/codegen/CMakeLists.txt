# CMakeLists.txt for the native code generation (MLIR passes, LLVM lowering, the drivers), the
# runtime libraries programs link, and, from subdirectories, the eco dialect (dialect/, shared by
# both backends) and the JVM code generation (jvm/).
#
# Prerequisites:
#   - LLVM/MLIR at the llvm-project commit deps/versions.env pins
#
# Generated headers: the dialect's TableGen output under dialect/include/eco/ (dialect/CMakeLists.txt),
# EcoBootConfig.h under ${CMAKE_CURRENT_BINARY_DIR}/include/eco/.

# plans/spawn-not-fork.md: ../platform/Spawn.cpp (the one spawn primitive, in
# every runtime library below) uses posix_spawn_file_actions_addchdir_np where
# it exists (glibc >= 2.29, musl >= 1.1.24, macOS >= 10.15); without it the
# child runs through /bin/sh to cd.
if(NOT WIN32)
    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(posix_spawn_file_actions_addchdir_np "spawn.h"
        ECO_SPAWN_HAVE_ADDCHDIR_NP)
    if(ECO_SPAWN_HAVE_ADDCHDIR_NP)
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/../platform/Spawn.cpp
            PROPERTIES COMPILE_DEFINITIONS ECO_SPAWN_HAVE_ADDCHDIR_NP=1)
    endif()
endif()

# Note: elm-kernel is included from the top-level CMakeLists.txt
# The ElmKernel target is available for linking.

# GC debug assertions: default ON for Debug builds, OFF for Release.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    option(ECO_GC_DEBUG "Enable runtime GC debug checks (nursery stale-pointer detection)" ON)
else()
    option(ECO_GC_DEBUG "Enable runtime GC debug checks (nursery stale-pointer detection)" OFF)
endif()

option(ECO_LOWERING_VALIDATION "Enable validation-only lowering passes (cse_safe purity audit, post-RS4GC ptr<1>↔i64 boundary verifier; slow, independent of ECO_GC_DEBUG)" OFF)

# Stage D archive-only mode (ECO_GLIBC_OUTPUT_RUNTIME): everything MLIR
# is gated off — find_package(MLIR), TableGen, the dialect/pass/driver
# targets and eco-boot-native. What remains is the toolchain-independent
# half this file also owns: the EcoEntry/Embed/NodeGlue/RuntimeStatic
# targets, the kernel module lists, linker/crt discovery and the
# EcoBootConfig.h generation. This is what lets the glibc-runtime Docker
# stage run on a plain debian image with apt packages instead of the
# multi-hour eco-llvm-debian source image.
# See plans/stage-d-hybrid-link-profiles.md (step 2).
if(NOT ECO_GLIBC_OUTPUT_RUNTIME)

# Find MLIR package (this also finds LLVM)
find_package(MLIR REQUIRED CONFIG)

# llvm-nm of the LLVM tree, for the JIT symbol table, and MLIR's list of LLVM intrinsic ops, for
# the libcall-probe guard (plans/eco-run-jit-03-symbol-table.md). Both cached, so
# runtime/src/jit/symbols sees them.
find_program(ECO_LLVM_NM NAMES llvm-nm HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
if(NOT ECO_LLVM_NM)
    find_program(ECO_LLVM_NM NAMES llvm-nm REQUIRED)
endif()
find_file(ECO_MLIR_INTRINSIC_OPS_INC mlir/Dialect/LLVMIR/LLVMIntrinsicOps.h.inc
          HINTS ${MLIR_INCLUDE_DIRS} NO_DEFAULT_PATH REQUIRED)

message(STATUS "Using MLIRConfig.cmake in: ${MLIR_DIR}")
message(STATUS "Using LLVMConfig.cmake in: ${LLVM_DIR}")

# The LLVM found must be the llvm-project commit deps/versions.env pins, and a
# build tree stays on the commit it was configured against.
include("${CMAKE_SOURCE_DIR}/cmake/EcoLlvmPin.cmake")
eco_check_llvm_pin()

# Add MLIR and LLVM CMake modules to the module path
list(APPEND CMAKE_MODULE_PATH "${MLIR_CMAKE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${LLVM_CMAKE_DIR}")

# Include MLIR and LLVM CMake utilities
include(TableGen)
include(AddLLVM)
include(AddMLIR)
include(HandleLLVMOptions)

# Include directories for MLIR/LLVM headers
include_directories(${LLVM_INCLUDE_DIRS})
include_directories(${MLIR_INCLUDE_DIRS})

# Modular MAX (cmake/EcoMax.cmake): the run-time loader, its module check and
# the smoke test, built when ECO_MAX turns MAX on. It uses MLIR, set up above.
if(ECO_NATIVE_BACKEND)
    add_subdirectory("${CMAKE_SOURCE_DIR}/runtime/src/max" "${CMAKE_BINARY_DIR}/runtime/src/max")
endif()

# createEcoTargetMachine (EcoBackend.cpp) stamps AOT objects with the same
# minimum macOS version as eco itself; see ECO_MACOS_MIN in the top-level
# CMakeLists.txt.
if(APPLE)
    add_compile_definitions(ECO_MACOS_MIN="${ECO_MACOS_MIN}")
endif()

# --- LLVM/MLIR linkage -------------------------------------------------------
# Every platform links LLVM/MLIR as static component archives from a tree built
# at the llvm-project commit deps/versions.env pins: /opt/llvm-mlir on Linux,
# experiments/win-llvm-build on Windows, experiments/mac-llvm-build on macOS. macOS used brew's aggregate
# libLLVM/libMLIR dylibs until plans/mac-self-contained-bundle.md step 2,
# which the shipped eco could not rely on; with no dylib in the tree there is
# exactly one copy of LLVM/MLIR global state per binary everywhere.

else()
    # Replicate the semantically relevant compile flags HandleLLVMOptions
    # would have injected for this directory's surviving targets
    # (EcoRuntimeStatic & friends), so the staged glibc archives match the
    # full build's codegen. Verified against the full build's compile
    # commands; EH is per-target opt-in ($<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>) in both modes.
    add_compile_options(
        -ffunction-sections -fdata-sections
        -fno-semantic-interposition -fvisibility-inlines-hidden)
endif()

# MSVC: llvm_update_compile_flags (run by add_mlir_library and add_llvm_executable) gives every
# target that does not set LLVM_REQUIRES_EH the definition _HAS_EXCEPTIONS=0, which switches the
# MSVC STL's std::exception to its no-exceptions layout (a bare message pointer, never copied).
# The targets below re-enable EH with /EHsc and throw std exceptions that test and runtime code
# built with exceptions catch: a std::invalid_argument thrown by HeapConfigJson.cpp was destroyed
# by the other layout's destructor, which freed its string-literal message, and test.exe died
# with 0xC0000374 (STATUS_HEAP_CORRUPTION). Drop the definition from those targets.
function(eco_drop_no_exceptions_define target)
    if(NOT MSVC)
        return()
    endif()
    get_target_property(_defs ${target} COMPILE_DEFINITIONS)
    if(_defs)
        list(REMOVE_ITEM _defs _HAS_EXCEPTIONS=0)
        set_property(TARGET ${target} PROPERTY COMPILE_DEFINITIONS "${_defs}")
    endif()
endfunction()

# Assertions in the runtime archives every program links (EcoRuntimeStatic, EcoEntryStatic,
# EcoEmbedStatic, EcoNodeGlue) follow ECO_ASSERTS_ON, which is OFF for Release. HandleLLVMOptions
# (above) adds -UNDEBUG to every C/C++ compile in this directory when LLVM was built with
# assertions, as our LLVM images were until 2026-12-15, which kept assert() alive in the release
# bundle's runtime (plans/bundle-runtime-performance.md, C). These targets include no LLVM/MLIR headers, so they
# can re-define NDEBUG; as a compile option it comes after the directory's -UNDEBUG. Targets
# that use LLVM/MLIR headers keep LLVM's setting.
function(eco_runtime_asserts target)
    if(ECO_ASSERTS_ON)
        target_compile_options(${target} PRIVATE -UNDEBUG)
    else()
        target_compile_options(${target} PRIVATE -DNDEBUG)
    endif()
endfunction()

# Include directory for generated headers
include_directories(${CMAKE_CURRENT_BINARY_DIR}/include)

# Include directory for source headers (Passes.h, EcoBackend.h, dialect/EcoDialect.h, ...)
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

if(NOT ECO_GLIBC_OUTPUT_RUNTIME)

# Add LLVM definitions. HandleLLVMOptions (included above) rewrites
# LLVM_DEFINITIONS into a single space-joined string built from the
# top-level directory's COMPILE_DEFINITIONS — which folds in this project's
# own add_compile_definitions (ECO_GC_DEBUG, ENABLE_GC_STATS, ...). Passing
# that unsplit makes add_definitions() treat the whole string as ONE -D flag
# (e.g. -DECO_GC_DEBUG="1 -DENABLE_GC_STATS=1"), redefining the macro to a
# value the preprocessor can't evaluate in #if. Split it back into flags.
separate_arguments(_llvm_defs NATIVE_COMMAND "${LLVM_DEFINITIONS}")
add_definitions(${_llvm_defs})

# The eco dialect (Ops.td and the Eco*Ops.td it includes, EcoDialect, EcoOps): its own directory,
# shared by the native and the JVM backends. It sets ECO_DIALECT_INC_DIR (the TableGen output root,
# holding eco/*.inc) and ECO_TABLEGEN_OUTPUTS here; the generated headers go on this directory's
# include path so every target below finds "eco/EcoOps.h.inc" as before.
add_subdirectory(dialect)
include_directories(${ECO_DIALECT_INC_DIR})

# A JVM-only configure (ECO_NATIVE_BACKEND off, the `jvm` preset) stops here: the eco dialect and
# the JVM code generation (jvm/), no native pass, driver, runtime library or LLVM code generation.
if(NOT ECO_NATIVE_BACKEND)
    add_subdirectory(jvm)
    return()
endif()

# threaded-gc-01 (plans/threaded-gc-01-stable-metadata.md P§9a): align loops in
# the old-gen GC to 64 bytes. The major-GC mark loop (markChildren's field
# walk) is latency-bound and alignment-sensitive: an unrelated code-size change
# elsewhere in OldGenSpace.cpp moved it off a 64-byte boundary and cost +4.5 %
# mark time with IDENTICAL instructions; -falign-loops=64 measured back to the
# control (7,571-7,620 ms vs 7,558). Pinning the alignment keeps later edits to
# this file from reintroducing a phantom regression.
if(NOT MSVC)
    set_source_files_properties(../allocator/OldGenSpace.cpp
        PROPERTIES COMPILE_OPTIONS "-falign-loops=64")
endif()


# All EcoPasses sources transitively include EcoOps.cpp.inc / EcoOps.h.inc via
# EcoDialect.h (the span ops among them, from EcoSpanOps.td). Re-declaring
# the dependency explicitly guards against stale ninja depfiles after .td edits.
set_source_files_properties(
    Passes/RCElimination.cpp
    Passes/EcoDensifyTypeIds.cpp
    Passes/EcoPAPSimplify.cpp
    Passes/EcoCompareCaseRewrite.cpp
    Passes/EcoUnconsFusion.cpp
    Passes/EcoListFusion.cpp
    Passes/EcoOwnerTokens.cpp
    Passes/EcoScopes.cpp
    Passes/EcoStackObjects.cpp
    Passes/JoinpointNormalization.cpp
    Passes/EcoControlFlowToSCF.cpp
    Passes/EcoListTemplate.cpp
    Passes/EcoSpanTemplate.cpp
    Passes/EcoEarlyGcFreeCensus.cpp
    Passes/EcoListCursor.cpp
    Passes/UndefinedFunction.cpp
    Passes/CheckEcoClosureCaptures.cpp
    Passes/EcoFoldProject.cpp
    Passes/EcoGCPrepare.cpp
    Passes/EcoMarkGCLeafCalls.cpp
    Passes/EcoGCLivenessAudit.cpp
    Passes/EcoToLLVM.cpp
    Passes/EcoToLLVMRuntime.cpp
    Passes/EcoToLLVMTypes.cpp
    Passes/EcoToLLVMHeap.cpp
    Passes/EcoToLLVMValueAgg.cpp
    Passes/EcoToLLVMClosures.cpp
    Passes/EcoToLLVMControlFlow.cpp
    Passes/EcoToLLVMArith.cpp
    Passes/EcoToLLVMGlobals.cpp
    Passes/EcoToLLVMErrorDebug.cpp
    Passes/EcoToLLVMFunc.cpp
    Passes/EcoGCStrategy.cpp
    Passes/EcoPtrIntVerify.cpp
    Passes/EcoBoxedStoreVerify.cpp
    Passes/SpanToLLVM.cpp
    PROPERTIES OBJECT_DEPENDS "${ECO_TABLEGEN_OUTPUTS}"
)

#------------------------------------------------------------------------------
# Create a library for Eco passes
#------------------------------------------------------------------------------

set(ECO_ECOPASSES_MLIR_LIBS
    MLIRIR MLIRAnalysis MLIRSupport MLIRPass MLIRTransforms MLIRFuncDialect
    MLIRArithDialect MLIRControlFlowDialect MLIRSCFDialect MLIRLLVMDialect
    MLIRLLVMCommonConversion MLIRFuncToLLVM MLIRArithToLLVM
    MLIRControlFlowToLLVM MLIRSCFToControlFlow MLIRReconcileUnrealizedCasts)

add_mlir_library(EcoPasses
    Passes/RCElimination.cpp
    Passes/EcoDensifyTypeIds.cpp
    Passes/EcoPAPSimplify.cpp
    Passes/EcoCompareCaseRewrite.cpp
    Passes/EcoUnconsFusion.cpp
    Passes/EcoListFusion.cpp
    Passes/EcoOwnerTokens.cpp
    Passes/EcoScopes.cpp
    Passes/EcoStackObjects.cpp
    Passes/JoinpointNormalization.cpp
    Passes/EcoControlFlowToSCF.cpp
    Passes/EcoListTemplate.cpp
    Passes/EcoSpanTemplate.cpp
    Passes/EcoEarlyGcFreeCensus.cpp
    Passes/EcoListCursor.cpp
    Passes/EcoTailConversions.cpp
    Passes/EcoCapHoistCore.cpp
    Passes/EcoCapHoistPlan.cpp
    Passes/EcoGcFreePropagation.cpp
    Passes/EcoReachability.cpp
    Passes/EcoSymbolGraph.cpp
    Passes/EcoSymbolScan.cpp
    Passes/EcoDeferredBodies.cpp
    Passes/UndefinedFunction.cpp
    Passes/CheckEcoClosureCaptures.cpp
    # GC preparation pass (root sets, allocation grouping)
    Passes/EcoFoldProject.cpp
    Passes/EcoGCPrepare.cpp
    Passes/EcoMarkGCLeafCalls.cpp
    # GC liveness audit (debug-only verification)
    Passes/EcoGCLivenessAudit.cpp
    # EcoToLLVM modular pass files
    Passes/EcoToLLVM.cpp
    Passes/EcoToLLVMRuntime.cpp
    Passes/EcoToLLVMTypes.cpp
    Passes/EcoToLLVMHeap.cpp
    # Phase 0 escape-analysis plumbing — value-level aggregates
    Passes/EcoToLLVMValueAgg.cpp
    Passes/EcoToLLVMClosures.cpp
    Passes/EcoToLLVMControlFlow.cpp
    Passes/EcoToLLVMArith.cpp
    Passes/EcoToLLVMGlobals.cpp
    Passes/EcoToLLVMErrorDebug.cpp
    Passes/EcoToLLVMFunc.cpp
    # GC strategy registration + post-MLIR LLVM IR passes
    Passes/EcoGCStrategy.cpp
    # Post-RS4GC ptr<1>↔i64 boundary verifier (gated by ECO_LOWERING_VALIDATION)
    Passes/EcoPtrIntVerify.cpp
    # Pre-store stale-HPointer barrier on direct boxed-slot stores (gated by ECO_LOWERING_VALIDATION)
    Passes/EcoBoxedStoreVerify.cpp
    # eco.span (span fusion) lowering
    Passes/SpanToLLVM.cpp

    PARTIAL_SOURCES_INTENDED

    ADDITIONAL_HEADER_DIRS
    ${ECO_DIALECT_INC_DIR}/eco

    DEPENDS
    EcoOpsIncGen

    LINK_LIBS PUBLIC
    EcoDialect
    ${ECO_ECOPASSES_MLIR_LIBS}
)

target_compile_features(obj.EcoPasses PRIVATE cxx_std_17)
target_compile_options(obj.EcoPasses PRIVATE -Wno-ambiguous-reversed-operator)
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(obj.EcoPasses PRIVATE ECO_LOWERING_VALIDATION=1)
endif()

#------------------------------------------------------------------------------
# Build the ecogen executable (legacy, for parsing only)
#------------------------------------------------------------------------------

add_llvm_executable(ecogen
    ../ecogen.cpp
    PARTIAL_SOURCES_INTENDED
)

target_include_directories(ecogen PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)

set(ECO_ECOGEN_MLIR_LLVM_LIBS MLIRIR MLIRParser MLIRSupport MLIRFuncDialect LLVMSupport)

target_link_libraries(ecogen PRIVATE
    EcoDialect
    ${ECO_ECOGEN_MLIR_LLVM_LIBS}
)

target_compile_features(ecogen PRIVATE cxx_std_17)
target_compile_options(ecogen PRIVATE -Wno-ambiguous-reversed-operator)

#------------------------------------------------------------------------------
# Build the ecoc executable (full compiler with lowering and JIT)
#------------------------------------------------------------------------------

add_llvm_executable(ecoc
    ecoc.cpp
    ../allocator/StackMap.cpp
    ../allocator/StackUnwind.cpp
    ../allocator/RuntimeExports.cpp
    ../allocator/Allocator.cpp
    ../allocator/GCHelperPool.cpp
    ../allocator/GCFork.cpp
    ../allocator/PageWork.cpp
    ../allocator/LargeObjectSpace.cpp
    ../allocator/P1Census.cpp
    ${ECO_ALLOCATOR_PLATFORM_SRCS_RELATIVE}
    ../allocator/HeapConfigJson.cpp
    ../allocator/NurserySpace.cpp
    ../allocator/NurseryParallel.cpp
    ../allocator/NurseryRegion.cpp
    ../allocator/NurseryTenure.cpp
    ../allocator/OldGenTenure.cpp
    ../allocator/OldGenSpace.cpp
    ../allocator/PermanentSpace.cpp
    ../allocator/ObjectStack.cpp
    ../allocator/OwnerTokens.cpp
    ../allocator/Scopes.cpp
    ../allocator/SnapshotSpace.cpp
    ../allocator/SnapshotStore.cpp
    ../allocator/DirectStore.cpp
    ../allocator/ExternalBody.cpp
    ../allocator/RootSet.cpp
    ../allocator/ThreadLocalHeap.cpp
    ../allocator/GCStats.cpp
    ../allocator/StringOps.cpp
    ../allocator/ValueHash.cpp
    ../allocator/TypeGraph.cpp
    ../allocator/JsonMapping.cpp
    ../allocator/ElmCoreContainers.cpp
    ../allocator/DynamicBuilder.cpp
    ../allocator/Crc32c.cpp
    ../allocator/ListOps.cpp
    ../allocator/BytesOps.cpp
    ../allocator/ElmBytesRuntime.cpp
    ../platform/Scheduler.cpp
    ../platform/TimerService.cpp
    ../platform/WaitService.cpp
    ../platform/Spawn.cpp
    ../platform/SignalReserve.cpp
    ../platform/HttpService.cpp
    ../platform/PlatformRuntime.cpp
    ../platform/PortRuntime.cpp
    ../platform/ProgramStart.cpp
    ../embed/EcoValue.cpp
    ../embed/EcoBuilder.cpp
    PARTIAL_SOURCES_INTENDED
)

target_include_directories(ecoc PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../jit
    ${CMAKE_CURRENT_BINARY_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../elm-kernel/src
)

# Full MLIR/LLVM JIT lib set, shared verbatim by ecoc and EcoRunner.
set(ECO_JIT_MLIR_LLVM_LIBS
    MLIRIR MLIRParser MLIRPass MLIRSupport MLIRTransforms MLIRFuncDialect
    MLIRFuncAllExtensions MLIRArithDialect MLIRControlFlowDialect
    MLIRSCFDialect MLIRLLVMDialect MLIRLLVMCommonConversion MLIRFuncToLLVM
    MLIRArithToLLVM MLIRControlFlowToLLVM MLIRSCFToControlFlow
    MLIRReconcileUnrealizedCasts MLIRExecutionEngine MLIRTargetLLVMIRExport
    MLIRBuiltinToLLVMIRTranslation MLIRLLVMToLLVMIRTranslation
    LLVMSupport LLVMCore LLVMOrcJIT)

# EcoJitSymbols: the JIT symbol table and, through it, every runtime and kernel archive member JIT
# code may call (plans/eco-run-jit-03-symbol-table.md). It brings EcoKernel_NativeDriver, whose
# eco_native_* references the weak stand-ins of eco_native_stub.cpp satisfy (POSIX only).
# EcoProgramLoader (below) brings the lowering (EcoNativeDriverStatic) and the JIT engine
# (plans/eco-run-jit-05-lazy-engine.md, step 3): one place for that code in every JIT host.
target_link_libraries(ecoc PRIVATE
    EcoProgramLoader
    EcoDialect
    EcoPasses
    ElmKernel
    EcoJitSymbols
    ${ECO_JIT_MLIR_LLVM_LIBS}
)
target_sources(ecoc PRIVATE
    $<$<NOT:$<PLATFORM_ID:Windows>>:${CMAKE_CURRENT_SOURCE_DIR}/eco_native_stub.cpp>)


target_compile_features(ecoc PRIVATE cxx_std_20)
target_compile_options(ecoc PRIVATE -Wno-ambiguous-reversed-operator)

# The runtime code uses exceptions, so we need to enable them
# (LLVM/MLIR disables exceptions by default)
target_compile_options(ecoc PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(ecoc)
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(ecoc PRIVATE ECO_LOWERING_VALIDATION=1)
endif()

# Need pthreads for the runtime
find_package(Threads REQUIRED)
# ecoc's -emit=jit is a test host of eco-run's tiering, as EcoRunner is (EcoTierTesting.h).
target_compile_definitions(ecoc PRIVATE ECO_RUN_TIER_TESTING=1)
target_link_libraries(ecoc PRIVATE Threads::Threads)

# libunwind for stack unwinding in GC root scanning — LLVM's libunwind,
# located via cmake/LLVMLibunwind.cmake from the top-level CMakeLists.
target_link_libraries(ecoc PRIVATE eco::llvm_libunwind)
# HEAP_101: the GC stack walk's private unwinder copy (cmake/EcoPrivateUnwind.cmake).
target_link_libraries(ecoc PRIVATE eco::private_unwind)

# HttpService.cpp (compiled directly into ecoc) needs <curl/curl.h>. Under
# ECO_STATIC OR WIN32 the system curl/curl.h is absent and curl is vendored
# via FetchContent, so the include dir must flow from the libcurl_static
# target. (On Windows the same vendoring is used with CURL_USE_SCHANNEL
# instead of OpenSSL.)
if(ECO_STATIC OR WIN32)
    target_link_libraries(ecoc PRIVATE libcurl_static)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(ecoc PRIVATE CURL::libcurl)
endif()

#------------------------------------------------------------------------------
# Build the EcoRunner library (for in-process test execution)
#------------------------------------------------------------------------------

add_mlir_library(EcoRunner
    EcoRunner.cpp
    ../allocator/StackMap.cpp
    ../allocator/StackUnwind.cpp
    ../allocator/RuntimeExports.cpp
    ../allocator/Allocator.cpp
    ../allocator/GCHelperPool.cpp
    ../allocator/GCFork.cpp
    ../allocator/PageWork.cpp
    ../allocator/LargeObjectSpace.cpp
    ../allocator/P1Census.cpp
    ${ECO_ALLOCATOR_PLATFORM_SRCS_RELATIVE}
    ../allocator/HeapConfigJson.cpp
    ../allocator/NurserySpace.cpp
    ../allocator/NurseryParallel.cpp
    ../allocator/NurseryRegion.cpp
    ../allocator/NurseryTenure.cpp
    ../allocator/OldGenTenure.cpp
    ../allocator/OldGenSpace.cpp
    ../allocator/PermanentSpace.cpp
    ../allocator/ObjectStack.cpp
    ../allocator/OwnerTokens.cpp
    ../allocator/Scopes.cpp
    ../allocator/SnapshotSpace.cpp
    ../allocator/SnapshotStore.cpp
    ../allocator/DirectStore.cpp
    ../allocator/ExternalBody.cpp
    ../allocator/RootSet.cpp
    ../allocator/ThreadLocalHeap.cpp
    ../allocator/GCStats.cpp
    ../allocator/StringOps.cpp
    ../allocator/ValueHash.cpp
    ../allocator/TypeGraph.cpp
    ../allocator/JsonMapping.cpp
    ../allocator/ElmCoreContainers.cpp
    ../allocator/DynamicBuilder.cpp
    ../allocator/Crc32c.cpp
    ../allocator/ListOps.cpp
    ../allocator/BytesOps.cpp
    ../allocator/ElmBytesRuntime.cpp
    ../platform/Scheduler.cpp
    ../platform/TimerService.cpp
    ../platform/WaitService.cpp
    ../platform/Spawn.cpp
    ../platform/SignalReserve.cpp
    ../platform/HttpService.cpp
    ../platform/PlatformRuntime.cpp
    ../platform/PortRuntime.cpp
    ../platform/ProgramStart.cpp
    ../embed/EcoValue.cpp
    ../embed/EcoBuilder.cpp
    PARTIAL_SOURCES_INTENDED

    ADDITIONAL_HEADER_DIRS
    ${ECO_DIALECT_INC_DIR}/eco

    DEPENDS
    EcoOpsIncGen

    LINK_LIBS PUBLIC
    EcoDialect
    EcoPasses
    ElmKernel
    ${ECO_JIT_MLIR_LLVM_LIBS}
)

target_include_directories(obj.EcoRunner PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../elm-kernel/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../jit
)

target_compile_features(obj.EcoRunner PRIVATE cxx_std_20)
target_compile_options(obj.EcoRunner PRIVATE -Wno-ambiguous-reversed-operator $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(obj.EcoRunner)
if(ECO_GC_DEBUG)
    target_compile_definitions(obj.EcoRunner PRIVATE ECO_GC_DEBUG=1)
endif()
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(obj.EcoRunner PRIVATE ECO_LOWERING_VALIDATION=1)
endif()
# EcoRunner is a test host of eco-run's tiering (plans/eco-run-tiering-06-tier-scheduler.md,
# Design 10): it reads the ECO_RUN_TIER_TEST_* variables and checks each forced run.
target_compile_definitions(obj.EcoRunner PRIVATE ECO_RUN_TIER_TESTING=1)
target_link_libraries(obj.EcoRunner PRIVATE Threads::Threads)
# PUBLIC so that test/stress-test, which link against EcoRunner, transitively
# get LLVM libunwind's include dir, library, and rpath flag.
target_link_libraries(EcoRunner PUBLIC eco::llvm_libunwind)
# HEAP_101: the GC stack walk's private unwinder copy, in every executable that links EcoRunner (test,
# stress-test, ...), once. INTERFACE, so EcoRunner itself never holds the object: test whole-archives EcoRunner, and
# an archive member beside the executable's own copy would define the ecopu_ symbols twice.
target_link_libraries(EcoRunner INTERFACE eco::private_unwind)
# The JIT symbol table and every kernel archive (plans/eco-run-jit-03-symbol-table.md). PUBLIC so
# that test and stress-test, which link EcoRunner, get the kernels a JIT program may call.
target_link_libraries(EcoRunner PUBLIC EcoJitSymbols)
# The lowering and the JIT engine (plans/eco-run-jit-05-lazy-engine.md, step 3). PUBLIC, so it
# reaches test and stress-test outside their whole-archive group: only the members they use are
# linked, and EcoNativeDriver.o (the AOT driver's C ABI) is not one of them.
target_link_libraries(EcoRunner PUBLIC EcoProgramLoader)


# HttpService.cpp (compiled into obj.EcoRunner) needs <curl/curl.h>. Same
# reasoning as ecoc above — vendored curl under ECO_STATIC.
if(ECO_STATIC)
    target_link_libraries(obj.EcoRunner PRIVATE libcurl_static)
else()
    target_link_libraries(obj.EcoRunner PRIVATE CURL::libcurl)
endif()

# The JIT libcall probe (plans/eco-run-jit-03-symbol-table.md, M18 (b)): compiles a module that
# uses every intrinsic the lowering creates, for every triple, CPU and level a JIT host may use,
# and fails if an emitted call is missing from JitLibcSymbols.cpp. Run at build time by
# runtime/src/jit/symbols before EcoJitSymbols.
add_executable(eco-jit-libcall-probe
    ${CMAKE_SOURCE_DIR}/runtime/src/jit/symbols/LibcallProbe.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/JitLibcSymbols.cpp)
target_compile_features(eco-jit-libcall-probe PRIVATE cxx_std_20)
target_link_libraries(eco-jit-libcall-probe PRIVATE
    LLVMSupport LLVMCore LLVMAsmParser LLVMTarget LLVMPasses LLVMCodeGen LLVMAsmPrinter
    LLVMMC LLVMObject LLVM${LLVM_NATIVE_ARCH}CodeGen LLVM${LLVM_NATIVE_ARCH}AsmParser
    LLVM${LLVM_NATIVE_ARCH}Desc LLVM${LLVM_NATIVE_ARCH}Info)

# JVM backend, C++ side (plans/jvm-backend-00-master.md): class-file writer, later eco-jvmc.
if(ECO_JVM_BACKEND)
    add_subdirectory(jvm)
endif()

endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME — MLIR dialects/passes/tools half

#------------------------------------------------------------------------------
# Build the EcoRuntimeStatic library (for linking into AOT-compiled binaries)
#------------------------------------------------------------------------------

add_library(EcoRuntimeStatic STATIC
    ../allocator/RuntimeExports.cpp
    ../allocator/Allocator.cpp
    ../allocator/GCHelperPool.cpp
    ../allocator/GCFork.cpp
    ../allocator/PageWork.cpp
    ../allocator/LargeObjectSpace.cpp
    ../allocator/P1Census.cpp
    ${ECO_ALLOCATOR_PLATFORM_SRCS_RELATIVE}
    ../allocator/HeapConfigJson.cpp
    ../allocator/NurserySpace.cpp
    ../allocator/NurseryParallel.cpp
    ../allocator/NurseryRegion.cpp
    ../allocator/NurseryTenure.cpp
    ../allocator/OldGenTenure.cpp
    ../allocator/OldGenSpace.cpp
    ../allocator/PermanentSpace.cpp
    ../allocator/ObjectStack.cpp
    ../allocator/OwnerTokens.cpp
    ../allocator/Scopes.cpp
    ../allocator/SnapshotSpace.cpp
    ../allocator/SnapshotStore.cpp
    ../allocator/DirectStore.cpp
    ../allocator/ExternalBody.cpp
    ../allocator/RootSet.cpp
    ../allocator/ThreadLocalHeap.cpp
    ../allocator/GCStats.cpp
    ../allocator/StackMap.cpp
    ../allocator/StackUnwind.cpp
    ../allocator/StringOps.cpp
    ../allocator/ValueHash.cpp
    ../allocator/TypeGraph.cpp
    ../allocator/JsonMapping.cpp
    ../allocator/ElmCoreContainers.cpp
    ../allocator/DynamicBuilder.cpp
    ../allocator/Crc32c.cpp
    ../allocator/ListOps.cpp
    ../allocator/BytesOps.cpp
    ../allocator/ElmBytesRuntime.cpp
    ../platform/Scheduler.cpp
    ../platform/TimerService.cpp
    ../platform/WaitService.cpp
    ../platform/Spawn.cpp
    ../platform/SignalReserve.cpp
    ../platform/HttpService.cpp
    ../platform/PlatformRuntime.cpp
    ../platform/PortRuntime.cpp
    ../platform/ProgramStart.cpp
    ../embed/EcoValue.cpp
    ../embed/EcoBuilder.cpp
)

target_include_directories(EcoRuntimeStatic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../elm-kernel/src
)

target_compile_features(EcoRuntimeStatic PRIVATE cxx_std_20)
target_compile_options(EcoRuntimeStatic PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_runtime_asserts(EcoRuntimeStatic)

# PUBLIC so AOT consumers inherit LLVM libunwind's include dir, library, and
# rpath flag. See cmake/LLVMLibunwind.cmake.
target_link_libraries(EcoRuntimeStatic PUBLIC eco::llvm_libunwind)

# HttpService.cpp includes <curl/curl.h>. Under ECO_STATIC OR WIN32 curl is
# vendored via FetchContent (no system /usr/include/curl), so the include
# dir must come from the libcurl_static target; otherwise CURL::libcurl
# provides it.
if(ECO_STATIC OR WIN32)
    target_link_libraries(EcoRuntimeStatic PRIVATE libcurl_static)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(EcoRuntimeStatic PRIVATE CURL::libcurl)
endif()

if(ECO_GC_DEBUG)
    target_compile_definitions(EcoRuntimeStatic PRIVATE ECO_GC_DEBUG=1)
endif()

# ECO_KERNEL_DEBUG: enables curl-side request/response tracing in
# platform/HttpService.cpp. Same ECO_KLOG macro as the kernel libs.
if(ECO_KERNEL_DEBUG)
    target_compile_definitions(EcoRuntimeStatic PRIVATE ECO_KERNEL_DEBUG)
endif()

#------------------------------------------------------------------------------
# Build the EcoEntryStatic library (main() wrapper for AOT-compiled binaries)
#------------------------------------------------------------------------------

add_library(EcoEntryStatic STATIC
    eco_entry.cpp
    eco_native_stub.cpp
)

target_include_directories(EcoEntryStatic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

#------------------------------------------------------------------------------
# EcoEmbedStatic: host-embedding entry (eco_app_start/stop/join) for library
# outputs (.so/.o). Replaces EcoEntryStatic's main() when the program is
# linked into a host application. See runtime/include/eco/eco_embed.h.
#------------------------------------------------------------------------------

add_library(EcoEmbedStatic STATIC
    ../embed/eco_embed.cpp
    eco_native_stub.cpp
)

target_include_directories(EcoEmbedStatic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
)

target_compile_features(EcoEmbedStatic PRIVATE cxx_std_20)
target_compile_options(EcoEmbedStatic PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_runtime_asserts(EcoEmbedStatic)
if(ECO_GC_DEBUG)
    target_compile_definitions(EcoEmbedStatic PRIVATE ECO_GC_DEBUG=1)
endif()

#------------------------------------------------------------------------------
# EcoNodeGlue: N-API addon glue for `.node` output targets. Wraps the embed
# API in the JS-target-compatible `Elm.<Module>.init({flags})` shape so Node
# hosts written against compiled-to-JS Elm run unaltered against native code.
#------------------------------------------------------------------------------

# Node-API headers: prefer the vendored copy (runtime/third_party/
# node-api-headers — ABI-stable N-API, MIT; see its README) so EcoNodeGlue
# and `.node` output support build on EVERY host, including the Alpine
# release image, which ships no node headers (this used to silently
# disable .node outputs there — Stage D fix). System paths remain as
# fallback and ECO_NODE_API_INCLUDE_DIR stays overridable via the cache.
find_path(ECO_NODE_API_INCLUDE_DIR node_api.h
    PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/node-api-headers
          /usr/include/node /usr/local/include/node)

if(ECO_NODE_API_INCLUDE_DIR)
    add_library(EcoNodeGlue STATIC
        ../embed/eco_node_addon.cpp
    )
    target_include_directories(EcoNodeGlue PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../../include
        ${ECO_NODE_API_INCLUDE_DIR}
    )
    target_compile_features(EcoNodeGlue PRIVATE cxx_std_20)
    target_compile_options(EcoNodeGlue PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
    eco_runtime_asserts(EcoNodeGlue)
else()
    message(STATUS "node_api.h not found — .node output targets disabled")
endif()

target_compile_features(EcoEntryStatic PRIVATE cxx_std_20)
target_compile_options(EcoEntryStatic PRIVATE $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_runtime_asserts(EcoEntryStatic)
if(ECO_GC_DEBUG)
    target_compile_definitions(EcoEntryStatic PRIVATE ECO_GC_DEBUG=1)
endif()

if(NOT ECO_GLIBC_OUTPUT_RUNTIME) # MLIR half: the AOT driver library

#------------------------------------------------------------------------------
# EcoNativeDriverStatic library — extracted MLIR -> ELF pipeline.
#
# Provides:
#   - eco::compileMlirFileToExecutable / compileMlirBytesToExecutable
#   - eco::linkExecutable
#   - eco_native_lower_and_link / eco_native_lower_and_link_bytes (C ABI)
#   - eco_native_run_jit (C ABI, plans/eco-run-jit-09-cli.md): `eco run`'s
#     hand-over to eco-run (EcoRunLaunch.cpp over platform/EcoRunLaunch.hpp)
#
# Consumers:
#   - eco-boot-native (CLI driver): links it for the EcoBackend/EcoPipeline
#     helper functions its main() calls.
#   - The unified `eco` binary (Stage 9): links it so the Eco-side
#     Eco.NativeDriver.lowerAndLink kernel intrinsic can drive lowering and
#     linking in-process via the C ABI, and Eco.NativeDriver.runJit can start
#     eco-run.
#
# EcoBackend.cpp / EcoPipeline.cpp / LoweringStats.cpp live in this library
# (not duplicated in the eco-boot-native executable target).
#------------------------------------------------------------------------------

add_library(EcoNativeDriverStatic STATIC
    EcoNativeDriver.cpp
    EcoBackend.cpp
    EcoSplit.cpp  # plans/mlir-split-backend-05-ecosplit.md
    EcoUnitPlan.cpp  # plans/eco-run-jit-05-lazy-engine.md
    EcoUnitLowering.cpp  # plans/eco-run-jit-05-lazy-engine.md
    EcoLoopSwap.cpp  # plans/eco-run-tiering-08x5-loop-swapping.md
    EcoProfile.cpp  # plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md (CGEN_112)
    EcoPipeline.cpp
    LoweringStats.cpp
    EcoBootConfig.cpp
    EcoRunLaunch.cpp  # plans/eco-run-jit-09-cli.md
)

target_include_directories(EcoNativeDriverStatic PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_include_directories(EcoNativeDriverStatic PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

# AOT driver MLIR/LLVM libs. The backend components are the LLVM tree's native
# target (LLVM_NATIVE_ARCH): X86 on Linux and Windows, AArch64 on macOS.
set(ECO_AOT_MLIR_LLVM_LIBS
    MLIRIR MLIRParser MLIRPass MLIRSupport MLIRTransforms MLIRFuncDialect
    MLIRFuncAllExtensions MLIRArithDialect MLIRControlFlowDialect
    MLIRSCFDialect MLIRLLVMDialect MLIRLLVMCommonConversion MLIRFuncToLLVM
    MLIRArithToLLVM MLIRControlFlowToLLVM MLIRSCFToControlFlow
    MLIRReconcileUnrealizedCasts MLIRTargetLLVMIRExport
    MLIRBuiltinToLLVMIRTranslation MLIRLLVMToLLVMIRTranslation
    MLIRExecutionEngine
    LLVMSupport LLVMCore LLVMTarget LLVM${LLVM_NATIVE_ARCH}CodeGen
    LLVM${LLVM_NATIVE_ARCH}AsmParser LLVM${LLVM_NATIVE_ARCH}Desc
    LLVM${LLVM_NATIVE_ARCH}Info LLVMAsmPrinter LLVMCodeGen LLVMMC LLVMObject
    LLVMPasses)

target_link_libraries(EcoNativeDriverStatic PUBLIC
    EcoDialect
    EcoPasses
    ${ECO_AOT_MLIR_LLVM_LIBS}
)

target_compile_features(EcoNativeDriverStatic PRIVATE cxx_std_20)
target_compile_options(EcoNativeDriverStatic PRIVATE
    -Wno-ambiguous-reversed-operator $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(EcoNativeDriverStatic PRIVATE
        ECO_LOWERING_VALIDATION=1)
endif()

#------------------------------------------------------------------------------
# EcoProgramLoader — the JIT engine and its loader (plans/eco-run-jit-05-lazy-engine.md).
#
# One place for the code every JIT host (ecoc, EcoRunner and so test and
# stress-test) runs programs with: the object engine (EcoJIT), the symbol
# table registration, the lazy engine and `eco::jit::loadProgram`. The lowering
# it calls (EcoBackend, EcoSplit, EcoPipeline, the unit plan and unit
# lowering) comes from EcoNativeDriverStatic, so each source file is compiled
# once. New runtime/src/jit/ files of the engine go here; new lowering files
# go into EcoNativeDriverStatic.
#------------------------------------------------------------------------------

add_library(EcoProgramLoader STATIC
    ../jit/EcoProgramLoader.cpp
    EcoProgramParts.cpp  # Here and not in EcoNativeDriverStatic, because eco make never lowers in parts (CGEN_120).
    ../jit/CodeSlab.cpp
    ../jit/EcoUnitScheduler.cpp
    ../jit/EcoStubBlock.cpp
    ../jit/EcoCoreSync.cpp
    ../jit/EcoJitResolver.cpp
    ../jit/EcoLazyEngine.cpp
    ../jit/EcoSpeculation.cpp
    ../jit/EcoTiering.cpp
    ../jit/EcoHotSampler.cpp
    ../jit/EcoUnitCounters.cpp
    ../jit/EcoLoopSwapPage.cpp
    ../jit/EcoUnitProfile.cpp  # CGEN_112
    ../jit/EcoJIT.cpp
    ../jit/EcoJITLink.cpp
    ../jit/EcoJitTls.cpp
    ../jit/EcoUnitDigest.cpp
    ../jit/EcoUnitLoweringKey.cpp
    ../jit/EcoProgramCompare.cpp
    ../jit/EcoProgramItems.cpp
    ../jit/EcoProgramStore.cpp
    ../jit/EcoProgramModuleLoad.cpp
    ../jit/EcoLoadLatch.cpp
    ../jit/EcoProgramManifest.cpp
    RuntimeSymbols.cpp
    ../jit/JitEngineSymbols.cpp
)
# HEAP_105: whether the public libunwind locks its FDE cache (cmake/LLVMLibunwind.cmake). On this
# one source only, so that no other target's definition can disagree with what the engine reads
# (`CoreSync::publicUnwinderLocked`).
if(NOT DEFINED ECO_PUBLIC_UNWIND_LOCKED)
    set(ECO_PUBLIC_UNWIND_LOCKED 0)
endif()
set_source_files_properties(../jit/EcoCoreSync.cpp PROPERTIES
    COMPILE_DEFINITIONS "ECO_PUBLIC_UNWIND_LOCKED=${ECO_PUBLIC_UNWIND_LOCKED}")
target_include_directories(EcoProgramLoader PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../jit
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_include_directories(EcoProgramLoader PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../elm-kernel/src
)
target_link_libraries(EcoProgramLoader PUBLIC
    EcoNativeDriverStatic
    EcoJitSymbols
    MLIRExecutionEngine
    MLIRBytecodeWriter
    MLIRBytecodeReader
    LLVMOrcJIT
    LLVMJITLink
    Threads::Threads
)
# EcoJITLink.cpp registers JIT unwind data with LLVM libunwind's __unw_add_dynamic_* (Linux).
if(TARGET eco::llvm_libunwind)
    target_link_libraries(EcoProgramLoader PUBLIC eco::llvm_libunwind)
endif()
target_compile_features(EcoProgramLoader PRIVATE cxx_std_20)
target_compile_options(EcoProgramLoader PRIVATE
    -Wno-ambiguous-reversed-operator $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(EcoProgramLoader PRIVATE ECO_LOWERING_VALIDATION=1)
endif()
# Inline TLS in JIT code (CGEN_104) stays off in a static musl host until
# ECO_JIT_TLS_MUSL is proven there (plans/eco-run-jit-12-tls-fast-paths.md, step 7).
if(ECO_STATIC_MUSL AND NOT ECO_JIT_TLS_MUSL)
    target_compile_definitions(EcoProgramLoader PRIVATE ECO_JIT_TLS_UNVERIFIED_HOST=1)
elseif(ECO_STATIC_MUSL)
    # A checked static musl build (step 7): EcoJitTls.cpp otherwise allows glibc only (12 review T3).
    target_compile_definitions(EcoProgramLoader PRIVATE ECO_JIT_TLS_STATIC_MUSL=1)
endif()


# eco-jit-link-bench: lowers a program as the lazy engine does and links its objects one by one
# under one linker, RuntimeDyld (EcoJIT) or JITLink (its own engine over EcoJITLink.h), printing
# time, memory and stack per link (plans/eco-run-jit-11-jitlink.md, step 0). Not shipped, not in
# ALL.
if(NOT WIN32)
    add_executable(eco-jit-link-bench
        ${CMAKE_SOURCE_DIR}/runtime/src/jit/eco_jit_link_bench.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/eco_native_stub.cpp)
    set_target_properties(eco-jit-link-bench PROPERTIES EXCLUDE_FROM_ALL ON)
    target_include_directories(eco-jit-link-bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/include)
    target_link_libraries(eco-jit-link-bench PRIVATE
        EcoProgramLoader EcoJitSymbols EcoRuntimeStatic eco::private_unwind)
    target_compile_features(eco-jit-link-bench PRIVATE cxx_std_20)
    target_compile_options(eco-jit-link-bench PRIVATE -Wno-ambiguous-reversed-operator -fexceptions)
    eco_drop_no_exceptions_define(eco-jit-link-bench)
    target_compile_definitions(eco-jit-link-bench PRIVATE
        ECO_LLVM_ASSERTIONS="$<IF:$<BOOL:${LLVM_ENABLE_ASSERTIONS}>,ON,OFF>")
endif()

endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME — AOT driver library

#------------------------------------------------------------------------------
# Build the eco-boot executable (AOT native compiler)
#------------------------------------------------------------------------------

# Generate a header file with library paths for eco-boot at build time.
# We use file(GENERATE ...) with generator expressions so the paths resolve
# to the actual build output locations.

set(ECO_BOOT_CONFIG_HEADER "${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoBootConfig.h")

# CACHE INTERNAL so the top-level CMakeLists.txt's Stage C bundle install
# rules can iterate the same lists (CMake otherwise scopes these to this
# subdirectory only — see commit history for why this matters for bundle
# completeness).
set(ECO_ELM_KERNEL_MODS
    Basics Bitwise Char String List Utils JsArray Debug
    Scheduler Platform Process VirtualDom Json Browser Bytes
    File Http Parser Regex Time Url EffectRegistry
    CACHE INTERNAL "Elm kernel module names — drives static lib targets and bundle install"
)

set(ECO_KERNEL_MODS MVar Hash NativeDriver GC Crash
    CACHE INTERNAL "Eco kernel module names — drives static lib targets and bundle install"
)

# Kernel modules of the public eco/system package (system-kernel/). Each
# names a static lib EcoSystem_<mod>.
set(ECO_SYSTEM_MODS Core System Stream FileSystem ChildProcess Terminal HttpServer HttpStream
    Socket Tls WebSocket Dom FNV Bitmap SeqDictTrie
    CACHE INTERNAL "Eco system module names — drives static lib targets and bundle install"
)

# Kernel modules of the eco/experimental package (experimental-kernel/,
# plans/eco-experimental-package.md; Tensor: plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md).
# Each names a static lib EcoExperimental_<mod>; every
# consumer of ECO_SYSTEM_MODS treats this list the same way.
set(ECO_EXPERIMENTAL_MODS Dynamic JsonAuto Tensor
    CACHE INTERNAL "Eco experimental module names — drives static lib targets and bundle install"
)

# Kernel modules of the elm-explorations packages (elm-explorations-kernel/,
# plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md). Each names a static lib
# ElmExplorations_<mod>; every consumer of ECO_EXPERIMENTAL_MODS walks this list the same way.
# A kernel sub-plan appends its modules here and defines each target with elm_explorations_module()
# (the kernel-wiring checklist in elm-explorations-kernel/README.md). MJS: linear-algebra (sub-plan 03);
# WebGL, Texture: webgl (sub-plan 08); Test, HtmlAsJson: test (sub-plan 05); Markdown: markdown (sub-plan 07);
# Benchmark: benchmark (sub-plan 06).
set(ECO_EXPLORATIONS_KERNEL_MODS MJS WebGL Texture Test HtmlAsJson Markdown Benchmark
    CACHE INTERNAL "elm-explorations kernel module names — drives static lib targets and bundle install"
)

# Kernel modules of the eco/test package (eco-test/package/, the eco-test worker:
# plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md). Each names a static lib
# EcoTest_<mod>, defined by eco_test_kernel_module() in eco-test/CMakeLists.txt; every consumer of
# ECO_EXPERIMENTAL_MODS walks this list the same way.
set(ECO_TEST_MODS TestRunner
    CACHE INTERNAL "eco/test kernel module names — drives static lib targets and bundle install"
)

#------------------------------------------------------------------------------
# Phase 3: linker + crt path discovery for direct ld invocation.
#
# Development ELF links prefer LLD. The driver passes -z notext for dynamic
# outputs because LLVM stackmaps contain absolute function addresses. BFD did
# the same dynamic relocations with a DT_TEXTREL warning. Retain the augmenting
# runtime-placement and stackmap-KEEP scripts on both linkers; mold does not
# implement the script syntax and is not selected automatically.
# ECO_SYSTEM_LD remains an explicit FILEPATH override. Clear that cache entry
# when changing a previously configured build's linker policy.
if(NOT WIN32)
    if(ECO_STATIC_MUSL)
        find_program(ECO_SYSTEM_LD NAMES ld.lld lld ld REQUIRED)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ECO_LINK_WITH_BFD)
        find_program(ECO_SYSTEM_LD NAMES ld.lld ld.bfd ld
            HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
        get_filename_component(_eco_linker_name "${ECO_SYSTEM_LD}" NAME)
        if(NOT _eco_linker_name STREQUAL "ld.lld")
            message(WARNING "LLD is unavailable; native dev links use ${ECO_SYSTEM_LD}")
        endif()
    else()
        find_program(ECO_SYSTEM_LD NAMES ld.bfd ld REQUIRED)
    endif()
    message(STATUS "Eco AOT linker (direct): ${ECO_SYSTEM_LD}")
else()
    set(ECO_SYSTEM_LD "lld-link.exe")
endif()

# Discover crt object files + libgcc via clang. These are absolute paths into
# the system gcc install (Debian: /usr/lib/gcc/x86_64-linux-gnu/12/) and
# multilib dirs (/lib/x86_64-linux-gnu/). They're stable for a given host.
function(_eco_query_clang_path OUT_VAR FLAG)
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} -print-file-name=${FLAG}
        OUTPUT_VARIABLE _path
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    # Normalize via realpath so the baked path doesn't depend on '../' segments.
    get_filename_component(_path "${_path}" REALPATH)
    # Set in caller's scope (used immediately for messages/checks) AND in the
    # cache so the top-level CMakeLists.txt's Stage C bundle install rules can
    # reference the same paths.
    set(${OUT_VAR} "${_path}" PARENT_SCOPE)
    set(${OUT_VAR} "${_path}" CACHE INTERNAL "Resolved by _eco_query_clang_path(${FLAG})")
endfunction()

if(NOT WIN32)
    _eco_query_clang_path(ECO_CRT1_O  Scrt1.o)
    _eco_query_clang_path(ECO_CRTI_O  crti.o)
    _eco_query_clang_path(ECO_CRTN_O  crtn.o)
    _eco_query_clang_path(ECO_CRTBEGIN_O crtbeginS.o)
    _eco_query_clang_path(ECO_CRTEND_O   crtendS.o)
    _eco_query_clang_path(ECO_LIBGCC_A   libgcc.a)
    get_filename_component(ECO_GCC_LIBDIR "${ECO_LIBGCC_A}" DIRECTORY)
else()
    # Windows: placeholder values for EcoBootConfig.h layout stability.
    # linkExecutableWindows is a v1 stub and never reads them.
    set(ECO_CRT1_O ""        CACHE INTERNAL "Windows placeholder")
    set(ECO_CRTI_O ""        CACHE INTERNAL "Windows placeholder")
    set(ECO_CRTN_O ""        CACHE INTERNAL "Windows placeholder")
    set(ECO_CRTBEGIN_O ""    CACHE INTERNAL "Windows placeholder")
    set(ECO_CRTEND_O ""      CACHE INTERNAL "Windows placeholder")
    set(ECO_LIBGCC_A ""      CACHE INTERNAL "Windows placeholder")
    set(ECO_GCC_LIBDIR ""    CACHE INTERNAL "Windows placeholder")
endif()

# Stage B.5: non-PIE static crt prefix/epilogue + musl libc++/compiler-rt
# stack. Only resolved under ECO_STATIC_MUSL; queries are cheap and produce
# stable absolute paths so the EcoBootConfig.h generation below can bake them
# unconditionally without branching.
if(ECO_STATIC_MUSL)
    _eco_query_clang_path(ECO_CRT1_O_STATIC     crt1.o)
    # Stage C bundle: use compiler-rt's crtbegin/crtend (clang_rt.crtbegin-<arch>.o)
    # rather than gcc's. Keeps the runtime stack consistent — libc++ + compiler-rt
    # builtins + LLVM libunwind — so the bundle only carries compiler-rt artifacts.
    _eco_query_clang_path(ECO_CRTBEGIN_O_STATIC clang_rt.crtbegin-x86_64.o)
    _eco_query_clang_path(ECO_CRTEND_O_STATIC   clang_rt.crtend-x86_64.o)
    _eco_query_clang_path(ECO_LIBC_A            libc.a)
    _eco_query_clang_path(ECO_LIBCXX_A          libc++.a)
    _eco_query_clang_path(ECO_LIBCXXABI_A       libc++abi.a)
    # compiler-rt builtins archive. `--print-libgcc-file-name` returns
    # whichever runtime `-rtlib` selects — under `-rtlib=compiler-rt` that's
    # `libclang_rt.builtins-<arch>.a`. Use execute_process directly rather
    # than _eco_query_clang_path (different clang flag, not -print-file-name).
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} --print-libgcc-file-name -rtlib=compiler-rt
        OUTPUT_VARIABLE ECO_COMPILER_RT_BUILTINS_A
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    get_filename_component(ECO_COMPILER_RT_BUILTINS_A
        "${ECO_COMPILER_RT_BUILTINS_A}" REALPATH)
    # Mirror _eco_query_clang_path's CACHE INTERNAL handling so the top-level
    # bundle install rules see this path.
    set(ECO_COMPILER_RT_BUILTINS_A "${ECO_COMPILER_RT_BUILTINS_A}"
        CACHE INTERNAL "compiler-rt builtins archive (clang --print-libgcc-file-name)")
    message(STATUS "Eco AOT (musl/static) paths:")
    message(STATUS "  crt1.o:                  ${ECO_CRT1_O_STATIC}")
    message(STATUS "  clang_rt.crtbegin.o:     ${ECO_CRTBEGIN_O_STATIC}")
    message(STATUS "  clang_rt.crtend.o:       ${ECO_CRTEND_O_STATIC}")
    message(STATUS "  libc.a:                  ${ECO_LIBC_A}")
    message(STATUS "  libc++.a:                ${ECO_LIBCXX_A}")
    message(STATUS "  libc++abi.a:             ${ECO_LIBCXXABI_A}")
    message(STATUS "  libclang_rt.builtins.a:  ${ECO_COMPILER_RT_BUILTINS_A}")
    # Fail fast if any of the queries returned the input filename unchanged
    # (clang -print-file-name's "not found" behavior). Each path must resolve
    # to an absolute file present on the build host.
    foreach(_p
        ECO_CRT1_O_STATIC ECO_CRTBEGIN_O_STATIC ECO_CRTEND_O_STATIC
        ECO_LIBC_A ECO_LIBCXX_A ECO_LIBCXXABI_A ECO_COMPILER_RT_BUILTINS_A)
        if(NOT IS_ABSOLUTE "${${_p}}")
            message(FATAL_ERROR
                "Eco Stage B: ${_p} did not resolve to an absolute path: '${${_p}}'")
        endif()
    endforeach()

    # Two ld.lld variables for two distinct use cases:
    #
    #  ECO_BUILD_LD_LLD — used at *build time* by eco-boot-native to link
    #    the eco binary itself (and the AOT-built bootstrap stages). Must
    #    be able to read Alpine's debug-compressed musl libc.a, which means
    #    it needs LLVM_ENABLE_ZLIB=ON. The system /usr/bin/ld.lld (from
    #    apk's lld package) qualifies.
    #
    #  ECO_BUNDLED_LD_LLD — copied into the distribution bundle and used
    #    at *user-binary build time* by the installed eco. Must be fully
    #    static so it runs on any Linux host. Built standalone from the
    #    Stage 1 LLVM image into /opt/llvm-mlir/bin/ld.lld. Doesn't need
    #    zlib because the install rule strips debug info from every
    #    bundled archive so nothing in the link is compressed.
    #
    # `bundledLinker.buildPath` in EcoBootConfig.h points at ECO_BUILD_LD_LLD
    # so that eco-boot-native at build time picks the zlib-capable system
    # lld; the install tree later puts ECO_BUNDLED_LD_LLD in
    # lib/eco-runtime/, which the runtime resolver prefers when present.
    # Build-time lld — must be the zlib-capable apk one (handles Alpine's
    # debug-compressed musl libc.a). The standard PATH search picks
    # /usr/bin/ld.lld (apk's lld package).
    find_program(ECO_BUILD_LD_LLD ld.lld REQUIRED)
    # Bundled static lld lives outside PATH at /opt/llvm-mlir/libexec/eco-bundle/
    # so clang's `-fuse-ld=lld` in the host build never accidentally picks it.
    # Built with -static (and LLVM_ENABLE_ZLIB=OFF) as part of the Stage 1 LLVM
    # build; docker/llvm-alpine.Dockerfile resolves the bin/ld.lld symlink, copies
    # the real static binary here, and hard-fails if it is not fully static.
    find_program(ECO_BUNDLED_LD_LLD ld.lld
        PATHS /opt/llvm-mlir/libexec/eco-bundle
        NO_DEFAULT_PATH)

    # Bundling the build-time lld (the dynamic apk /usr/bin/ld.lld) into the
    # "static" distribution is a portability trap: that linker is musl-dynamic
    # and NEEDs liblld*/libLLVM/libstdc++/musl libc, so the installed eco could
    # only link user binaries on the exact build host. Refuse to ship it; a dev
    # who wants a throwaway local bundle opts in explicitly.
    option(ECO_ALLOW_NONPORTABLE_LD
        "Bundle a non-static ld.lld when no static one exists (NON-portable bundle; dev/local only)"
        OFF)

    if(NOT ECO_BUNDLED_LD_LLD)
        if(ECO_ALLOW_NONPORTABLE_LD)
            # Override the CACHE entry (not just a local variable): find_program
            # above wrote ECO_BUNDLED_LD_LLD-NOTFOUND into the cache, and the
            # install(PROGRAMS ${ECO_BUNDLED_LD_LLD}) rule that bundles the
            # linker lives in the top-level CMakeLists.txt — a different
            # directory scope. A plain set() here would only shadow the cache in
            # this subdirectory, leaving the install to see the stale value.
            set(ECO_BUNDLED_LD_LLD "${ECO_BUILD_LD_LLD}" CACHE FILEPATH
                "lld copied into the distribution bundle" FORCE)
            message(WARNING
                "Stage C: /opt/llvm-mlir/libexec/eco-bundle/ld.lld not found — "
                "ECO_ALLOW_NONPORTABLE_LD=ON, so bundling ${ECO_BUILD_LD_LLD}. "
                "The resulting bundle is NOT host-portable.")
        else()
            message(FATAL_ERROR
                "Stage C: /opt/llvm-mlir/libexec/eco-bundle/ld.lld not found. The "
                "distribution bundle requires a fully-static ld.lld so the "
                "installed eco can link user binaries on any host. Build it in the "
                "Stage 1 LLVM image (docker/llvm-alpine.Dockerfile builds lld with "
                "-static and copies it to libexec/eco-bundle/), or set "
                "-DECO_ALLOW_NONPORTABLE_LD=ON for a throwaway, non-portable local "
                "bundle.")
        endif()
    endif()

    # Whatever we are about to bundle MUST be fully static, or the installed eco
    # cannot link user binaries on other hosts. Catch a dynamic linker (e.g. the
    # apk lld, which has NEEDED entries) even when one was found at the bundle
    # path — guards against a stale/wrong file slipping through.
    if(CMAKE_READELF AND ECO_BUNDLED_LD_LLD)
        execute_process(
            COMMAND "${CMAKE_READELF}" -d "${ECO_BUNDLED_LD_LLD}"
            OUTPUT_VARIABLE _eco_bundled_lld_dynsec
            ERROR_QUIET)
        if(_eco_bundled_lld_dynsec MATCHES "NEEDED" AND NOT ECO_ALLOW_NONPORTABLE_LD)
            message(FATAL_ERROR
                "Stage C: the ld.lld to be bundled (${ECO_BUNDLED_LD_LLD}) is "
                "dynamically linked (NEEDED entries present) and will not run on "
                "hosts lacking its libc/loader. Provide a fully-static ld.lld "
                "(see docker/llvm-alpine.Dockerfile) or set "
                "-DECO_ALLOW_NONPORTABLE_LD=ON to override.")
        endif()
    endif()
    message(STATUS "  ld.lld (build-time):     ${ECO_BUILD_LD_LLD}")
    message(STATUS "  ld.lld (bundled):        ${ECO_BUNDLED_LD_LLD}")
endif()

# Dynamic linker (the program interpreter the PT_INTERP entry points to).
# Hardcoded for x86_64 glibc — the path is part of the platform ABI. Unused
# under ECO_STATIC_MUSL (the link is `-static`, no PT_INTERP), but kept as a
# stable string so EcoBootConfig.h's layout is identical across profiles.
set(ECO_DYNAMIC_LINKER "/lib64/ld-linux-x86-64.so.2")

# Library search dirs for unresolved -l flags. Mirrors `clang -print-search-dirs`.
if(NOT WIN32)
    execute_process(
        COMMAND ${CMAKE_C_COMPILER} -print-search-dirs
        OUTPUT_VARIABLE _search_dirs_raw
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    string(REGEX MATCH "libraries: =([^\n]+)" _ "${_search_dirs_raw}")
    set(_libdirs_csv "${CMAKE_MATCH_1}")
    string(REPLACE ":" ";" ECO_LIBRARY_DIRS "${_libdirs_csv}")
else()
    set(ECO_LIBRARY_DIRS "" CACHE INTERNAL "Windows placeholder — discovered at link time by lld-link")
endif()

if(NOT APPLE AND NOT WIN32)
    message(STATUS "Eco AOT crt files:")
    message(STATUS "  Scrt1.o:    ${ECO_CRT1_O}")
    message(STATUS "  crti.o:     ${ECO_CRTI_O}")
    message(STATUS "  crtn.o:     ${ECO_CRTN_O}")
    message(STATUS "  crtbeginS:  ${ECO_CRTBEGIN_O}")
    message(STATUS "  crtendS:    ${ECO_CRTEND_O}")
    message(STATUS "  libgcc.a:   ${ECO_LIBGCC_A}")
endif()

#--- Phase 3 (Darwin): AOT link driver discovery ----------------------------
# Darwin uses clang as the link driver (much simpler than direct ld64): the
# crt prefix/epilogue is gone, libSystem/libc++/libcurl/libz come from the
# SDK as .tbd stubs, and ld64 ad-hoc-signs arm64 outputs automatically. The
# only project-time dep not in the SDK is libzip — bundled as a static .a.
#
# The clang driver and SDK are NOT baked in here: linkExecutableDarwin asks
# xcrun for them when it links, so an installed bundle works with whatever
# Xcode or Command Line Tools the user's Mac has (plans/mac-self-contained-
# bundle.md step 1).
#
# The Linux Phase 3 discovery above still ran on Darwin but produces
# nonsense paths (clang's `-print-file-name=Scrt1.o` returns the filename
# unchanged when the file doesn't exist). Those constants are emitted into
# EcoBootConfig.h for layout-stability across platforms but the Darwin
# code path in EcoNativeDriver.cpp never reads them.
if(APPLE)
    # Target arch — match host. Cross-arch (lipo / universal binaries) is a
    # follow-up; AOT users can already pick `eco make --target=…` if we ever
    # plumb that, but for v1 the host arch is the only target.
    if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
        set(ECO_DARWIN_ARCH "arm64")
    elseif(CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64")
        set(ECO_DARWIN_ARCH "x86_64")
    else()
        message(FATAL_ERROR
            "Eco AOT (Darwin): unsupported host arch ${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()

    # libzip is not in the macOS SDK and brew's formula ships only a dylib.
    # eco-kernel/CMakeLists.txt vendors libzip via FetchContent under
    # APPLE (mirrors the ECO_STATIC path) and exposes the `zip` CMake
    # target; we read its built archive path via $<TARGET_FILE:zip>.
    # eco-kernel is add_subdirectory()'d AFTER runtime/src/codegen at
    # the top level (see CMakeLists.txt), so the target doesn't exist yet
    # at configure time of this subdir — the generator expression resolves
    # later, at file(GENERATE) time, by which point all subdirs are done.
    # If `zip` is missing at that point CMake errors with a clear message.
    set(ECO_DARWIN_LIBZIP_A "$<TARGET_FILE:zip>")

    # OpenSSL: brew's openssl@3 (keg-only at /opt/homebrew/opt/openssl@3/).
    # Required for AOT link because (a) the vendored libzip's CMake
    # configure picks up brew openssl as a build dep and compiles
    # zip_crypto_openssl.c (auto-detect fallback even with ENABLE_OPENSSL=OFF),
    # and (b) eco-kernel/src/eco-kernel/Http.cpp uses SHA1() directly via
    # <openssl/sha.h>. plans/build-on-mac.md sketches replacing both with
    # CommonCrypto as a follow-up; for v1 we link the brew static archives.
    find_file(ECO_DARWIN_LIBSSL_A NAMES libssl.a
        PATHS /opt/homebrew/opt/openssl@3/lib /usr/local/opt/openssl@3/lib
        NO_DEFAULT_PATH)
    find_file(ECO_DARWIN_LIBCRYPTO_A NAMES libcrypto.a
        PATHS /opt/homebrew/opt/openssl@3/lib /usr/local/opt/openssl@3/lib
        NO_DEFAULT_PATH)
    if(NOT ECO_DARWIN_LIBSSL_A OR NOT ECO_DARWIN_LIBCRYPTO_A)
        message(FATAL_ERROR
            "Eco AOT (Darwin): static libssl.a/libcrypto.a not found in "
            "brew's openssl@3 keg-only prefix. Run `brew install openssl@3`.")
    endif()
    # Re-publish to CACHE INTERNAL so compiler/CMakeLists.txt's Stage 9
    # link (eco_apply_unified_link) and the top-level Stage 9 install rule
    # see the same paths without re-running find_file from each subdir.
    set(ECO_DARWIN_LIBSSL_A "${ECO_DARWIN_LIBSSL_A}"
        CACHE INTERNAL "brew openssl@3 libssl.a (Darwin AOT link)")
    set(ECO_DARWIN_LIBCRYPTO_A "${ECO_DARWIN_LIBCRYPTO_A}"
        CACHE INTERNAL "brew openssl@3 libcrypto.a (Darwin AOT link)")

    message(STATUS "Eco AOT (Darwin) paths:")
    message(STATUS "  arch:        ${ECO_DARWIN_ARCH}")
    message(STATUS "  macOS min:   ${ECO_MACOS_MIN}")
    message(STATUS "  libzip.a:    ${ECO_DARWIN_LIBZIP_A}")
    message(STATUS "  libssl.a:    ${ECO_DARWIN_LIBSSL_A}")
    message(STATUS "  libcrypto.a: ${ECO_DARWIN_LIBCRYPTO_A}")
else()
    # Stubbed empty on non-Darwin so the EcoBootConfig.h emission below is
    # platform-uniform; EcoNativeDriver.cpp's non-Darwin code paths never
    # read these.
    set(ECO_DARWIN_ARCH "")
    set(ECO_DARWIN_LIBZIP_A "")
    set(ECO_DARWIN_LIBSSL_A "")
    set(ECO_DARWIN_LIBCRYPTO_A "")
endif()
message(STATUS "  gcc libdir: ${ECO_GCC_LIBDIR}")

# Build the content string with generator expressions.
#
# The header carries two parallel pieces of information per runtime file:
#
#   1. A `buildPath` — the absolute path resolved at CMake configure time on
#      the build host. Used by `eco-boot-native` *during the build* to AOT-
#      compile stage9.mlir (since the bundle install tree doesn't exist yet),
#      and as a fallback for any consumer that runs outside the bundle.
#
#   2. A `basename` + `subdir` — the layout the installed bundle uses
#      (`lib/eco-runtime/<subdir>/<basename>`). The runtime resolver in
#      EcoBootConfig.cpp prefers this when ECO_RUNTIME_DIR is set or when
#      the auto-resolved `<exe>/../lib/eco-runtime/` exists.
#
# This dual representation means the same generated header serves both the
# build-time eco-boot-native (which has no bundle) and the installed eco
# (which uses the bundle). No #ifdef, no two-pass codegen.
set(ECO_BOOT_CONFIG_CONTENT "// Auto-generated by CMake. Do not edit.\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "#pragma once\n\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "#include <vector>\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "#include <string>\n\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "namespace eco {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "namespace config {\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT
    "// Bundle layout descriptor for a single runtime file. resolveFile()\n"
    "// returns ECO_RUNTIME_DIR/<subdir>/<basename> if that env-var is set,\n"
    "// else <exe>/../lib/eco-runtime/<subdir>/<basename> when that path\n"
    "// exists, else falls back to buildPath. Linux-only.\n"
    "struct RuntimeFile {\n"
    "    const char *basename;\n"
    "    const char *subdir;    // \"\", \"crt\", or \"project\"\n"
    "    const char *buildPath;\n"
    "};\n\n"
    "std::string runtimeDir();\n"
    "std::string resolveFile(const RuntimeFile &f);\n\n"
    "// Stage D capability probe: true when the runtime tree carries the\n"
    "// glibc output-profile inputs (lib/eco-runtime/glibc/), which the\n"
    "// .so/.node link profile requires under ECO_STATIC_MUSL bundles.\n"
    "bool hasGlibcOutputProfile();\n\n")

# The eco-run of this build tree and the tree's root, for `eco run`
# (plans/eco-run-jit-09-cli.md, index 3.4). TARGET_EXISTS is evaluated at
# generate time, so the order of directories does not matter and no build
# edge is added.
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "// The eco-run of this build tree and the tree's root, for `eco run`\n"
    "// (plans/eco-run-jit-09-cli.md). The path is used only by an eco inside the root.\n"
    "inline const char *ecoRunBuildPath = \"$<$<TARGET_EXISTS:eco-run>:$<TARGET_FILE:eco-run>>\";\n"
    "inline const char *ecoBuildTreeRoot = \"${CMAKE_BINARY_DIR}\";\n\n")

# Path baked into nodeGlueLib (empty when node headers are unavailable —
# resolveFile() then fails with a clear message if a .node link is attempted).
if(TARGET EcoNodeGlue)
    set(ECO_NODE_GLUE_PATH "$<TARGET_FILE:EcoNodeGlue>")
else()
    set(ECO_NODE_GLUE_PATH "")
endif()

# --- Project static archives ---------------------------------------------
# Generator expressions resolve to the actual build-tree paths
# (libElmKernel_Basics.a etc.). Basenames are derived at codegen time so
# the bundle layout knows them without re-querying CMake at runtime.
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "inline RuntimeFile entryLib   {\"libEcoEntryStatic.a\",   \"project\", \"$<TARGET_FILE:EcoEntryStatic>\"};\n"
    "inline RuntimeFile embedLib   {\"libEcoEmbedStatic.a\",   \"project\", \"$<TARGET_FILE:EcoEmbedStatic>\"};\n"
    "inline RuntimeFile nodeGlueLib {\"libEcoNodeGlue.a\",    \"project\", \"${ECO_NODE_GLUE_PATH}\"};\n"
    "inline RuntimeFile runtimeLib {\"libEcoRuntimeStatic.a\", \"project\", \"$<TARGET_FILE:EcoRuntimeStatic>\"};\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> elmKernelLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_ELM_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libElmKernel_${mod}.a\", \"project\", \"$<TARGET_FILE:ElmKernel_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> ecoKernelLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoKernel_${mod}.a\", \"project\", \"$<TARGET_FILE:EcoKernel_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> ecoSystemLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_SYSTEM_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoSystem_${mod}.a\", \"project\", \"$<TARGET_FILE:EcoSystem_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> ecoExperimentalLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoExperimental_${mod}.a\", \"project\", \"$<TARGET_FILE:EcoExperimental_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> elmExplorationsLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libElmExplorations_${mod}.a\", \"project\", \"$<TARGET_FILE:ElmExplorations_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> ecoTestLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_TEST_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoTest_${mod}.a\", \"project\", \"$<TARGET_FILE:EcoTest_${mod}>\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

# --- LLVM libunwind ------------------------------------------------------
# Passed as an absolute path (not -lunwind) so AOT links never pick up the
# system (nongnu) libunwind. See cmake/LLVMLibunwind.cmake.
get_filename_component(_unwind_base "${LLVM_LIBUNWIND_LIBRARY}" NAME)
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "inline RuntimeFile unwindLib {\"${_unwind_base}\", \"\", \"${LLVM_LIBUNWIND_LIBRARY}\"};\n")
# unwindLibDir: still needed by the non-static glibc-PIE link to set
# -rpath so libunwind.so resolves at AOT-binary runtime. Unused under
# ECO_STATIC* (the .a path doesn't need rpath).
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "inline const char *unwindLibDir = \"${LLVM_LIBUNWIND_LIBRARY_DIR}\";\n\n")

#--- Phase 3: linker + crt paths for direct ld invocation -----------------
# The non-MUSL (glibc/Stage A) profile still uses the legacy absolute-path
# constants. Stage C bundling only applies under ECO_STATIC_MUSL.
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Phase 3: direct-linker config (non-MUSL) ---\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *systemLinker = \"${ECO_SYSTEM_LD}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *dynamicLinker = \"${ECO_DYNAMIC_LINKER}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *crt1Obj = \"${ECO_CRT1_O}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *crtiObj = \"${ECO_CRTI_O}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *crtnObj = \"${ECO_CRTN_O}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *crtbeginObj = \"${ECO_CRTBEGIN_O}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *crtendObj = \"${ECO_CRTEND_O}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *libgccA = \"${ECO_LIBGCC_A}\";\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline const char *gccLibDir = \"${ECO_GCC_LIBDIR}\";\n\n")

# librarySearchDirs / kernelSystemLibs — needed by the non-MUSL link
# (glibc-PIE) where -lc/-lm/-lstdc++ and -lzip resolve via the linker's
# search path. Unused under ECO_STATIC_MUSL (every dep is absolute), but
# kept so the legacy code path in EcoNativeDriver.cpp still compiles.
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<std::string> librarySearchDirs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(_d ${ECO_LIBRARY_DIRS})
    if(_d STREQUAL "")
        continue()
    endif()
    string(APPEND ECO_BOOT_CONFIG_CONTENT "        \"${_d}\",\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<std::string> kernelSystemLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
if(ECO_KERNEL_LIBZIP_FOUND)
    foreach(libzip_entry IN LISTS ECO_KERNEL_LIBZIP_LIBRARIES)
        if(IS_ABSOLUTE "${libzip_entry}")
            string(APPEND ECO_BOOT_CONFIG_CONTENT "        \"${libzip_entry}\",\n")
        else()
            string(APPEND ECO_BOOT_CONFIG_CONTENT "        \"-l${libzip_entry}\",\n")
        endif()
    endforeach()
endif()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

#--- Stage A.5: static-archive paths for AOT-built binaries ----------------
# Vendored libcurl/libssl/libcrypto/libzip/libz under ECO_STATIC — emitted
# as RuntimeFile so the Stage C bundle can carry them too.
if(ECO_STATIC)
    set(ECO_STATIC_BOOL "true")
    _eco_query_clang_path(ECO_LIBSTDCXX_A libstdc++.a)
    find_library(ECO_LIBZ_A z REQUIRED)
    message(STATUS "Eco AOT static-archive paths (ECO_STATIC):")
    message(STATUS "  libstdc++.a: ${ECO_LIBSTDCXX_A}")
    message(STATUS "  libcurl.a:   <vendored: TARGET_FILE:libcurl_static>")
    message(STATUS "  libzip.a:    <vendored: TARGET_FILE:zip>")
    message(STATUS "  libssl.a:    ${OPENSSL_SSL_LIBRARY}")
    message(STATUS "  libcrypto.a: ${OPENSSL_CRYPTO_LIBRARY}")
    message(STATUS "  libz.a:      ${ECO_LIBZ_A}")
else()
    set(ECO_STATIC_BOOL "false")
endif()
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Stage A.5: static-archive paths (ECO_STATIC) ---\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline constexpr bool ecoStatic = ${ECO_STATIC_BOOL};\n")
if(ECO_STATIC)
    # ECO_LIBSTDCXX_A / OPENSSL_*_LIBRARY are absolute file paths; vendored
    # targets ($<TARGET_FILE:...>) resolve at generation time. Compute the
    # basenames for the bundle layout from the absolute paths so the install
    # tree mirrors what eco-boot-native sees at build time.
    get_filename_component(_libstdcxx_name "${ECO_LIBSTDCXX_A}" NAME)
    get_filename_component(_libssl_name "${OPENSSL_SSL_LIBRARY}" NAME)
    get_filename_component(_libcrypto_name "${OPENSSL_CRYPTO_LIBRARY}" NAME)
    get_filename_component(_libz_name "${ECO_LIBZ_A}" NAME)
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile libstdcxxStaticA  {\"${_libstdcxx_name}\", \"\", \"${ECO_LIBSTDCXX_A}\"};\n"
        "inline RuntimeFile libcurlStaticA    {\"libcurl.a\",          \"\", \"$<TARGET_FILE:libcurl_static>\"};\n"
        "inline RuntimeFile libsslStaticA     {\"${_libssl_name}\",    \"\", \"${OPENSSL_SSL_LIBRARY}\"};\n"
        "inline RuntimeFile libcryptoStaticA  {\"${_libcrypto_name}\", \"\", \"${OPENSSL_CRYPTO_LIBRARY}\"};\n"
        "inline RuntimeFile libzipStaticA     {\"libzip.a\",           \"\", \"$<TARGET_FILE:zip>\"};\n"
        "inline RuntimeFile libzStaticA       {\"${_libz_name}\",      \"\", \"${ECO_LIBZ_A}\"};\n")
else()
    # Stubs for the non-static glibc-PIE build path. Never read at runtime
    # when ecoStatic is false; emitted so EcoNativeDriver.cpp compiles.
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile libstdcxxStaticA  {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libcurlStaticA    {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libsslStaticA     {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libcryptoStaticA  {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libzipStaticA     {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libzStaticA       {\"\", \"\", \"\"};\n")
endif()
string(APPEND ECO_BOOT_CONFIG_CONTENT "\n")

#--- Stage B.5: musl/libc++/compiler-rt symmetric AOT paths ----------------
# Under ECO_STATIC_MUSL the AOT link uses the same musl/libc++/compiler-rt
# stack as the eco binary itself. Each path is a RuntimeFile carrying its
# build-time absolute path (for eco-boot-native during the build) and the
# bundle layout basename + subdir (for the installed eco binary).
if(ECO_STATIC_MUSL)
    set(ECO_STATIC_MUSL_BOOL "true")
else()
    set(ECO_STATIC_MUSL_BOOL "false")
endif()
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Stage B.5: musl/libc++/compiler-rt paths (ECO_STATIC_MUSL) ---\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "inline constexpr bool ecoStaticMusl = ${ECO_STATIC_MUSL_BOOL};\n")
# Whether eco may lower to native code (ECO_BUNDLE_NATIVE_OUTPUT, top-level CMakeLists.txt): false in
# a bundle that ships no native link inputs (the jar-only eco-jvm bundle, plans/jvm-static-bundle.md
# J9), so `eco make` refuses native output instead of linking against build-tree paths.
if(ECO_BUNDLE_NATIVE_OUTPUT)
    string(APPEND ECO_BOOT_CONFIG_CONTENT "inline constexpr bool nativeOutput = true;\n")
else()
    string(APPEND ECO_BOOT_CONFIG_CONTENT "inline constexpr bool nativeOutput = false;\n")
endif()
if(ECO_STATIC_MUSL)
    # Compute basenames once for the install tree.
    get_filename_component(_libcxx_name "${ECO_LIBCXX_A}" NAME)
    get_filename_component(_libcxxabi_name "${ECO_LIBCXXABI_A}" NAME)
    get_filename_component(_compilerrt_name "${ECO_COMPILER_RT_BUILTINS_A}" NAME)
    get_filename_component(_libc_name "${ECO_LIBC_A}" NAME)
    get_filename_component(_crt1_name "${ECO_CRT1_O_STATIC}" NAME)
    get_filename_component(_crtbegin_name "${ECO_CRTBEGIN_O_STATIC}" NAME)
    get_filename_component(_crtend_name "${ECO_CRTEND_O_STATIC}" NAME)
    get_filename_component(_crti_name "${ECO_CRTI_O}" NAME)
    get_filename_component(_crtn_name "${ECO_CRTN_O}" NAME)
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile libcStaticA         {\"${_libc_name}\",       \"\",    \"${ECO_LIBC_A}\"};\n"
        "inline RuntimeFile libcxxStaticA       {\"${_libcxx_name}\",     \"\",    \"${ECO_LIBCXX_A}\"};\n"
        "inline RuntimeFile libcxxabiStaticA    {\"${_libcxxabi_name}\",  \"\",    \"${ECO_LIBCXXABI_A}\"};\n"
        "inline RuntimeFile compilerRtBuiltinsA {\"${_compilerrt_name}\", \"\",    \"${ECO_COMPILER_RT_BUILTINS_A}\"};\n"
        "inline RuntimeFile crt1ObjStatic       {\"${_crt1_name}\",       \"crt\", \"${ECO_CRT1_O_STATIC}\"};\n"
        "inline RuntimeFile crtiObjStatic       {\"${_crti_name}\",       \"crt\", \"${ECO_CRTI_O}\"};\n"
        "inline RuntimeFile crtnObjStatic       {\"${_crtn_name}\",       \"crt\", \"${ECO_CRTN_O}\"};\n"
        "inline RuntimeFile crtbeginObjStatic   {\"${_crtbegin_name}\",   \"crt\", \"${ECO_CRTBEGIN_O_STATIC}\"};\n"
        "inline RuntimeFile crtendObjStatic     {\"${_crtend_name}\",     \"crt\", \"${ECO_CRTEND_O_STATIC}\"};\n"
        "inline RuntimeFile bundledLinker       {\"ld.lld\",              \"\",    \"${ECO_BUILD_LD_LLD}\"};\n"
        # mimalloc's object file, linked ahead of libc.a so it replaces musl's malloc
        # (plans/bundle-runtime-performance.md, B); vendored in the top-level CMakeLists.txt.
        "inline RuntimeFile mimallocObjStatic   {\"mimalloc.o\",          \"\",    \"$<TARGET_OBJECTS:mimalloc-obj>\"};\n"
        # LLVM libc's memcpy/memmove/memset/bcmp/memcmp as one object, linked ahead of libc.a
        # in place of musl's (plans/bundle-runtime-performance.md, D); top-level CMakeLists.txt.
        "inline RuntimeFile memfuncsObjStatic   {\"memfuncs.o\",          \"\",    \"$<TARGET_OBJECTS:eco-memfuncs-obj>\"};\n")
else()
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile libcStaticA         {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libcxxStaticA       {\"\", \"\", \"\"};\n"
        "inline RuntimeFile libcxxabiStaticA    {\"\", \"\", \"\"};\n"
        "inline RuntimeFile compilerRtBuiltinsA {\"\", \"\", \"\"};\n"
        "inline RuntimeFile crt1ObjStatic       {\"\", \"\", \"\"};\n"
        "inline RuntimeFile crtiObjStatic       {\"\", \"\", \"\"};\n"
        "inline RuntimeFile crtnObjStatic       {\"\", \"\", \"\"};\n"
        "inline RuntimeFile crtbeginObjStatic   {\"\", \"\", \"\"};\n"
        "inline RuntimeFile crtendObjStatic     {\"\", \"\", \"\"};\n"
        "inline RuntimeFile bundledLinker       {\"\", \"\", \"\"};\n"
        "inline RuntimeFile mimallocObjStatic   {\"\", \"\", \"\"};\n"
        "inline RuntimeFile memfuncsObjStatic   {\"\", \"\", \"\"};\n")
endif()
string(APPEND ECO_BOOT_CONFIG_CONTENT "\n")

#--- Stage D: glibc output-profile inputs (bundle-only) ---------------------
# Consumed by the GlibcBundleShared link profile in EcoNativeDriver.cpp when
# the installed bundle carries lib/eco-runtime/glibc/. buildPath is empty in
# EVERY build flavor: the Alpine configure cannot see the Debian-built
# archives, the dev build never takes this profile, and resolveFile()'s
# bundle resolution ($ECO_RUNTIME_DIR / exe-relative) is the only mechanism
# that can supply these files. Emitted unconditionally — basenames and
# subdirs are static — so the driver compiles in all configurations.
# See plans/stage-d-hybrid-link-profiles.md (steps 4-5).
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Stage D: glibc output-profile inputs (bundle-only) ---\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "inline RuntimeFile glibcCrtiObj     {\"crti.o\",      \"glibc/crt\", \"\"};\n"
    "inline RuntimeFile glibcCrtnObj     {\"crtn.o\",      \"glibc/crt\", \"\"};\n"
    "inline RuntimeFile glibcCrtbeginObj {\"crtbeginS.o\", \"glibc/crt\", \"\"};\n"
    "inline RuntimeFile glibcCrtendObj   {\"crtendS.o\",   \"glibc/crt\", \"\"};\n"
    "inline RuntimeFile glibcLibcxxA     {\"libc++.a\",    \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcLibcxxabiA  {\"libc++abi.a\", \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcUnwindA     {\"libunwind.a\", \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcBuiltinsA   {\"libclang_rt.builtins-x86_64.a\", \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcLibcNonsharedA {\"libc_nonshared.a\", \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcCurlA       {\"libcurl.a\",   \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcSslA        {\"libssl.a\",    \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcCryptoA     {\"libcrypto.a\", \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcZipA        {\"libzip.a\",    \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcZA          {\"libz.a\",      \"glibc\", \"\"};\n"
    "inline RuntimeFile glibcEmbedLib    {\"libEcoEmbedStatic.a\",   \"glibc/project\", \"\"};\n"
    "inline RuntimeFile glibcNodeGlueLib {\"libEcoNodeGlue.a\",      \"glibc/project\", \"\"};\n"
    "inline RuntimeFile glibcRuntimeLib  {\"libEcoRuntimeStatic.a\", \"glibc/project\", \"\"};\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcElmKernelLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_ELM_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libElmKernel_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcEcoKernelLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoKernel_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcEcoSystemLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_SYSTEM_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoSystem_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcEcoExperimentalLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoExperimental_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcElmExplorationsLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libElmExplorations_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

string(APPEND ECO_BOOT_CONFIG_CONTENT "inline std::vector<RuntimeFile> glibcEcoTestLibs() {\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "    return {\n")
foreach(mod ${ECO_TEST_MODS})
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "        {\"libEcoTest_${mod}.a\", \"glibc/project\", \"\"},\n")
endforeach()
string(APPEND ECO_BOOT_CONFIG_CONTENT "    };\n}\n\n")

#--- Phase 3 (Darwin): AOT link driver config ------------------------------
# Consumed by linkExecutableDarwin() in EcoNativeDriver.cpp. Empty strings
# on non-Darwin builds; the non-Darwin code paths never read them.
#
# darwinMacosMin is the minimum macOS version (ECO_MACOS_MIN) stamped into
# AOT objects and passed to the link; empty on non-Darwin builds.
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Phase 3 (Darwin): AOT link driver config ---\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT
    "inline const char *darwinArch              = \"${ECO_DARWIN_ARCH}\";\n"
    "inline const char *darwinMacosMin          = \"${ECO_MACOS_MIN}\";\n"
    "inline RuntimeFile darwinLibzipA           {\"libzip.a\",    \"project\", \"${ECO_DARWIN_LIBZIP_A}\"};\n"
    "inline RuntimeFile darwinLibsslA           {\"libssl.a\",    \"project\", \"${ECO_DARWIN_LIBSSL_A}\"};\n"
    "inline RuntimeFile darwinLibcryptoA        {\"libcrypto.a\", \"project\", \"${ECO_DARWIN_LIBCRYPTO_A}\"};\n\n")

# --- W4 (Win64): AOT link driver config ---
# The three vendored static libs the user-program link line consumes:
# libcurl_static (with schannel TLS), zip (libzip), zlibstatic. Paths are
# wrapped in generator expressions so they resolve to the actual built .lib
# after the FetchContent targets land. The RuntimeFile basenames match how
# the bundle (W4 #19) ships them.
string(APPEND ECO_BOOT_CONFIG_CONTENT "// --- Phase 3 (Win64): AOT link driver config ---\n")
if(WIN32)
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile windowsLibcurlA  {\"libcurl_static.lib\", \"project\", \"$<TARGET_FILE:libcurl_static>\"};\n"
        "inline RuntimeFile windowsLibzipA   {\"zip.lib\",            \"project\", \"$<TARGET_FILE:zip>\"};\n"
        "inline RuntimeFile windowsZlibA     {\"zlibstatic.lib\",     \"project\", \"$<TARGET_FILE:zlibstatic>\"};\n\n")
else()
    string(APPEND ECO_BOOT_CONFIG_CONTENT
        "inline RuntimeFile windowsLibcurlA  {\"\", \"\", \"\"};\n"
        "inline RuntimeFile windowsLibzipA   {\"\", \"\", \"\"};\n"
        "inline RuntimeFile windowsZlibA     {\"\", \"\", \"\"};\n\n")
endif()

string(APPEND ECO_BOOT_CONFIG_CONTENT "} // namespace config\n")
string(APPEND ECO_BOOT_CONFIG_CONTENT "} // namespace eco\n")

file(GENERATE
    OUTPUT "${ECO_BOOT_CONFIG_HEADER}"
    CONTENT "${ECO_BOOT_CONFIG_CONTENT}"
)

if(NOT ECO_GLIBC_OUTPUT_RUNTIME) # MLIR half: the eco-boot-native CLI

add_llvm_executable(eco-boot-native
    eco-boot.cpp
    PARTIAL_SOURCES_INTENDED
)

target_include_directories(eco-boot-native PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)

# Pulls EcoBackend / EcoPipeline / LoweringStats + the full MLIR/LLVM
# pipeline transitively.
target_link_libraries(eco-boot-native PRIVATE
    EcoNativeDriverStatic
)

# The lazy JIT's dump tool (plans/eco-run-jit-05-lazy-engine.md, step 6): writes the unit plan,
# every unit's object, the data unit's object and the stub block of a program, for inspection.
# A developer tool, not shipped.
add_llvm_executable(eco-native-lower-check
    EcoNativeLowerCheck.cpp
    PARTIAL_SOURCES_INTENDED
)
set_target_properties(eco-native-lower-check PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_include_directories(eco-native-lower-check PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_include_directories(eco-native-lower-check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../jit)
target_link_libraries(eco-native-lower-check PRIVATE EcoNativeDriverStatic)
target_sources(eco-native-lower-check PRIVATE ../jit/EcoStubBlock.cpp ../jit/CodeSlab.cpp
    ../jit/EcoProgramItems.cpp ../jit/EcoProgramCompare.cpp EcoProgramParts.cpp)
target_link_libraries(eco-native-lower-check PRIVATE MLIRBytecodeWriter MLIRBytecodeReader)
target_compile_features(eco-native-lower-check PRIVATE cxx_std_20)

# eco-boot-native's allocator (top-level ECO_BOOT_ALLOCATOR; benchmarks/lowering-mem-loop.md,
# M1). mimalloc's object, or jemalloc's whole archive, comes ahead of every library on the link
# line, so its malloc/free/... replace glibc's.
if(TARGET mimalloc-obj AND NOT ECO_STATIC_MUSL)
    target_sources(eco-boot-native PRIVATE $<TARGET_OBJECTS:mimalloc-obj>)
    target_compile_definitions(eco-boot-native PRIVATE ECO_BOOT_MIMALLOC=1)
elseif(TARGET eco_jemalloc AND NOT ECO_STATIC_MUSL)
    # (In the static musl build eco_jemalloc exists for `eco` alone; eco-boot-native is unchanged there.)
    target_link_libraries(eco-boot-native PRIVATE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,eco_jemalloc>" pthread dl)
    target_compile_definitions(eco-boot-native PRIVATE ECO_BOOT_JEMALLOC=1)
endif()

# eco-boot-native shells out to clang at runtime to link these archives into
# the user's output binary, so they aren't in eco-boot-native's own link line —
# but we still need them up-to-date whenever eco-boot-native itself is built.
#
# NB: ElmKernel and EcoKernel are INTERFACE libraries; add_dependencies() on an
# INTERFACE target is a no-op (no build action attached), so we must list each
# concrete static lib explicitly. Reuse ECO_ELM_KERNEL_MODS / ECO_KERNEL_MODS /
# ECO_SYSTEM_MODS / ECO_EXPERIMENTAL_MODS / ECO_EXPLORATIONS_KERNEL_MODS / ECO_TEST_MODS defined above so this list
# can't drift from the generated EcoBootConfig.h.
set(ECO_BOOT_NATIVE_RUNTIME_DEPS EcoEntryStatic EcoEmbedStatic EcoRuntimeStatic)
if(TARGET EcoNodeGlue)
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS EcoNodeGlue)
endif()
foreach(mod ${ECO_ELM_KERNEL_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS ElmKernel_${mod})
endforeach()
foreach(mod ${ECO_KERNEL_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS EcoKernel_${mod})
endforeach()
foreach(mod ${ECO_SYSTEM_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS EcoSystem_${mod})
endforeach()
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS EcoExperimental_${mod})
endforeach()
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS ElmExplorations_${mod})
endforeach()
foreach(mod ${ECO_TEST_MODS})
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS EcoTest_${mod})
endforeach()
if(ECO_STATIC_MUSL)
    # mimalloc.o and memfuncs.o are linked into every program
    # (eco::config::mimallocObjStatic, memfuncsObjStatic).
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS mimalloc-obj eco-memfuncs-obj)
endif()
if(ECO_STATIC OR APPLE OR WIN32)
    # The vendored libzip.a ($<TARGET_FILE:zip>, eco-kernel/CMakeLists.txt) is on the AOT link line
    # (libzipStaticA / darwinLibzipA), but no kernel links `zip` since EcoKernel_Http went, so only `all`
    # built it: `--target eco` (the static bundle) then failed to link without it. Defined in a later
    # subdirectory, which add_dependencies allows. Dropping libzip from the link lines removes this.
    list(APPEND ECO_BOOT_NATIVE_RUNTIME_DEPS zip)
endif()
add_dependencies(eco-boot-native ${ECO_BOOT_NATIVE_RUNTIME_DEPS})

target_compile_features(eco-boot-native PRIVATE cxx_std_20)
target_compile_options(eco-boot-native PRIVATE -Wno-ambiguous-reversed-operator $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(eco-boot-native)
if(ECO_LOWERING_VALIDATION)
    target_compile_definitions(eco-boot-native PRIVATE ECO_LOWERING_VALIDATION=1)
endif()

# eco-run (plans/eco-run-jit-07-host-binary.md).
include(${CMAKE_SOURCE_DIR}/runtime/src/jit/EcoRun.cmake)
endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME — eco-boot-native CLI
