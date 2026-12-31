cmake_minimum_required(VERSION 3.20)

# Minimum macOS version for eco and for every program it builds (both link the
# runtime archives). Must be a cache entry before project() to take effect.
# 15.0: every Apple Silicon Mac runs it, and it matches the macos-15 CI runner
# and the Homebrew bottles built there (plans/mac-self-contained-bundle.md).
# Ignored on other platforms.
set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING
    "Minimum macOS version for eco and the programs it builds")

project(EcoRuntime LANGUAGES C CXX)

# ECO_VERSION_BASE and ECO_VERSION_USER_FACING, before any add_subdirectory(): eco (compiler/)
# and eco-run (runtime/src/jit/EcoRun.cmake) print the same version
# (plans/eco-run-jit-15-tooling-and-release.md, D9).
include(${CMAKE_SOURCE_DIR}/cmake/EcoVersion.cmake)

# Read by EcoBootConfig.h (darwinMacosMin): AOT objects and the Darwin link
# are stamped with the same floor as eco itself.
if(APPLE)
    set(ECO_MACOS_MIN "${CMAKE_OSX_DEPLOYMENT_TARGET}")
else()
    set(ECO_MACOS_MIN "")
endif()

# Newer CMake gives clang-cl gcc-style depfiles (-clang:-MD -clang:-MF ...),
# which ccache refuses as an unsupported option, so no Windows compile was
# cached. Under ccache, use MSVC-style /showIncludes dependencies instead.
if(MSVC AND CMAKE_CXX_COMPILER_LAUNCHER MATCHES "ccache")
    foreach(lang C CXX)
        set(CMAKE_DEPFILE_FLAGS_${lang} "/showIncludes")
        set(CMAKE_${lang}_DEPFILE_FORMAT msvc)
        set(CMAKE_NINJA_DEPTYPE_${lang} msvc)
    endforeach()
endif()

# All project archives are built position-independent so eco can link them
# into shared-library outputs (.so/.node host embedding) as well as PIE
# executables. See plans/native-ports-and-embedding.md (Phase 3).
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# Front-end-only configure: just the compiler/ subdirectory (bootstrap
# stages 1–5, which are pure Node/Elm — no LLVM, MLIR, libunwind, kernels,
# runtime, or tests). Used for porting work (plans/build-on-mac.md) and any
# environment that wants the Elm front-end without the native toolchain.
option(ECO_FRONTEND_ONLY
       "Configure only the Elm front-end bootstrap (stages 1-5); skip the native backend, runtime, kernels and tests"
       OFF)

# The two backends (plans/jvm-source-layout-and-build.md, "Build"). Each can be configured and
# built without the other; both need the eco dialect (MLIR) and, for a front end, Stage 1.
#   ECO_NATIVE_BACKEND  the native runtime, the kernels' C++ libraries, the native passes and
#                       drivers, eco, eco-quick, ecoc, the native bootstrap and gates (check, full).
#   ECO_JVM_BACKEND     the JDK, eco-runtime.jar (the Java runtime and kernels), the C++ JVM lowering,
#                       eco-jvmc and the JVM gates. With ECO_NATIVE_BACKEND on as well, the native
#                       `eco` links the JVM driver, so `eco make --output=x.jar` lowers in process.
# Presets: `build` (both), `native` (JVM off), `jvm` (native off); `release` turns the JVM off, and
# `release-jvm` (the experimental bundle with JVM output, plans/jvm-static-bundle.md) back on.
option(ECO_NATIVE_BACKEND "Configure the native backend (runtime, C++ kernels, LLVM lowering, eco)" ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_eco_jvm_default ON)
else()
    set(_eco_jvm_default OFF)
endif()
option(ECO_JVM_BACKEND "Configure the JVM backend (JDK, eco-runtime.jar, eco-jvmc, the jvm-* targets)"
       ${_eco_jvm_default})
if(ECO_FRONTEND_ONLY)
    set(ECO_NATIVE_BACKEND OFF)
    set(ECO_JVM_BACKEND OFF)
elseif(NOT ECO_NATIVE_BACKEND AND NOT ECO_JVM_BACKEND)
    message(FATAL_ERROR "Both ECO_NATIVE_BACKEND and ECO_JVM_BACKEND are OFF; "
        "configure with -DECO_FRONTEND_ONLY=ON for the front end alone")
endif()
message(STATUS "Backends: native ${ECO_NATIVE_BACKEND}, JVM ${ECO_JVM_BACKEND}")

# The static musl bundle's binaries (plans/jvm-static-bundle.md, J8). ECO_BUNDLE_EXE_NAME is the
# name eco is installed under in bin/; ECO_BUNDLE_TOOLS installs eco-run and eco-test (and the
# eco/test package) beside it. The experimental eco-jvm bundle (preset release-jvm) ships bin/eco-jvm
# alone, so `eco run` and `eco test` there report that eco-run or eco-test is not installed.
set(ECO_BUNDLE_EXE_NAME "eco" CACHE STRING "Name of the eco binary in the static bundle's bin/")
if(NOT ECO_BUNDLE_EXE_NAME MATCHES "^[A-Za-z0-9][A-Za-z0-9._-]*$")
    message(FATAL_ERROR "ECO_BUNDLE_EXE_NAME '${ECO_BUNDLE_EXE_NAME}' is not a plain file name")
endif()
option(ECO_BUNDLE_TOOLS "Install eco-run and eco-test in the static bundle" ON)
# ECO_BUNDLE_NATIVE_OUTPUT OFF (J9): the bundle carries no native link inputs (no ld.lld, libc,
# runtime and kernel archives, crt objects or embedding headers), and eco refuses native output
# (EcoBootConfig.h nativeOutput). Needs ECO_JVM_BACKEND, as then jars are the only output.
option(ECO_BUNDLE_NATIVE_OUTPUT "Ship native link inputs in the static bundle; eco makes native output" ON)
if(NOT ECO_BUNDLE_NATIVE_OUTPUT AND NOT ECO_JVM_BACKEND)
    message(FATAL_ERROR "ECO_BUNDLE_NATIVE_OUTPUT=OFF needs ECO_JVM_BACKEND=ON: eco would have no output")
endif()

if(ECO_NATIVE_BACKEND)
    include(LLVMLibunwind)
    include(EcoPrivateUnwind)   # HEAP_101: the JIT hosts' private unwinder copy
endif()

# Platform-conditional source list for the small VM primitives the allocator
# uses (reserve / commit / decommit / release). One translation unit is added
# to every target that compiles Allocator.cpp. Header is platform-neutral.
# See runtime/src/allocator/PlatformVirtualMemory.hpp. Stored as an
# absolute path so it can be substituted into both the top-level executable
# definitions and the runtime/src/codegen/CMakeLists.txt MLIR libraries
# (which live in a different directory and need an absolute reference).
if(WIN32)
    # Windows headers define min/max as macros that wreck std::max/std::min
    # at the use site. NOMINMAX disables them; we want it globally so any
    # translation unit that transitively pulls windows.h is unaffected.
    # WIN32_LEAN_AND_MEAN trims the windows.h footprint to skip COM, GDI,
    # cryptography clients we don't use — pure size/speed.
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
    set(ECO_ALLOCATOR_PLATFORM_SRCS
        ${CMAKE_SOURCE_DIR}/runtime/src/allocator/PlatformVirtualMemory_win32.cpp
        CACHE INTERNAL "Platform-specific VM impl for the Allocator")
else()
    set(ECO_ALLOCATOR_PLATFORM_SRCS
        ${CMAKE_SOURCE_DIR}/runtime/src/allocator/PlatformVirtualMemory_posix.cpp
        CACHE INTERNAL "Platform-specific VM impl for the Allocator")
endif()
# Alias used by runtime/src/codegen/CMakeLists.txt (kept as a separate name
# for clarity at the call sites).
set(ECO_ALLOCATOR_PLATFORM_SRCS_RELATIVE ${ECO_ALLOCATOR_PLATFORM_SRCS}
    CACHE INTERNAL "Alias — see ECO_ALLOCATOR_PLATFORM_SRCS")

# Runtime GC debug assertions: default ON for Debug builds, OFF for Release.
# Declared at top level so EVERY target that includes the allocator headers
# (NurserySpace, ThreadLocalHeap, Allocator) sees the same value of
# ECO_GC_DEBUG. The headers conditionally add a member (`in_minor_gc_`) under
# this macro, so any inconsistency causes an ODR/ABI mismatch between
# libraries and the test binary.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    option(ECO_GC_DEBUG "Enable runtime GC debug checks (nursery stale-pointer detection)" ON)
else()
    option(ECO_GC_DEBUG "Enable runtime GC debug checks (nursery stale-pointer detection)" OFF)
endif()
if(ECO_GC_DEBUG)
    add_compile_definitions(ECO_GC_DEBUG=1)
endif()

# Validation-only switch for verifier passes (e.g. EcoBoxedStoreVerify,
# EcoPtrIntVerify, the GC liveness audit) AND extra runtime barriers in
# kernel/allocator copy loops that don't go through the hooked
# eco_store_field path. Independent of ECO_GC_DEBUG. Default OFF
# regardless of build type — slow.
option(ECO_LOWERING_VALIDATION
       "Enable validation-only verifier passes and runtime copy-loop barriers (slow)"
       OFF)
if(ECO_LOWERING_VALIDATION)
    add_compile_definitions(ECO_LOWERING_VALIDATION=1)
endif()

# Heap-validator switch. Independent of ECO_GC_DEBUG and
# ECO_LOWERING_VALIDATION. Enables the always-on stale-HPointer detection
# (write/read/arg-side hooks, free-region poisoning), the per-container
# bitmap-mismatch tripwires, the post-GC heap-integrity walker, the
# from-space pre-evacuation walk, the forward-chain-depth assert, and the
# old-gen / BBoP invariant audits. Off by default — these are hot-path
# checks. Turn on for diagnostic runs (heap-profile, stress).
option(ECO_HEAP_VALIDATE
       "Enable heap corruption detectors at every read/write/GC-walk site (slow)"
       OFF)
if(ECO_HEAP_VALIDATE)
    add_compile_definitions(ECO_HEAP_VALIDATE=1)
endif()

# `eco run` on Windows (plans/eco-run-jit-09-cli.md, master ruling M31 U2). On (default): the
# unverified spawn-wait-exit launcher builds the program and runs eco-run.exe. Known defect:
# JIT code registers no unwind data on Windows, so a GC stack walk can miss roots in deeper JIT
# frames and a program run with `eco run` can corrupt its heap under collection. Off: `eco run`
# prints "eco run is not supported on Windows yet" and exits 1 before building. No effect on
# other platforms.
option(ECO_RUN_WINDOWS "Enable `eco run` on Windows (unverified; see plans/eco-run-jit-09-cli.md)" ON)
if(ECO_RUN_WINDOWS)
    add_compile_definitions(ECO_RUN_WINDOWS=1)
endif()

# threaded-gc-04 (plans/threaded-gc-04-frozen-published-heap.md): the P1
# survivor-write census WITHOUT the heap validator. Cheap (linear hashing of
# survivors + a sampled table of promoted objects), so it can run a whole
# self-compile. Runtime mode ECO_P1_CENSUS=0/1/2 (off/count/abort). The
# validate tree compiles the same census and defaults to abort (the tripwire).
option(ECO_P1_CENSUS
       "Compile in the P1 survivor-write census (threaded-gc-04); cheap, not heap-validate"
       OFF)
if(ECO_P1_CENSUS)
    add_compile_definitions(ENABLE_P1_CENSUS=1)
else()
    add_compile_definitions(ENABLE_P1_CENSUS=0)
endif()

# Per-GC `[heap-trace] …` diagnostics. When OFF (default), the trace prints
# and their gathering logic are compiled out so they cost nothing on the hot
# path. When ON, the existing `ECO_HEAP_TRACE` env-var still gates emission at
# runtime — set `ECO_HEAP_TRACE=1` to actually see output.
option(ECO_HEAP_TRACE
       "Compile in per-GC [heap-trace] diagnostics (still gated by ECO_HEAP_TRACE env var)"
       OFF)
if(ECO_HEAP_TRACE)
    add_compile_definitions(ECO_HEAP_TRACE=1)
endif()

# GC allocation/timing counters + the exit-time `=== GC Statistics ===`
# banner. Default ON for any non-Release build (so the dev `build/` and
# `debug/` presets keep the stats path live), OFF under Release so user-
# facing AOT binaries built from the static musl preset don't drag the
# counter overhead or clutter stderr at exit (the release, mac-release and
# win-release presets, which build the shipped bundles).
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    option(ECO_GC_STATS "Enable GC allocation/timing counters and the exit-time stats banner" OFF)
else()
    option(ECO_GC_STATS "Enable GC allocation/timing counters and the exit-time stats banner" ON)
endif()
if(ECO_GC_STATS)
    add_compile_definitions(ENABLE_GC_STATS=1)
else()
    add_compile_definitions(ENABLE_GC_STATS=0)
endif()

# threaded-gc-00 instruments (plans/threaded-gc-00-measure-and-fix.md): minor-GC
# phase timers, promotion-path sampling, the pause log (percentiles, MMU), the
# ECO_GC_EVENT_LOG per-collection TSV and their banner blocks. Compile-time
# only and OFF by default: left on, they cost +1.52 s of GC time (+2.3 %) on
# the self-compile (benchmarks/gc-opt-loop.md entry T00). Requires ECO_GC_STATS.
option(ECO_GC_PHASE_TIMERS
       "Compile in threaded-gc-00 GC phase timers, pause log and event log (requires ECO_GC_STATS)"
       OFF)
if(ECO_GC_PHASE_TIMERS)
    if(NOT ECO_GC_STATS)
        message(FATAL_ERROR "ECO_GC_PHASE_TIMERS=ON requires ECO_GC_STATS=ON")
    endif()
    add_compile_definitions(ENABLE_GC_PHASE_TIMERS=1)
else()
    add_compile_definitions(ENABLE_GC_PHASE_TIMERS=0)
endif()

# Force `assert(...)` to compile through, even in release builds. The runtime
# allocator and the kernel libraries have hundreds of asserts on the hot
# path that catch real bugs during bootstrap self-compile. Default ON for
# any non-Release build; OFF for Release so shipped binaries don't pay the
# runtime cost. The actual `-UNDEBUG` flag is applied via target_compile_options
# in the individual runtime/kernel CMakeLists when this is ON.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    option(ECO_ASSERTS_ON "Force `assert(...)` to remain enabled (re-applies -UNDEBUG)" OFF)
else()
    option(ECO_ASSERTS_ON "Force `assert(...)` to remain enabled (re-applies -UNDEBUG)" ON)
endif()

# Convenience knobs surfaced as options instead of preset variants. The
# old `ninja-clang-lld-linux-ccache` / `-profile` presets are gone — set
# these when configuring whichever main preset you want.
option(ECO_USE_CCACHE "Wrap C/C++ compiles with ccache" OFF)
if(ECO_USE_CCACHE)
    find_program(CCACHE_EXECUTABLE ccache REQUIRED)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_EXECUTABLE}" CACHE STRING "" FORCE)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_EXECUTABLE}" CACHE STRING "" FORCE)
endif()

option(ECO_FRAME_POINTERS "Compile with frame pointers preserved (for perf / flamegraph)" OFF)
if(ECO_FRAME_POINTERS)
    add_compile_options(-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer)
endif()

# Static-link switch (Stage A in plans/static-link-eco-binary.md). When ON,
# the eco binary is linked against static .a counterparts of curl/openssl/
# libzip/libunwind, plus -static-libstdc++ -static-libgcc. The resulting
# binary depends only on glibc and the dynamic linker. Default OFF — the
# everyday dev build stays dynamically linked. Stages B (MUSL Docker) and
# C (AOT-from-anywhere) build on this switch.
option(ECO_STATIC
       "Static-link curl/openssl/libzip/libunwind/libstdc++ into eco (glibc still shared)"
       OFF)

# Stage B (MUSL): the fully-static profile built inside the Alpine Docker
# image (docker/static-build.Dockerfile). Selects the libc++ / libc++abi /
# compiler-rt / LLVM-libunwind runtime stack and a `-static` (non-PIE) link,
# instead of Stage A's glibc + libstdc++ + libgcc profile. Implies ECO_STATIC.
# Set by the release preset. See
# plans/static-link-eco-binary.md (Stage B).
option(ECO_STATIC_MUSL
       "Stage B: fully-static MUSL build with libc++/compiler-rt (implies ECO_STATIC)"
       OFF)
if(ECO_STATIC_MUSL)
    set(ECO_STATIC ON CACHE BOOL "Static-link eco (forced on by ECO_STATIC_MUSL)" FORCE)

    # Build without Alpine's hardening defaults (plans/bundle-runtime-performance.md, A). The
    # bundle is compiled by Alpine's packaged clang, which turns on -fstack-protector-strong and
    # _FORTIFY_SOURCE=2 (Alpine's fortify-headers) by default. In the runtime and kernel
    # archives every program eco builds links, that added a canary to most functions and inline
    # overlap checks plus a trap around every std::memcpy bit-cast, nearly doubling the cost of
    # small hot functions (eco_get_tag: 45 -> 140 instructions). The dev and glibc builds have
    # never used either. Set here, before any target or FetchContent dependency is added, so
    # the vendored libraries (curl, libzip, mimalloc) are built the same way.
    set(ECO_MUSL_NO_HARDENING_FLAGS -fno-stack-protector -U_FORTIFY_SOURCE)
    add_compile_options(${ECO_MUSL_NO_HARDENING_FLAGS})

    # Fail the configure if the compiler still defines either after these flags (for example a
    # toolchain that injects its defaults after the user's flags).
    include(CheckCSourceCompiles)
    include(CheckCXXSourceCompiles)
    list(JOIN ECO_MUSL_NO_HARDENING_FLAGS " " _eco_no_hardening)
    set(CMAKE_REQUIRED_FLAGS "-O2 ${_eco_no_hardening}")
    set(_eco_no_hardening_src [=[
#include <string.h>
#if defined(_FORTIFY_SOURCE) && _FORTIFY_SOURCE > 0
#error "_FORTIFY_SOURCE is still enabled"
#endif
#if defined(__SSP__) || defined(__SSP_STRONG__) || defined(__SSP_ALL__) || defined(__SSP_EXPLICIT__)
#error "the stack protector is still enabled"
#endif
int main(void) { return 0; }
]=])
    check_c_source_compiles("${_eco_no_hardening_src}" ECO_MUSL_C_UNHARDENED)
    check_cxx_source_compiles("${_eco_no_hardening_src}" ECO_MUSL_CXX_UNHARDENED)
    unset(CMAKE_REQUIRED_FLAGS)
    if(NOT ECO_MUSL_C_UNHARDENED OR NOT ECO_MUSL_CXX_UNHARDENED)
        message(FATAL_ERROR "The compiler still enables _FORTIFY_SOURCE or the stack protector "
            "with '${_eco_no_hardening}'; the bundle runtime would be built hardened "
            "(plans/bundle-runtime-performance.md, A).")
    endif()

    # Give eco's own threads glibc's 8 MiB stack. musl's default thread stack is 128 KiB, too
    # small for LLVM's optimizer and code generator, which eco-boot-native and eco run on
    # std::thread partition workers and MLIR's thread pool; under LLVM 24 Stage 6 overflowed it
    # (signal 11). musl takes the default from PT_GNU_STACK's size, up to 8 MiB.
    add_link_options(LINKER:-z,stack-size=8388608)
endif()

# Let a static musl JIT host use inline TLS (plans/eco-run-jit-12-tls-fast-paths.md, step 7).
option(ECO_JIT_TLS_MUSL "Let a static musl JIT host use inline TLS" OFF)

# Stage D: archive-only configure mode for the glibc OUTPUT runtime — the
# second set of link inputs the musl bundle ships under
# lib/eco-runtime/glibc/ so the static `eco` can produce glibc-ABI
# .so/.node outputs. Run on a glibc host (docker/static-build.Dockerfile's
# `glibc-runtime` stage, FROM eco-llvm-debian); gates off compiler/ and
# test/ below (the Debian LLVM image carries no node/pnpm/rapidcheck).
# Requires ECO_STATIC=ON for the vendored curl/zip archive targets.
# See plans/stage-d-hybrid-link-profiles.md (step 2).
option(ECO_GLIBC_OUTPUT_RUNTIME
       "Stage D: build only the glibc-ABI output-runtime archive set (no compiler, no tests)"
       OFF)
if(ECO_GLIBC_OUTPUT_RUNTIME AND ECO_STATIC_MUSL)
    message(FATAL_ERROR "ECO_GLIBC_OUTPUT_RUNTIME is a glibc-host build mode; "
        "it cannot be combined with ECO_STATIC_MUSL")
endif()
if(ECO_GLIBC_OUTPUT_RUNTIME AND NOT ECO_STATIC)
    message(FATAL_ERROR "ECO_GLIBC_OUTPUT_RUNTIME requires ECO_STATIC=ON "
        "(the vendored libcurl/libzip archive targets only exist under it)")
endif()
if(NOT ECO_NATIVE_BACKEND AND (ECO_STATIC OR ECO_STATIC_MUSL OR ECO_GLIBC_OUTPUT_RUNTIME))
    message(FATAL_ERROR "ECO_STATIC, ECO_STATIC_MUSL and ECO_GLIBC_OUTPUT_RUNTIME build the native "
        "bundle and need ECO_NATIVE_BACKEND=ON")
endif()
if(ECO_GLIBC_OUTPUT_RUNTIME)
    # Compile the staged archives against libc++ so they match the libc++.a /
    # libc++abi.a the Stage D recipe links — symmetric with the musl side,
    # whose `release` preset sets -stdlib=libc++ globally. The `build` preset
    # this mode runs under does NOT, so on Debian clang the kernels would
    # otherwise compile against GCC libstdc++ (std::__cxx11) and the produced
    # .so/.node would fail to dlopen on the libc++ (std::__1) symbols it links
    # against. CXX-only so the handful of C kernel files don't warn. libc++
    # headers come from the apt libc++-N-dev the glibc-runtime stage installs.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-stdlib=libc++>)
endif()

# Native dev links retain LLVM stackmap absolute relocations with -z notext.
# Historically BFD was forced because LLD rejects these relocations in PIE by
# default (c14565e6). This is not a GC layout requirement: both loaders relocate
# the allocated stackmap addresses before the runtime parses them. Keep the
# conservative release/static choice; dev builds prefer LLD and keep the same
# runtime-placement and stackmap-KEEP scripts.
set(_eco_bfd_default ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ECO_STATIC AND
   (CMAKE_BUILD_TYPE STREQUAL "Debug" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo"))
    set(_eco_bfd_default OFF)
endif()
option(ECO_LINK_WITH_BFD
       "Use GNU ld for native links (release/static default; dev prefers LLD)"
       ${_eco_bfd_default})

# Kernel-side stderr tracing for HTTP requests and responses. Defined as
# ECO_KERNEL_DEBUG in the affected kernel libs (ElmKernel_Http, the HttpService
# runtime). See the ECO_KLOG macro in elm-kernel/src/KernelDebug.hpp.
# Default OFF — the `dev` preset
# flips it back ON for diagnostic builds; the `build` and `release` presets
# inherit OFF so user-visible binaries stay quiet on stderr.
option(ECO_KERNEL_DEBUG
       "Enable stderr tracing inside the HTTP / File / zip kernel paths"
       OFF)

if(APPLE)
    # Link brew's openssl@3 static archives into eco, as the Darwin AOT link
    # already does for user programs. Without this FindOpenSSL picks
    # libssl.3.dylib and eco needs `brew install openssl@3` at run time.
    # curl and zlib stay the SDK's system dylibs, so no global suffix change.
    # Same before-any-add_subdirectory() constraint as the block below.
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    if(NOT OPENSSL_ROOT_DIR)
        foreach(_eco_ssl_root /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3)
            if(EXISTS "${_eco_ssl_root}/lib/libssl.a")
                set(OPENSSL_ROOT_DIR "${_eco_ssl_root}")
                break()
            endif()
        endforeach()
    endif()
endif()

# Builds jemalloc 5.3.0 from its release tarball (which ships its configure script, so no autoconf
# is needed) as the imported static library `eco_jemalloc`, with no symbol prefix, so its
# malloc/free/... replace libc's in an executable that links it whole-archive ahead of libc.
# `cflags` is the C flags of the build. Used by eco-boot-native in the glibc builds and by `eco`
# in the static musl build (benchmarks/lowering-mem-loop.md, M1).
#   --disable-lazy-lock: jemalloc starts its background thread through
#     dlsym(RTLD_NEXT, "pthread_create"), which finds nothing in a static binary; without lazy
#     lock it then calls pthread_create directly, with it it aborts. Off by default on Linux; set
#     so that stays true.
function(eco_add_jemalloc cflags)
    if(TARGET eco_jemalloc)
        return()
    endif()
    include(ExternalProject)
    set(_je_prefix ${CMAKE_BINARY_DIR}/_deps/jemalloc)
    ExternalProject_Add(jemalloc_vendored
        URL https://github.com/jemalloc/jemalloc/releases/download/5.3.0/jemalloc-5.3.0.tar.bz2
        URL_HASH SHA256=2db82d1e7119df3e71b7640219b6dfe84789bc0537983c3b7ac4f7189aecfeaa
        PREFIX ${_je_prefix}
        CONFIGURE_COMMAND <SOURCE_DIR>/configure --prefix=<INSTALL_DIR> --disable-shared
                          --disable-cxx --disable-doc --disable-stats --disable-prof
                          --disable-lazy-lock
                          CC=${CMAKE_C_COMPILER} "CFLAGS=${cflags}"
        BUILD_COMMAND make -j build_lib_static
        INSTALL_COMMAND make install_lib_static install_include
        BUILD_BYPRODUCTS ${_je_prefix}/lib/libjemalloc.a
    )
    add_library(eco_jemalloc STATIC IMPORTED GLOBAL)
    set_target_properties(eco_jemalloc PROPERTIES
        IMPORTED_LOCATION ${_je_prefix}/lib/libjemalloc.a)
    add_dependencies(eco_jemalloc jemalloc_vendored)
endfunction()

# The native backend's third-party libraries and allocators: vendored curl/zlib/OpenSSL for the
# static builds, the musl allocators and memory functions, eco-boot-native's allocator.
if(ECO_NATIVE_BACKEND)

if(ECO_STATIC OR WIN32)
    # MUST be set BEFORE any add_subdirectory() that calls find_package on
    # these libs — otherwise the first subdir to call find_package(OpenSSL)
    # / find_package(CURL) / find_package(ZLIB) caches the .so path and
    # later subdirs silently inherit it. elm-kernel (line 92) is added
    # before eco-kernel (line 95) and was triggering exactly that.
    set(OPENSSL_USE_STATIC_LIBS TRUE)
    set(ZLIB_USE_STATIC_LIBS TRUE)
    # Prefer .a over .so for every find_library call. Scoped to the entire
    # build tree — under ECO_STATIC there's no case where we'd want a .so
    # fallback to silently win over an available .a.
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a;${CMAKE_FIND_LIBRARY_SUFFIXES}")

    # Vendor libcurl from source. Debian's libcurl.a was built with HTTP/2
    # + IDN + Brotli + ZSTD + LDAP + GSSAPI + SSH2 + RTMP enabled, but
    # Debian doesn't ship .a archives for any of those transitive deps —
    # linking the system libcurl.a fails with `cannot find -lnghttp2 /
    # -lidn2 / -lgssapi_krb5 / …`. Building a minimal libcurl (only the
    # OpenSSL TLS backend; HTTPS only) sidesteps the problem entirely.
    # Decision Q2 in plans/static-link-eco-binary.md.
    #
    # Vendored at the TOP level (not inside eco-kernel) so the
    # `libcurl_static` target exists before elm-kernel is added — both
    # subdirs link ElmKernel_Http / EcoSystem_HttpStream against it.
    include(FetchContent)

    # Vendor zlib FIRST so curl's find_package(ZLIB) and libzip's
    # find_package(ZLIB) both pick up the FetchContent target. POSIX +
    # ECO_STATIC already had zlib via the apk/Debian package; on Windows
    # there is no system zlib.
    if(WIN32)
        # zlib 1.3.1 (Jan 2024) — first release whose
        # cmake_minimum_required satisfies CMake 4.x's policy
        # (1.2.13 hard-coded 2.4.4 which CMake 4.3 rejects).
        #
        # OVERRIDE_FIND_PACKAGE (CMake 3.24+) makes any later
        # find_package(ZLIB) call resolve to the FetchContent target tree
        # automatically — both libzip and libcurl call find_package(ZLIB)
        # internally and would otherwise fail (no system zlib on Windows).
        # The FetchContent package name MUST match the find_package name
        # exactly ("ZLIB").
        FetchContent_Declare(ZLIB
            GIT_REPOSITORY https://github.com/madler/zlib.git
            GIT_TAG v1.3.1
            GIT_SHALLOW TRUE
            OVERRIDE_FIND_PACKAGE
        )
        FetchContent_MakeAvailable(ZLIB)
        if(NOT TARGET zlibstatic)
            message(FATAL_ERROR "Windows: vendored zlib did not produce the 'zlibstatic' target")
        endif()
        # Some consumers spell it ZLIB::ZLIB — alias for forward compat.
        if(NOT TARGET ZLIB::ZLIB)
            add_library(ZLIB::ZLIB ALIAS zlibstatic)
        endif()
        target_include_directories(zlibstatic INTERFACE
            "${zlib_SOURCE_DIR}"
            "${zlib_BINARY_DIR}")
        # Curl and libzip both later call `export(TARGETS … EXPORT CURLTargets)`
        # — placing libcurl_static (which transitively depends on zlibstatic)
        # into the CURLTargets / libzipTargets export sets, and CMake refuses
        # because zlibstatic itself isn't in any export set. Adding it to an
        # install(EXPORT) rule whose target name matches is the standard
        # remediation — we don't actually need the install artefacts.
        install(TARGETS zlibstatic
            EXPORT zlibstaticTargets
            ARCHIVE  DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            LIBRARY  DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            RUNTIME  DESTINATION "${CMAKE_INSTALL_BINDIR}"
            INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
        export(TARGETS zlibstatic FILE "${CMAKE_BINARY_DIR}/zlibstaticTargets.cmake")
    endif()
    set(BUILD_CURL_EXE        OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS     OFF CACHE BOOL "" FORCE)
    set(BUILD_STATIC_LIBS     ON  CACHE BOOL "" FORCE)
    set(BUILD_TESTING         OFF CACHE BOOL "" FORCE)
    set(BUILD_LIBCURL_DOCS    OFF CACHE BOOL "" FORCE)
    set(BUILD_MISC_DOCS       OFF CACHE BOOL "" FORCE)
    set(ENABLE_CURL_MANUAL    OFF CACHE BOOL "" FORCE)
    if(WIN32)
        # On Windows use schannel (the OS-native TLS stack) — the system
        # certificate store works automatically and no OpenSSL build dep is
        # needed. See plans/build-on-windows.md (Dependency stack).
        set(CURL_USE_OPENSSL  OFF CACHE BOOL "" FORCE)
        set(CURL_USE_SCHANNEL ON  CACHE BOOL "" FORCE)
        # curl's extra warnings reach clang-cl as /clang:-... options, which
        # ccache refuses (win-aot.yml has ccache skip the one warning flag
        # curl adds regardless).
        set(PICKY_COMPILER    OFF CACHE BOOL "" FORCE)
    else()
        set(CURL_USE_OPENSSL  ON  CACHE BOOL "" FORCE)
    endif()
    set(CURL_USE_LIBPSL       OFF CACHE BOOL "" FORCE)
    set(CURL_USE_LIBSSH2      OFF CACHE BOOL "" FORCE)
    set(CURL_USE_GSSAPI       OFF CACHE BOOL "" FORCE)
    set(USE_NGHTTP2           OFF CACHE BOOL "" FORCE)
    set(USE_LIBIDN2           OFF CACHE BOOL "" FORCE)
    set(USE_LIBRTMP           OFF CACHE BOOL "" FORCE)
    set(CURL_BROTLI           OFF CACHE BOOL "" FORCE)
    set(CURL_ZSTD             OFF CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAP     ON  CACHE BOOL "" FORCE)
    set(CURL_DISABLE_LDAPS    ON  CACHE BOOL "" FORCE)
    # Disable protocols we don't use (compiler only fetches https://*).
    set(CURL_DISABLE_DICT     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_FILE     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_FTP      ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_GOPHER   ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_IMAP     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_MQTT     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_POP3     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_RTSP     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_SMB      ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_SMTP     ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_TELNET   ON CACHE BOOL "" FORCE)
    set(CURL_DISABLE_TFTP     ON CACHE BOOL "" FORCE)
    if(WIN32)
        # Curl's install(EXPORT CURLTargets) tries to bake in transitive
        # targets — including our vendored zlibstatic, which isn't part of
        # any export set and triggers "requires target X that is not in
        # any export set" during configure. CURL_DISABLE_INSTALL skips
        # both the install + export rules; we link the static lib directly
        # and don't ship libcurl's CMake config.
        set(CURL_DISABLE_INSTALL  ON  CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(libcurl_vendored
        GIT_REPOSITORY https://github.com/curl/curl.git
        GIT_TAG curl-8_11_0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(libcurl_vendored)

    # Stage D: vendor zlib too — but ONLY for the glibc-output-runtime
    # archive build. Debian's libz.a is not PIC (a -shared trial link fails
    # with `relocation R_X86_64_PC32 cannot be used against symbol
    # 'z_errmsg'`), and zlib members land in every produced .so/.node
    # (vendored curl uses gzip Content-Encoding; libzip requires z). The
    # Alpine/musl path keeps using apk's zlib-static — its outputs are
    # non-PIE static executables where PIC never matters. Tag pinned to
    # bookworm's zlib (1.2.13) so the archive matches the headers curl/zip
    # compile against. PIC comes from the global
    # CMAKE_POSITION_INDEPENDENT_CODE ON (line 7).
    # See plans/stage-d-hybrid-link-profiles.md (step 2).
    if(ECO_GLIBC_OUTPUT_RUNTIME)
        FetchContent_Declare(zlib_vendored
            GIT_REPOSITORY https://github.com/madler/zlib.git
            GIT_TAG v1.2.13
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(zlib_vendored)
        if(NOT TARGET zlibstatic)
            message(FATAL_ERROR "Stage D: vendored zlib did not produce the 'zlibstatic' target")
        endif()
    endif()

    # mimalloc replaces musl's malloc in the static musl build: in every program eco builds,
    # and in `eco` itself when ECO_MUSL_ECO_ALLOCATOR is `mimalloc` (below; plans/bundle-runtime-
    # performance.md, B). musl's mallocng is slow and
    # takes a global lock on every call once a second thread exists, which in eco is always
    # (GC helper threads); kernel paths that allocate per call (List.sort, ListOps scratch
    # vectors) spent about 28 % of their time in it. Built as mimalloc's single object file
    # (the `mimalloc-obj` target), which is linked BEFORE libc.a so its malloc/free/... (and
    # musl's internal __libc_malloc/__libc_calloc/__libc_realloc/__libc_free, under
    # MI_LIBC_MUSL) are the definitions the linker takes, and musl's allocator is never pulled
    # in. The object goes into the bundle as lib/eco-runtime/mimalloc.o.
    if(ECO_STATIC_MUSL)
        set(MI_LIBC_MUSL      ON  CACHE BOOL "" FORCE)
        set(MI_OVERRIDE       ON  CACHE BOOL "" FORCE)
        set(MI_BUILD_OBJECT   ON  CACHE BOOL "" FORCE)
        set(MI_BUILD_SHARED   OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_STATIC   OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(mimalloc_vendored
            GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
            GIT_TAG v2.5.2
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(mimalloc_vendored)
        if(NOT TARGET mimalloc-obj)
            message(FATAL_ERROR "vendored mimalloc did not produce the 'mimalloc-obj' target")
        endif()
    endif()

    # `eco` itself uses jemalloc instead (benchmarks/lowering-mem-loop.md, M1): the lowering's
    # EcoSplit workers free on other threads what the MLIR thread pool allocated, which mimalloc
    # keeps on each page's thread-free list until the owning (idle) thread collects it, so the
    # lowering of a large program peaked near glibc's 10.7 GiB. jemalloc returns such frees to
    # the owning arena and purges them from a background thread. The programs eco builds keep
    # mimalloc.o (above). `mimalloc` here restores the earlier `eco`.
    set(ECO_MUSL_ECO_ALLOCATOR "jemalloc" CACHE STRING "eco's malloc in the static musl build: jemalloc or mimalloc")
    set_property(CACHE ECO_MUSL_ECO_ALLOCATOR PROPERTY STRINGS jemalloc mimalloc)
    if(ECO_STATIC_MUSL AND ECO_MUSL_ECO_ALLOCATOR STREQUAL "jemalloc")
        # The release flags plus the musl build's no-hardening flags (an ExternalProject does
        # not inherit add_compile_options).
        string(JOIN " " _eco_je_musl_cflags
               ${CMAKE_C_FLAGS_RELEASE} ${ECO_MUSL_NO_HARDENING_FLAGS})
        eco_add_jemalloc("${_eco_je_musl_cflags}")
    elseif(ECO_STATIC_MUSL AND NOT ECO_MUSL_ECO_ALLOCATOR STREQUAL "mimalloc")
        message(FATAL_ERROR "ECO_MUSL_ECO_ALLOCATOR must be jemalloc or mimalloc, not '${ECO_MUSL_ECO_ALLOCATOR}'")
    endif()

    # LLVM libc's memcpy/memmove/memset/bcmp/memcmp replace musl's in the static musl build,
    # in `eco` itself and in every program it builds (plans/bundle-runtime-performance.md, D).
    # musl's x86_64 memcpy is a `rep movsq` loop; on the 0-64 byte copies the list kernels make
    # it cost about 10 % of fannkuch-redux. Vendored under runtime/third_party/llvm-libc and
    # built as ONE object file (eco_memfuncs.cpp includes the five entry points), linked
    # BEFORE libc.a like mimalloc.o, so musl's archive members are never pulled in. The five
    # go together: musl's memmove jumps into its memcpy (__memcpy_fwd), so replacing memcpy
    # alone fails the link with a duplicate memcpy. The object goes into the bundle as
    # lib/eco-runtime/memfuncs.o.
    #   -march=x86-64-v3: the AOT target (kEcoTargetCPU in runtime/src/codegen/EcoBackend.h);
    #     LLVM libc picks its code at compile time and musl has no IFUNC, so keep the two in
    #     step.
    #   -ffreestanding -fno-builtin: clang must not turn the copy loops back into calls to
    #     memcpy.
    #   LIBC_COPT_PUBLIC_PACKAGING: give the functions their C names.
    #   LIBC_COPT_MEMCPY_X86_USE_REPMOVSB_FROM_SIZE=2048: LLVM's default never uses
    #     `rep movsb`, and its AVX loop was slower than musl's from 64 KiB up; from 2 KiB
    #     `rep movsb` was the fastest of the three at every size measured.
    #   -mllvm -tail-merge-threshold=0: as LLVM libc's own x86 memcpy build.
    #   -fasynchronous-unwind-tables: LLVM libc drops them (and -ffreestanding can), but
    #     with them perf and gdb can unwind out of memcpy, which they cannot do through musl's.
    if(ECO_STATIC_MUSL)
        set(_eco_llvm_libc_dir ${CMAKE_CURRENT_SOURCE_DIR}/runtime/third_party/llvm-libc)
        add_library(eco-memfuncs-obj OBJECT ${_eco_llvm_libc_dir}/eco_memfuncs.cpp)
        target_include_directories(eco-memfuncs-obj PRIVATE ${_eco_llvm_libc_dir}/libc)
        target_compile_definitions(eco-memfuncs-obj PRIVATE
            LIBC_NAMESPACE=__llvm_libc_eco
            LIBC_COPT_PUBLIC_PACKAGING
            LIBC_COPT_MEMCPY_X86_USE_REPMOVSB_FROM_SIZE=2048)
        set_target_properties(eco-memfuncs-obj PROPERTIES CXX_STANDARD 17 CXX_EXTENSIONS OFF)
        target_compile_options(eco-memfuncs-obj PRIVATE
            -O3 -march=x86-64-v3 -ffreestanding -fno-builtin
            -fno-exceptions -fno-rtti -fno-lto -fasynchronous-unwind-tables
            "SHELL:-mllvm -tail-merge-threshold=0")
    endif()
endif()

# The allocator of eco-boot-native, the backend CLI of the dynamic Linux builds
# (benchmarks/lowering-mem-loop.md, M1): `system` (glibc), `mimalloc` or `jemalloc`. The static
# musl build picks `eco`'s allocator with ECO_MUSL_ECO_ALLOCATOR (above). glibc gives each new thread its own arena and keeps
# freed memory there: the EcoSplit workers are fresh threads, so the gigabytes the MLIR pipeline
# and the partition clones free on the MLIR thread pool stayed mapped, and the lowering of the
# compiler peaked at 10.7 GiB with ~4.5 GiB live. Programs eco builds are unchanged.
set(ECO_BOOT_ALLOCATOR "jemalloc" CACHE STRING "eco-boot-native's malloc: system, mimalloc or jemalloc")
if(NOT ECO_STATIC AND NOT WIN32 AND NOT APPLE AND NOT ECO_GLIBC_OUTPUT_RUNTIME)
    if(ECO_BOOT_ALLOCATOR STREQUAL "mimalloc")
        include(FetchContent)
        set(MI_OVERRIDE       ON  CACHE BOOL "" FORCE)
        set(MI_BUILD_OBJECT   ON  CACHE BOOL "" FORCE)
        set(MI_BUILD_SHARED   OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_STATIC   OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(mimalloc_vendored
            GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
            GIT_TAG v2.5.2
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(mimalloc_vendored)
        if(NOT TARGET mimalloc-obj)
            message(FATAL_ERROR "vendored mimalloc did not produce the 'mimalloc-obj' target")
        endif()
    elseif(ECO_BOOT_ALLOCATOR STREQUAL "jemalloc")
        eco_add_jemalloc("-O2 -g -fPIC")
    endif()
endif()

endif() # ECO_NATIVE_BACKEND (third-party libraries and allocators)

# JVM backend's Java side (plans/jvm-source-layout-and-build.md): the pinned JDK and the Java
# build helpers (cmake/EcoJdk.cmake, cmake/EcoJvm.cmake). Included before test/, compiler/, the
# kernel folders and runtime/jvm so their CMake sees ECO_JAVA, ECO_JAVAC, ECO_JAR,
# ECO_JVM_RUNTIME_JAR and eco_jvm_add_sources. The jvm-* targets, none in ALL (the JDK is fetched
# only when one of them is built), live in runtime/jvm (the jar, added after the kernel folders,
# below), test/jvm (self-tests, box census) and compiler/cmake/JvmBootstrap.cmake.
if(ECO_JVM_BACKEND)
    include(EcoJvm)
endif()

# Stage D archive-only mode: the test tree (needs rapidcheck) and the
# compiler (hard-requires node + pnpm at configure time,
# compiler/CMakeLists.txt) are all gated off — the Debian glibc-runtime
# builder image provides none of those, and the mode only exists to build
# the archive set staged by eco-glibc-runtime-tree below.
if(NOT ECO_GLIBC_OUTPUT_RUNTIME AND NOT ECO_FRONTEND_ONLY)

# RapidCheck is consumed by the test/ subdir's test binary; resolve the
# package here so every platform's test build sees the imported target.
if(ECO_NATIVE_BACKEND)
    find_package(rapidcheck REQUIRED)
endif()

# EXCLUDE_FROM_ALL: test binaries (test, stress-test, mlir-equivalence,
# aot-e2e-runner) are dev-time tools, not distribution artifacts. Build them on
# demand via the convenience targets (`check`, `full`, `stress`,
# `run-mlir-equivalence`, `run-aot-e2e`) — which depend on them explicitly and
# work as advertised — or via `cmake --build build --target <bin>` directly.
# Keeps them out of the default `all` target so `cmake --build … --target
# package` (Stage C bundle) doesn't drag them through the link step.
# On Windows the test/ subdir builds only the `test` binary (the GC + JIT
# E2E suite). The `stress-test`, `mlir-equivalence`, and `aot-e2e-runner`
# targets are gated off below inside test/CMakeLists.txt — they depend on
# TestHttpServer (BSD-sockets + OpenSSL) and on the run-aot-e2e custom
# command that shells out via `sh -c`. Porting those is W5 follow-up.
add_subdirectory(test EXCLUDE_FROM_ALL)

endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME (test)

if(NOT ECO_FRONTEND_ONLY)
    # MLIR-based code generation: the eco dialect (both backends), the native code generation and
    # runtime libraries (ECO_NATIVE_BACKEND) and the JVM code generation (ECO_JVM_BACKEND).
    add_subdirectory(runtime/src/codegen)

    # The kernel packages. Each folder's C++ libraries are configured under ECO_NATIVE_BACKEND.

    # Elm kernel C++ implementation
    add_subdirectory(elm-kernel)

    # Eco kernel C++ implementation (IO operations)
    add_subdirectory(eco-kernel)

    # Eco system C++ implementation (kernels of the public eco/system package)
    add_subdirectory(system-kernel)

    # Eco experimental C++ implementation (kernels of the eco/experimental package:
    # Dynamic and Json.Auto, plans/eco-experimental-package.md)
    add_subdirectory(experimental-kernel)

    # elm-explorations C++ and Java kernels (linear-algebra, webgl, test, markdown, benchmark:
    # plans/eco-0.3.0-elm-explorations.md). Not an Elm package: the Elm sources come from the
    # package registry, so only the ElmExplorations_* archives ship.
    add_subdirectory(elm-explorations-kernel)

    # eco/test's kernels (Eco.Kernel.TestRunner, the eco-test worker): C++ and Java, from the package folder.
    # Here, not in eco-test/CMakeLists.txt (added after the compiler), so that the runtime jar and the `eco`
    # link see them (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md).
    add_subdirectory(eco-test/package/cpp ${CMAKE_BINARY_DIR}/eco-test/kernel)

    # The JIT symbol table, generated from the archives above
    # (plans/eco-run-jit-03-symbol-table.md).
    if(ECO_NATIVE_BACKEND AND NOT ECO_GLIBC_OUTPUT_RUNTIME)
        add_subdirectory(runtime/src/jit/symbols)
    endif()

    # The JVM runtime jar: runtime/jvm/src and the Java source roots the kernel folders registered.
    if(ECO_JVM_BACKEND)
        add_subdirectory(runtime/jvm)
    endif()
endif()

# Guida compiler (Elm compiler written in Elm). Gated off in the Stage D
# archive-only mode: compiler/CMakeLists.txt hard-REQUIREs node + pnpm at
# configure time, neither of which the glibc-runtime builder image has.
if(NOT ECO_GLIBC_OUTPUT_RUNTIME)
    add_subdirectory(compiler)
endif()

# eco-test, the test runner (`eco test` runs it): elm-test-rs's command line, the build of the tests and the
# supervisor. After the compiler, so that eco-test/CMakeLists.txt can name the build tree's `eco` when the
# target exists. plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md.
if(NOT ECO_GLIBC_OUTPUT_RUNTIME)
    add_subdirectory(eco-test)
endif()

#-------------------------------------------------------------------------------
# Stage C: install rules for the distribution bundle
#
# Placed at the top level (rather than each subdirectory) because every
# target referenced here lives in a different subdir, and CMake processes
# install() calls in subdir order. Putting the rules here, after every
# `add_subdirectory(...)`, lets us reference all targets in one place.
#
# Bundle scope is musl-only (Stage B output ABI); the legacy non-MUSL
# build doesn't ship an installable tree. See plans/stage-c-bundle-runtime.md.
#
# Layout produced:
#   <prefix>/bin/eco
#   <prefix>/lib/eco-runtime/ld.lld
#   <prefix>/lib/eco-runtime/{libc,libc++,libc++abi,libunwind,libclang_rt.builtins-*}.a
#   <prefix>/lib/eco-runtime/mimalloc.o   (replaces musl malloc in programs eco builds)
#   <prefix>/lib/eco-runtime/memfuncs.o   (replaces musl memcpy/memmove/memset/bcmp/memcmp)
#   <prefix>/lib/eco-runtime/{libcurl,libssl,libcrypto,libzip,libz}.a
#   <prefix>/lib/eco-runtime/crt/{crt1,crti,crtn,clang_rt.crtbegin-*,clang_rt.crtend-*}.o
#   <prefix>/lib/eco-runtime/project/lib{ElmKernel_*,EcoKernel_*,EcoSystem_*,Eco*Static}.a
#   <prefix>/share/eco/{kernel/eco-kernel,system/system-kernel,experimental/experimental-kernel}/
#   <prefix>/share/eco/THIRD_PARTY_NOTICES.md
#   <prefix>/include/eco/{eco_embed.h,eco_embed.hpp}   (embedding headers for library hosts)
#-------------------------------------------------------------------------------
option(ECO_BUNDLE_STRIP
       "Strip debug info from bundled project archives so AOT-built binaries \
are smaller. Turn OFF to keep debug symbols available in produced executables."
       ON)

if(ECO_STATIC_MUSL)
    # All bundle install rules are tagged with COMPONENT Bundle so that CPack
    # can package this component alone — skipping the auto-generated install
    # rules from add_mlir_library() (libEcoDialect.a etc. under lib/) and from
    # FetchContent (libcurl headers, CURL CMake config, libcurl.pc, etc.).
    # Without this, those land in the bundle and bloat it from ~50 MB to ~98 MB.

    # Native link inputs, for programs eco builds: none in a jar-only bundle
    # (ECO_BUNDLE_NATIVE_OUTPUT OFF, plans/jvm-static-bundle.md J9).
    if(ECO_BUNDLE_NATIVE_OUTPUT)
        # System static archives + LLVM libunwind. Variables come from
        # runtime/src/codegen/CMakeLists.txt's Stage B.5 query block.
        install(FILES
            ${ECO_LIBC_A} ${ECO_LIBCXX_A} ${ECO_LIBCXXABI_A}
            ${LLVM_LIBUNWIND_LIBRARY} ${ECO_COMPILER_RT_BUILTINS_A}
            ${OPENSSL_SSL_LIBRARY} ${OPENSSL_CRYPTO_LIBRARY} ${ECO_LIBZ_A}
            DESTINATION lib/eco-runtime
            COMPONENT Bundle)

        # mimalloc's single object file, linked ahead of libc.a in every program eco builds
        # (eco::config::mimallocObjStatic; plans/bundle-runtime-performance.md, B).
        install(FILES $<TARGET_OBJECTS:mimalloc-obj>
                DESTINATION lib/eco-runtime
                RENAME mimalloc.o
                COMPONENT Bundle)

        # LLVM libc's memory functions as one object file, linked ahead of libc.a in every program
        # eco builds (eco::config::memfuncsObjStatic; plans/bundle-runtime-performance.md, D).
        install(FILES $<TARGET_OBJECTS:eco-memfuncs-obj>
                DESTINATION lib/eco-runtime
                RENAME memfuncs.o
                COMPONENT Bundle)

        # crt objects.
        install(FILES
            ${ECO_CRT1_O_STATIC} ${ECO_CRTI_O} ${ECO_CRTN_O}
            ${ECO_CRTBEGIN_O_STATIC} ${ECO_CRTEND_O_STATIC}
            DESTINATION lib/eco-runtime/crt
            COMPONENT Bundle)

        # Bundled static linker, built statically by the Stage 1 LLVM image.
        install(PROGRAMS ${ECO_BUNDLED_LD_LLD}
                DESTINATION lib/eco-runtime
                COMPONENT Bundle)

        # Project static archives. Collect them all then install in one call.
        set(_eco_project_targets
            EcoEntryStatic EcoRuntimeStatic EcoNativeDriverStatic)
        foreach(mod ${ECO_ELM_KERNEL_MODS})
            list(APPEND _eco_project_targets ElmKernel_${mod})
        endforeach()
        foreach(mod ${ECO_KERNEL_MODS})
            list(APPEND _eco_project_targets EcoKernel_${mod})
        endforeach()
        foreach(mod ${ECO_SYSTEM_MODS})
            list(APPEND _eco_project_targets EcoSystem_${mod})
        endforeach()
        foreach(mod ${ECO_EXPERIMENTAL_MODS})
            list(APPEND _eco_project_targets EcoExperimental_${mod})
        endforeach()
        foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
            list(APPEND _eco_project_targets ElmExplorations_${mod})
        endforeach()
        foreach(mod ${ECO_TEST_MODS})
            list(APPEND _eco_project_targets EcoTest_${mod})
        endforeach()
        install(TARGETS ${_eco_project_targets}
                ARCHIVE DESTINATION lib/eco-runtime/project
                COMPONENT Bundle)
    endif()

    # The licence notices of the third-party code in the archives above (md4c, SRELL) and in the
    # runtime jar (commonmark-java): THIRD_PARTY_NOTICES.md (plans/eco-0.3.0-elm-explorations-07).
    install(FILES ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
            DESTINATION share/eco
            COMPONENT Bundle)

    if(ECO_BUNDLE_NATIVE_OUTPUT)
        # Vendored statics from FetchContent. libcurl_static is created in
        # the top-level FetchContent block at the start of this file; zip
        # comes from eco-kernel's libzip vendoring.
        install(TARGETS libcurl_static zip
                ARCHIVE DESTINATION lib/eco-runtime
                COMPONENT Bundle)
    endif()

    # eco/kernel Elm package — the source the bundled `eco` resolves when
    # user code does `import Eco.MVar`/`Eco.Hash`/etc. via the
    # `--local-package eco/kernel=<path>` flag. FILES_MATCHING with positive
    # patterns is sufficient to drop the in-tree C++ siblings under src/eco-kernel/
    # (lowercase) and any stale elm-stuff/ cache — neither matches *.elm /
    # *.js / *.dat / elm.json / docs.json.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/eco-kernel/
            DESTINATION share/eco/kernel/eco-kernel
            COMPONENT Bundle
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/src/eco-kernel(/|$)" EXCLUDE)

    # eco/system Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-system/ ships as the EcoSystem_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/system-kernel/
            DESTINATION share/eco/system/system-kernel
            COMPONENT Bundle
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-system(/|$)" EXCLUDE)

    # eco/experimental Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-experimental/ ships as the EcoExperimental_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/experimental-kernel/
            DESTINATION share/eco/experimental/experimental-kernel
            COMPONENT Bundle
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-experimental(/|$)" EXCLUDE)

    # eco-test and the eco/test package (eco-test/CMakeLists.txt, eco_test_install_bundle).
    if(ECO_BUNDLE_TOOLS)
        eco_test_install_bundle(Bundle)
    endif()

    if(ECO_BUNDLE_NATIVE_OUTPUT)
        # The embedding headers, for hosts that link a program built as a library (`.so`/`.node`):
        # <prefix>/include/eco/eco_embed.h (C) and eco_embed.hpp (C++20). plans/native-bytes-ports-2.md §2.12.
        install(DIRECTORY ${CMAKE_SOURCE_DIR}/runtime/include/eco/
                DESTINATION include/eco
                COMPONENT Bundle
                FILES_MATCHING
                    PATTERN "*.h"
                    PATTERN "*.hpp")
    endif()

    # The example projects: examples/system (Hello plus the eco/system examples), examples/benchmarks
    # and examples/cpp-ports (an Elm program in a C++ host). Elm sources, elm.json files, the
    # benchmarks' run.mjs, the C++ host and its Makefile, and READMEs; build outputs and caches
    # don't match the filter and drop out.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/examples/
            DESTINATION share/eco/examples
            COMPONENT Bundle
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.mjs"
                PATTERN "*.cpp"
                PATTERN "Makefile"
                PATTERN "README.md"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/eco-stuff(/|$)" EXCLUDE
                REGEX "/build(/|$)" EXCLUDE)

    # The JVM backend's runtime jar, which `eco make --output=x.jar` copies into every program jar:
    # <prefix>/lib/eco-runtime/jvm/eco-runtime.jar, where eco looks for it beside its own
    # lib/eco-runtime (EcoJvmNativeAPI.cpp). Only in a bundle with the JVM backend (preset
    # release-jvm; plans/jvm-static-bundle.md). jvm-runtime is not in ALL, so it must be built
    # before `package`: docker/jvm-build.Dockerfile does.
    if(ECO_JVM_BACKEND)
        install(CODE "
            if(NOT EXISTS \"${ECO_JVM_RUNTIME_JAR}\")
                message(FATAL_ERROR \"${ECO_JVM_RUNTIME_JAR} is missing: build the jvm-runtime target before installing or packaging a bundle with the JVM backend\")
            endif()
        " COMPONENT Bundle)
        install(FILES ${ECO_JVM_RUNTIME_JAR}
                DESTINATION lib/eco-runtime/jvm
                COMPONENT Bundle)
        message(STATUS "Eco bundle: JVM output (lib/eco-runtime/jvm/eco-runtime.jar)")
    endif()

    if(ECO_BUNDLE_NATIVE_OUTPUT)
        # Stage D: merge the Debian-built glibc output-runtime tree into the
        # bundle. ECO_GLIBC_RUNTIME_TREE points at the tree staged by the
        # eco-glibc-runtime-tree target of a glibc-host configure (COPY
        # --from=glibc-runtime in docker/static-build.Dockerfile). The bundle
        # stays buildable without it — eco then refuses .so/.node outputs with
        # the capability error in EcoNativeDriver.cpp. Declared BEFORE the
        # ECO_BUNDLE_STRIP rule below so its GLOB_RECURSE (which already spans
        # lib/eco-runtime recursively) covers the glibc/ subtree at strip time.
        # See plans/stage-d-hybrid-link-profiles.md (step 3).
        if(ECO_GLIBC_RUNTIME_TREE)
            if(NOT EXISTS "${ECO_GLIBC_RUNTIME_TREE}")
                message(FATAL_ERROR
                    "ECO_GLIBC_RUNTIME_TREE does not exist: ${ECO_GLIBC_RUNTIME_TREE}")
            endif()
            install(DIRECTORY ${ECO_GLIBC_RUNTIME_TREE}/
                    DESTINATION lib/eco-runtime/glibc
                    COMPONENT Bundle)
            message(STATUS "Eco bundle: Stage D glibc output runtime from ${ECO_GLIBC_RUNTIME_TREE}")
        else()
            message(STATUS "Eco bundle: no ECO_GLIBC_RUNTIME_TREE — .so/.node outputs disabled in this bundle")
        endif()

        # Strip debug info from every bundled archive AND crt object. The bundled
        # static ld.lld is built without zlib support (LLVM_ENABLE_ZLIB=OFF inherited
        # from the LLVM base image), so it cannot decompress the ELFCOMPRESS_ZLIB
        # .debug_* sections in Alpine's musl libc.a / crt objects / openssl statics;
        # stripping removes those sections entirely. CPACK_STRIP_FILES only handles
        # executables and .so's, not static archives or .o files.
        #
        # Two correctness details — both previously let compressed sections reach the
        # bundle, surfacing only once a real (zlib-less) static ld.lld shipped:
        #   - Glob *.o as well as *.a: the crt objects (crt1/crti/crtn,
        #     clang_rt.crtbegin/end) are .o and were never covered.
        #   - Prefix with $ENV{DESTDIR}: under CPack the staged tree lives at
        #     $ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}; globbing the bare prefix matched
        #     nothing during packaging, so the .a shipped unstripped.
        if(ECO_BUNDLE_STRIP)
            install(CODE "
                set(_eco_rt \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/eco-runtime\")
                file(GLOB_RECURSE _bundle_objs \"\${_eco_rt}/*.a\" \"\${_eco_rt}/*.o\")
                foreach(_o \${_bundle_objs})
                    execute_process(
                        COMMAND ${CMAKE_STRIP} --strip-debug \${_o}
                        RESULT_VARIABLE _eco_strip_rc)
                    if(NOT _eco_strip_rc EQUAL 0)
                        message(FATAL_ERROR
                            \"Stage C: strip --strip-debug failed on \${_o} (rc=\${_eco_strip_rc})\")
                    endif()
                endforeach()
            " COMPONENT Bundle)
        endif()
    endif()
endif()

#-------------------------------------------------------------------------------
# M4: Darwin distribution bundle.
#
# Reuses the Stage C lib/eco-runtime/project/*.a layout but only carries the
# project archives, vendored libzip, and the brew openssl@3 statics — no crt,
# no libc, no bundled linker (the user's Xcode Command Line Tools supply ld64
# and the SDK). The eco runtime's resolveFile() walks <exe>/../lib/eco-runtime
# the same way as on Linux, so eco-boot-native installed at <prefix>/bin/
# finds the archives without configuration.
#
# Layout produced:
#   <prefix>/bin/eco-boot-native             (AOT lowering + linking driver)
#   <prefix>/bin/eco-compiler                (Stage 6 front-end, optional)
#   <prefix>/lib/eco-runtime/project/lib*.a
#   <prefix>/lib/eco-runtime/project/{libzip,libssl,libcrypto}.a
#   <prefix>/share/eco/kernel/eco-kernel/
#   <prefix>/share/eco/system/system-kernel/
#   <prefix>/share/eco/experimental/experimental-kernel/
#   <prefix>/share/eco/examples/
#   <prefix>/share/eco/THIRD_PARTY_NOTICES.md
#
# Notes vs Linux Stage C:
#   - No crt subdir; ld64 needs no user-supplied startup objects.
#   - No bundled linker; Xcode CLT's ld64 is the platform's contract.
#   - No glibc/ output-runtime subtree; .so/.node outputs deferred (only
#     the executable profile is supported in M4).
#   - No bundle strip pass yet — bundle size is unverified; CPack TGZ first,
#     stripping is a follow-up if size matters.
#-------------------------------------------------------------------------------
if(APPLE AND ECO_NATIVE_BACKEND AND NOT ECO_GLIBC_OUTPUT_RUNTIME)
    # Project archives — same shape as the Linux Stage C list.
    set(_eco_project_targets
        EcoEntryStatic EcoEmbedStatic EcoRuntimeStatic EcoNativeDriverStatic)
    if(TARGET EcoNodeGlue)
        list(APPEND _eco_project_targets EcoNodeGlue)
    endif()
    foreach(mod ${ECO_ELM_KERNEL_MODS})
        list(APPEND _eco_project_targets ElmKernel_${mod})
    endforeach()
    foreach(mod ${ECO_KERNEL_MODS})
        list(APPEND _eco_project_targets EcoKernel_${mod})
    endforeach()
    foreach(mod ${ECO_SYSTEM_MODS})
        list(APPEND _eco_project_targets EcoSystem_${mod})
    endforeach()
    foreach(mod ${ECO_EXPERIMENTAL_MODS})
        list(APPEND _eco_project_targets EcoExperimental_${mod})
    endforeach()
    foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
        list(APPEND _eco_project_targets ElmExplorations_${mod})
    endforeach()
    foreach(mod ${ECO_TEST_MODS})
        list(APPEND _eco_project_targets EcoTest_${mod})
    endforeach()
    install(TARGETS ${_eco_project_targets}
            ARCHIVE DESTINATION lib/eco-runtime/project
            COMPONENT BundleDarwin)

    # The licence notices of the third-party code in the archives above (md4c, SRELL) and in the
    # runtime jar (commonmark-java): THIRD_PARTY_NOTICES.md (plans/eco-0.3.0-elm-explorations-07).
    install(FILES ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
            DESTINATION share/eco
            COMPONENT BundleDarwin)

    # Vendored libzip (FetchContent target `zip`). Lands in project/ rather
    # than the parent runtime dir so the same RuntimeFile basename + subdir
    # ("libzip.a", "project") in EcoBootConfig.h resolves cleanly.
    install(TARGETS zip
            ARCHIVE DESTINATION lib/eco-runtime/project
            COMPONENT BundleDarwin)

    # Brew openssl@3 statics. Discovered by runtime/src/codegen/CMakeLists.txt
    # under the if(APPLE) Phase-3 block; mirrored here so the bundle carries
    # them at lib/eco-runtime/project/{libssl,libcrypto}.a.
    if(ECO_DARWIN_LIBSSL_A AND ECO_DARWIN_LIBCRYPTO_A)
        install(FILES ${ECO_DARWIN_LIBSSL_A} ${ECO_DARWIN_LIBCRYPTO_A}
                DESTINATION lib/eco-runtime/project
                COMPONENT BundleDarwin)
    endif()

    # bin/eco itself is installed by compiler/CMakeLists.txt (Stage 9) —
    # the only user-facing binary. eco-boot-native (back-end only) and
    # eco-compiler (front-end only) are absorbed into eco's fused image
    # (EcoNativeDriverStatic + eco-stage9.o), so the bundle ships them
    # only as part of the unified binary. Matches the Linux Stage C layout
    # (which also installs just bin/eco).

    # Kernel Elm sources — same patterns as Linux.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/eco-kernel/
            DESTINATION share/eco/kernel/eco-kernel
            COMPONENT BundleDarwin
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/src/eco-kernel(/|$)" EXCLUDE)

    # eco/system Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-system/ ships as the EcoSystem_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/system-kernel/
            DESTINATION share/eco/system/system-kernel
            COMPONENT BundleDarwin
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-system(/|$)" EXCLUDE)

    # eco/experimental Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-experimental/ ships as the EcoExperimental_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/experimental-kernel/
            DESTINATION share/eco/experimental/experimental-kernel
            COMPONENT BundleDarwin
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-experimental(/|$)" EXCLUDE)

    # eco-test and the eco/test package (eco-test/CMakeLists.txt, eco_test_install_bundle).
    eco_test_install_bundle(BundleDarwin)

    # The embedding headers, for hosts that link a program built as a library (`.so`/`.node`):
    # <prefix>/include/eco/eco_embed.h (C) and eco_embed.hpp (C++20). plans/native-bytes-ports-2.md §2.12.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/runtime/include/eco/
            DESTINATION include/eco
            COMPONENT BundleDarwin
            FILES_MATCHING
                PATTERN "*.h"
                PATTERN "*.hpp")

    # The example projects: examples/system (Hello plus the eco/system examples), examples/benchmarks
    # and examples/cpp-ports, as in the Linux bundle.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/examples/
            DESTINATION share/eco/examples
            COMPONENT BundleDarwin
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.mjs"
                PATTERN "*.cpp"
                PATTERN "Makefile"
                PATTERN "README.md"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/eco-stuff(/|$)" EXCLUDE
                REGEX "/build(/|$)" EXCLUDE)
endif()

#-------------------------------------------------------------------------------
# W4 Windows bundle (CPack ZIP). Mirrors the Darwin install set above with the
# Win64 dep stack: no OpenSSL (TLS via schannel, SHA via BCrypt CNG), and the
# vendored libcurl_static + zip + zlibstatic carry the rest of the static
# closure. v1 ships eco-compiler.exe (Stage 6 AOT output); once the self-hosted
# Stages 7-9 chain fits inside the GH Actions job ceiling the binary install
# below swaps to bin/eco.exe (Stage 9), matching the Darwin shape exactly.
#-------------------------------------------------------------------------------
if(WIN32 AND ECO_NATIVE_BACKEND)
    # Project archives — same list as BundleDarwin. .lib instead of .a, but
    # the CMake target names + DESTINATION layout match Darwin exactly so the
    # AOT eco-boot-native picks them up at bundle-relative paths in either
    # OS via the same RuntimeFile basename + subdir entry in EcoBootConfig.h.
    set(_eco_project_targets_win
        EcoEntryStatic EcoEmbedStatic EcoRuntimeStatic EcoNativeDriverStatic)
    if(TARGET EcoNodeGlue)
        list(APPEND _eco_project_targets_win EcoNodeGlue)
    endif()
    foreach(mod ${ECO_ELM_KERNEL_MODS})
        list(APPEND _eco_project_targets_win ElmKernel_${mod})
    endforeach()
    foreach(mod ${ECO_KERNEL_MODS})
        list(APPEND _eco_project_targets_win EcoKernel_${mod})
    endforeach()
    foreach(mod ${ECO_SYSTEM_MODS})
        list(APPEND _eco_project_targets_win EcoSystem_${mod})
    endforeach()
    foreach(mod ${ECO_EXPERIMENTAL_MODS})
        list(APPEND _eco_project_targets_win EcoExperimental_${mod})
    endforeach()
    foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
        list(APPEND _eco_project_targets_win ElmExplorations_${mod})
    endforeach()
    foreach(mod ${ECO_TEST_MODS})
        list(APPEND _eco_project_targets_win EcoTest_${mod})
    endforeach()
    install(TARGETS ${_eco_project_targets_win}
            ARCHIVE DESTINATION lib/eco-runtime/project
            COMPONENT BundleWindows)

    # The licence notices of the third-party code in the archives above (md4c, SRELL) and in the
    # runtime jar (commonmark-java): THIRD_PARTY_NOTICES.md (plans/eco-0.3.0-elm-explorations-07).
    install(FILES ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
            DESTINATION share/eco
            COMPONENT BundleWindows)

    # Vendored statics — libcurl (schannel TLS), libzip (read-only zip
    # extraction), zlib (curl + libzip dep). These land at the same
    # lib/eco-runtime/project/ path the .lib archives use so the
    # RuntimeFile resolver finds them next to the project archives.
    install(TARGETS libcurl_static zip zlibstatic
            ARCHIVE DESTINATION lib/eco-runtime/project
            COMPONENT BundleWindows)

    # Eco binary — the install rule for bin/eco.exe lives in
    # compiler/CMakeLists.txt next to the add_executable(eco …) target
    # itself (mirroring how BundleDarwin wires it there). Kept out of
    # this top-level block for symmetry with the Darwin layout.

    # Kernel Elm sources — same shape and filter as BundleDarwin.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/eco-kernel/
            DESTINATION share/eco/kernel/eco-kernel
            COMPONENT BundleWindows
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/src/eco-kernel(/|$)" EXCLUDE)

    # eco/system Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-system/ ships as the EcoSystem_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/system-kernel/
            DESTINATION share/eco/system/system-kernel
            COMPONENT BundleWindows
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-system(/|$)" EXCLUDE)

    # eco/experimental Elm package — same filter as eco/kernel above; the C++ under
    # src/eco-experimental/ ships as the EcoExperimental_* archives instead.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/experimental-kernel/
            DESTINATION share/eco/experimental/experimental-kernel
            COMPONENT BundleWindows
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/src/eco-experimental(/|$)" EXCLUDE)

    # eco-test and the eco/test package (eco-test/CMakeLists.txt, eco_test_install_bundle).
    eco_test_install_bundle(BundleWindows)

    # The embedding headers, for hosts that link a program built as a library (`.so`/`.node`):
    # <prefix>/include/eco/eco_embed.h (C) and eco_embed.hpp (C++20). plans/native-bytes-ports-2.md §2.12.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/runtime/include/eco/
            DESTINATION include/eco
            COMPONENT BundleWindows
            FILES_MATCHING
                PATTERN "*.h"
                PATTERN "*.hpp")

    # The example projects: examples/system (Hello plus the eco/system examples), examples/benchmarks
    # and examples/cpp-ports, as in the Linux bundle.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/examples/
            DESTINATION share/eco/examples
            COMPONENT BundleWindows
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.mjs"
                PATTERN "*.cpp"
                PATTERN "Makefile"
                PATTERN "README.md"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/eco-stuff(/|$)" EXCLUDE
                REGEX "/build(/|$)" EXCLUDE)
endif()

#-------------------------------------------------------------------------------
# Stage D (Debian side): stage the glibc output-runtime tree.
#
# Archive-only mode (see the ECO_GLIBC_OUTPUT_RUNTIME option above): builds
# the glibc-ABI, PIC archive set that the musl bundle ships under
# lib/eco-runtime/glibc/, plus the glibc/gcc CRT objects, then runs a PIC
# audit + glibc-floor computation (cmake/GlibcRuntimeAudit.cmake). Consumed
# by the Alpine bundle configure via -DECO_GLIBC_RUNTIME_TREE=<out>.
# See plans/stage-d-hybrid-link-profiles.md (step 2).
#-------------------------------------------------------------------------------
if(ECO_GLIBC_OUTPUT_RUNTIME)
    set(ECO_GLIBC_RUNTIME_TREE_OUT "${CMAKE_BINARY_DIR}/glibc-runtime-tree"
        CACHE PATH "Staging dir for the Stage D glibc output-runtime tree")

    # LLVM runtime statics (libc++/libc++abi/libunwind/compiler-rt
    # builtins), glibc-targeting. Sourced from the HOST toolchain's
    # packages — on the glibc-runtime Docker stage that's Debian apt
    # (libc++-dev, libc++abi-dev, libclang-rt-dev, libunwind-XX-dev) —
    # mirroring exactly how the musl side takes them from Alpine apk.
    # Discovery reuses the musl block's mechanisms: clang
    # -print-file-name for libc++/libc++abi, --print-libgcc-file-name
    # for the builtins, and cmake/LLVMLibunwind.cmake's result for
    # libunwind (point LLVM_INSTALL_PREFIX at e.g. /usr/lib/llvm-14 for
    # apt layouts — its lib/ + include/ match the expected shape).
    # PIC-ness of the distro archives is NOT assumed: the staging
    # audit's trial links are the gate.
    # ECO_GLIBC_LLVM_RUNTIMES_DIR overrides discovery entirely with a
    # dir holding the four canonical basenames (testing / exotic hosts).
    set(ECO_GLIBC_LLVM_RUNTIMES_DIR ""
        CACHE PATH "Override dir holding glibc-PIC libc++.a/libc++abi.a/libunwind.a/libclang_rt.builtins-x86_64.a (empty = discover from host toolchain)")
    if(ECO_GLIBC_LLVM_RUNTIMES_DIR)
        set(ECO_GLIBC_LIBCXX_A    "${ECO_GLIBC_LLVM_RUNTIMES_DIR}/libc++.a")
        set(ECO_GLIBC_LIBCXXABI_A "${ECO_GLIBC_LLVM_RUNTIMES_DIR}/libc++abi.a")
        set(ECO_GLIBC_UNWIND_A    "${ECO_GLIBC_LLVM_RUNTIMES_DIR}/libunwind.a")
        set(ECO_GLIBC_BUILTINS_A  "${ECO_GLIBC_LLVM_RUNTIMES_DIR}/libclang_rt.builtins-x86_64.a")
    else()
        _eco_query_clang_path(ECO_GLIBC_LIBCXX_A    libc++.a)
        _eco_query_clang_path(ECO_GLIBC_LIBCXXABI_A libc++abi.a)
        execute_process(
            COMMAND ${CMAKE_C_COMPILER} --print-libgcc-file-name -rtlib=compiler-rt
            OUTPUT_VARIABLE ECO_GLIBC_BUILTINS_A
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        get_filename_component(ECO_GLIBC_BUILTINS_A "${ECO_GLIBC_BUILTINS_A}" REALPATH)
        # LLVMLibunwind.cmake already found the static archive (ECO_STATIC
        # is ON in this mode) — reusing it guarantees the staged libunwind
        # matches the headers EcoRuntimeStatic compiled against.
        set(ECO_GLIBC_UNWIND_A "${LLVM_LIBUNWIND_LIBRARY}")
    endif()
    # glibc's static link glue. `atexit`, `at_quick_exit`, `pthread_atfork`,
    # `__stack_chk_fail_local` and the old `__libc_csu_*` are NOT dynamically
    # exported by libc.so.6 — they live only in libc_nonshared.a, the static
    # half of glibc's `-lc` (which is the GNU ld script
    #   GROUP ( libc.so.6 libc_nonshared.a ) ).
    # The Stage D recipe links no libc (symbols bind from the host at load),
    # so without this archive a produced .so/.node references `atexit`
    # (eco_embed.cpp registers an atexit teardown hook) with nothing to
    # resolve it → "undefined symbol: atexit" at dlopen, on EVERY glibc host.
    # Its members call __cxa_atexit (dynamic, exported by libc.so.6) +
    # __dso_handle (from crtbeginS.o), so shipping it adds NO NEEDED entry.
    _eco_query_clang_path(ECO_GLIBC_LIBC_NONSHARED_A libc_nonshared.a)
    foreach(_v ECO_GLIBC_LIBCXX_A ECO_GLIBC_LIBCXXABI_A ECO_GLIBC_UNWIND_A
               ECO_GLIBC_BUILTINS_A ECO_GLIBC_LIBC_NONSHARED_A)
        if(NOT IS_ABSOLUTE "${${_v}}" OR NOT EXISTS "${${_v}}")
            message(FATAL_ERROR "Stage D: ${_v} did not resolve to an existing file: "
                "'${${_v}}'. Install the LLVM runtime dev packages "
                "(Debian: libc++-dev libc++abi-dev libclang-rt-dev libunwind-<N>-dev, "
                "with -DLLVM_INSTALL_PREFIX=/usr/lib/llvm-<N>) or set "
                "ECO_GLIBC_LLVM_RUNTIMES_DIR.")
        endif()
    endforeach()
    message(STATUS "Stage D glibc runtime statics:")
    message(STATUS "  libc++.a:    ${ECO_GLIBC_LIBCXX_A}")
    message(STATUS "  libc++abi.a: ${ECO_GLIBC_LIBCXXABI_A}")
    message(STATUS "  libunwind.a: ${ECO_GLIBC_UNWIND_A}")
    message(STATUS "  builtins.a:  ${ECO_GLIBC_BUILTINS_A}")
    message(STATUS "  libc_nonshared.a: ${ECO_GLIBC_LIBC_NONSHARED_A}")

    if(NOT TARGET EcoNodeGlue)
        message(FATAL_ERROR "Stage D: EcoNodeGlue target missing — the vendored "
            "node-api headers (runtime/third_party/node-api-headers) should make it "
            "unconditional; check the find_path in runtime/src/codegen/CMakeLists.txt")
    endif()

    # Project archives staged under project/ keep their target basenames
    # (they match the glibc* RuntimeFile declarations in EcoBootConfig.h);
    # dep archives are copied to canonical names; CRT objects come from the
    # clang queries in runtime/src/codegen/CMakeLists.txt, which on this
    # glibc host resolve to the real glibc/gcc files. Deliberately NOT
    # staged: EcoEntryStatic (no glibc consumer until dynamic executables)
    # and EcoNativeDriverStatic (never on the AOT link line; would drag the
    # whole MLIR object graph into this stage).
    set(_glibc_project_files
        $<TARGET_FILE:EcoRuntimeStatic>
        $<TARGET_FILE:EcoEmbedStatic>
        $<TARGET_FILE:EcoNodeGlue>)
    set(_glibc_tree_deps EcoRuntimeStatic EcoEmbedStatic EcoNodeGlue
        libcurl_static zip zlibstatic)
    foreach(mod ${ECO_ELM_KERNEL_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:ElmKernel_${mod}>)
        list(APPEND _glibc_tree_deps ElmKernel_${mod})
    endforeach()
    foreach(mod ${ECO_KERNEL_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:EcoKernel_${mod}>)
        list(APPEND _glibc_tree_deps EcoKernel_${mod})
    endforeach()
    foreach(mod ${ECO_SYSTEM_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:EcoSystem_${mod}>)
        list(APPEND _glibc_tree_deps EcoSystem_${mod})
    endforeach()
    foreach(mod ${ECO_EXPERIMENTAL_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:EcoExperimental_${mod}>)
        list(APPEND _glibc_tree_deps EcoExperimental_${mod})
    endforeach()
    foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:ElmExplorations_${mod}>)
        list(APPEND _glibc_tree_deps ElmExplorations_${mod})
    endforeach()
    foreach(mod ${ECO_TEST_MODS})
        list(APPEND _glibc_project_files $<TARGET_FILE:EcoTest_${mod}>)
        list(APPEND _glibc_tree_deps EcoTest_${mod})
    endforeach()

    set(_tree "${ECO_GLIBC_RUNTIME_TREE_OUT}")
    add_custom_target(eco-glibc-runtime-tree
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${_tree}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_tree}/crt" "${_tree}/project"
        COMMAND ${CMAKE_COMMAND} -E copy ${_glibc_project_files} "${_tree}/project"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:libcurl_static> "${_tree}/libcurl.a"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:zip>            "${_tree}/libzip.a"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:zlibstatic>     "${_tree}/libz.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${OPENSSL_SSL_LIBRARY}"      "${_tree}/libssl.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${OPENSSL_CRYPTO_LIBRARY}"   "${_tree}/libcrypto.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_GLIBC_LIBCXX_A}"    "${_tree}/libc++.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_GLIBC_LIBCXXABI_A}" "${_tree}/libc++abi.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_GLIBC_UNWIND_A}"    "${_tree}/libunwind.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_GLIBC_BUILTINS_A}"  "${_tree}/libclang_rt.builtins-x86_64.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_GLIBC_LIBC_NONSHARED_A}" "${_tree}/libc_nonshared.a"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_CRTI_O}"     "${_tree}/crt/crti.o"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_CRTN_O}"     "${_tree}/crt/crtn.o"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_CRTBEGIN_O}" "${_tree}/crt/crtbeginS.o"
        COMMAND ${CMAKE_COMMAND} -E copy "${ECO_CRTEND_O}"   "${_tree}/crt/crtendS.o"
        COMMAND ${CMAKE_COMMAND}
            -DTREE=${_tree}
            -P ${CMAKE_SOURCE_DIR}/cmake/GlibcRuntimeAudit.cmake
        DEPENDS ${_glibc_tree_deps}
        COMMENT "Stage D: staging + auditing the glibc output-runtime tree at ${_tree}"
        VERBATIM)
endif()

#-------------------------------------------------------------------------------
# Stage C: distribution bundles via CPack
#
# Produces `eco-0.1.0-x86_64-linux-musl.{tar.gz,zip}` via `cmake --build
# <build> --target package`. The TGZ and ZIP generators package the install
# tree defined by the `install()` rules in compiler/ and runtime/src/codegen/.
# Bundle scope is musl-only (Stage B output ABI); see plans/stage-c-bundle-runtime.md.
#-------------------------------------------------------------------------------
if(ECO_STATIC_MUSL)
    # Package version: the same source of truth as the binary's user-facing
    # version (see compiler/CMakeLists.txt). version.txt holds the baseline;
    # a tagged release passes -DECO_VERSION_OVERRIDE=<v> to stamp both the
    # bundle names and `eco --version` with one knob. Unlike the binary's
    # version we never append the -dev-<git-describe> suffix here — package
    # filenames must be a clean semver.
    file(READ "${CMAKE_SOURCE_DIR}/version.txt" ECO_PACKAGE_VERSION)
    string(STRIP "${ECO_PACKAGE_VERSION}" ECO_PACKAGE_VERSION)
    if(ECO_VERSION_OVERRIDE)
        set(ECO_PACKAGE_VERSION "${ECO_VERSION_OVERRIDE}")
    endif()
    message(STATUS "Eco bundle version: ${ECO_PACKAGE_VERSION}")

    # The bundle's name: `eco`, or `eco-jvm` for the experimental bundle with JVM output (preset
    # release-jvm, docker/jvm-build.Dockerfile; plans/jvm-static-bundle.md). It names the archives,
    # the .deb file and the Debian package.
    set(ECO_BUNDLE_NAME "eco" CACHE STRING
        "Name of the CPack bundle: archives <name>-<version>-x86_64-linux-musl, <name>_<version>_amd64.deb")
    if(NOT ECO_BUNDLE_NAME MATCHES "^[a-z0-9][a-z0-9.+-]*$")
        message(FATAL_ERROR "ECO_BUNDLE_NAME '${ECO_BUNDLE_NAME}' is not a valid Debian package name")
    endif()
    set(CPACK_PACKAGE_NAME "${ECO_BUNDLE_NAME}")
    set(CPACK_PACKAGE_VERSION "${ECO_PACKAGE_VERSION}")
    set(CPACK_PACKAGE_FILE_NAME "${ECO_BUNDLE_NAME}-${ECO_PACKAGE_VERSION}-x86_64-linux-musl")
    # DEB joins TGZ;ZIP for v0.1.0 (plans/release-bundle-v0.1.0.md). The
    # per-generator install prefix is set in cmake/CPackProjectConfig.cmake.
    set(CPACK_GENERATOR "TGZ;ZIP;DEB")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Eco — Elm compiler with static AOT runtime (Stage B / MUSL)")
    set(CPACK_PACKAGE_VENDOR "thesett")
    # Strips the eco binary at package time: CPack strips only what
    # install(TARGETS) installs. ld.lld and eco-run are installed with
    # install(PROGRAMS), so it leaves them alone; eco-run's Release build strips
    # itself, keeping the two GDB JIT symbols (runtime/src/jit/EcoRun.cmake,
    # SYS_012). Static archives are stripped separately via install(CODE …) in
    # runtime/src/codegen/CMakeLists.txt, gated on ECO_BUNDLE_STRIP.
    set(CPACK_STRIP_FILES ON)
    # Restrict the package to the explicit Bundle component so add_mlir_library
    # and FetchContent's auto-installed install rules (libEcoDialect.a, curl
    # headers, cmake config, libcurl.pc, etc.) do not pollute the archive.
    set(CPACK_COMPONENTS_ALL Bundle)
    set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
    set(CPACK_DEB_COMPONENT_INSTALL ON)
    # Archive component installs default to <component-name>/-prefixed file
    # names (eco-0.1.0-…-Bundle.tar.gz). Override so we get the bare name.
    set(CPACK_ARCHIVE_BUNDLE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}")

    # Debian package metadata. Static binary → empty Depends. /usr/local
    # prefix is set per-generator in cmake/CPackProjectConfig.cmake.
    set(CPACK_DEBIAN_PACKAGE_NAME         "${ECO_BUNDLE_NAME}")
    set(CPACK_DEBIAN_PACKAGE_VERSION      "${CPACK_PACKAGE_VERSION}")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER
        "thesett <anthropic@thesett.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION      "devel")
    set(CPACK_DEBIAN_PACKAGE_DEPENDS      "")
    set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
        "Eco - Elm compiler with static AOT runtime (experimental Stage B MUSL build)")
    if(ECO_JVM_BACKEND)
        string(APPEND CPACK_PACKAGE_DESCRIPTION_SUMMARY ", with JVM (.jar) output")
        string(APPEND CPACK_DEBIAN_PACKAGE_DESCRIPTION ", with experimental JVM (.jar) output")
    endif()
    # Bundle component → single .deb (no -bundle suffix in the filename).
    set(CPACK_DEBIAN_BUNDLE_FILE_NAME     "${ECO_BUNDLE_NAME}_${ECO_PACKAGE_VERSION}_amd64.deb")
    set(CPACK_DEBIAN_BUNDLE_PACKAGE_NAME  "${ECO_BUNDLE_NAME}")
    # Every bundle installs /usr/local/lib/eco-runtime and /usr/local/share/eco, so another
    # bundle's package takes the place of eco's. It provides eco only if it installs bin/eco.
    if(NOT ECO_BUNDLE_NAME STREQUAL "eco")
        set(CPACK_DEBIAN_PACKAGE_CONFLICTS "eco")
        set(CPACK_DEBIAN_PACKAGE_REPLACES  "eco")
        if(ECO_BUNDLE_EXE_NAME STREQUAL "eco")
            set(CPACK_DEBIAN_PACKAGE_PROVIDES "eco")
        endif()
    endif()

    # Per-generator overrides (DEB → /usr/local prefix + Debian-style file
    # name). Loaded by CPack once per generator with ${CPACK_GENERATOR} set.
    set(CPACK_PROJECT_CONFIG_FILE
        "${CMAKE_SOURCE_DIR}/cmake/CPackProjectConfig.cmake")

    include(CPack)
elseif(APPLE AND ECO_NATIVE_BACKEND AND NOT ECO_GLIBC_OUTPUT_RUNTIME)
    # M4 Darwin CPack: TGZ only for v1. Notarized .pkg / Homebrew formula
    # are tracked as follow-ups (out of scope per plans/build-on-mac.md).
    # File-name carries the host arch so a future Intel bundle from
    # macos-15-intel doesn't collide.
    file(READ "${CMAKE_SOURCE_DIR}/version.txt" ECO_PACKAGE_VERSION)
    string(STRIP "${ECO_PACKAGE_VERSION}" ECO_PACKAGE_VERSION)
    if(ECO_VERSION_OVERRIDE)
        set(ECO_PACKAGE_VERSION "${ECO_VERSION_OVERRIDE}")
    endif()
    if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
        set(_eco_pkg_arch "arm64")
    else()
        set(_eco_pkg_arch "x86_64")
    endif()
    message(STATUS "Eco bundle (Darwin) version: ${ECO_PACKAGE_VERSION} arch: ${_eco_pkg_arch}")

    set(CPACK_PACKAGE_NAME "eco")
    set(CPACK_PACKAGE_VERSION "${ECO_PACKAGE_VERSION}")
    set(CPACK_PACKAGE_FILE_NAME
        "eco-${ECO_PACKAGE_VERSION}-${_eco_pkg_arch}-darwin")
    set(CPACK_GENERATOR "TGZ")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Eco — Elm compiler with native AOT runtime (macOS, Mach-O)")
    set(CPACK_PACKAGE_VENDOR "thesett")
    # Strip the eco-boot-native binary; static archives are left alone for
    # now (no Darwin-specific archive strip pass — symbol-table size is
    # small relative to the LLVM-heavy eco-boot-native itself).
    set(CPACK_STRIP_FILES ON)
    # Restrict to the BundleDarwin component so add_mlir_library and
    # FetchContent's auto-installed install rules don't pollute the tarball.
    set(CPACK_COMPONENTS_ALL BundleDarwin)
    set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
    set(CPACK_ARCHIVE_BUNDLEDARWIN_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}")

    include(CPack)
elseif(WIN32 AND ECO_NATIVE_BACKEND)
    # W4 Windows CPack: ZIP only for v1. MSI / Chocolatey / winget formula
    # are tracked as follow-ups (out of scope per plans/build-on-windows.md).
    # File-name carries the host arch — Win64 is the only target shape today
    # (Win-on-ARM is a separate port behind plans/build-on-windows-arm.md if
    # it ever lands).
    file(READ "${CMAKE_SOURCE_DIR}/version.txt" ECO_PACKAGE_VERSION)
    string(STRIP "${ECO_PACKAGE_VERSION}" ECO_PACKAGE_VERSION)
    if(ECO_VERSION_OVERRIDE)
        set(ECO_PACKAGE_VERSION "${ECO_VERSION_OVERRIDE}")
    endif()
    # Win64 only for now; matches the win-build preset's
    # -DCMAKE_SYSTEM_PROCESSOR=AMD64 implicit default.
    set(_eco_pkg_arch_win "x86_64")
    message(STATUS "Eco bundle (Windows) version: ${ECO_PACKAGE_VERSION} arch: ${_eco_pkg_arch_win}")

    set(CPACK_PACKAGE_NAME "eco")
    set(CPACK_PACKAGE_VERSION "${ECO_PACKAGE_VERSION}")
    set(CPACK_PACKAGE_FILE_NAME
        "eco-${ECO_PACKAGE_VERSION}-${_eco_pkg_arch_win}-windows")
    set(CPACK_GENERATOR "ZIP")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Eco — Elm compiler with native AOT runtime (Windows, PE)")
    set(CPACK_PACKAGE_VENDOR "thesett")
    # CPACK_STRIP_FILES is OFF on Windows — lld-link doesn't carry a
    # PE-stripping tool the way ld64/strip do for Mach-O, and the eco-compiler
    # binary's size is dominated by the embedded LLVM/MLIR libraries
    # (uncompressible by strip).
    set(CPACK_STRIP_FILES OFF)
    # Restrict to the BundleWindows component so add_mlir_library and
    # FetchContent's auto-installed install rules don't pollute the ZIP.
    set(CPACK_COMPONENTS_ALL BundleWindows)
    set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
    set(CPACK_ARCHIVE_BUNDLEWINDOWS_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}")

    include(CPack)
endif()

# All Elm-tooling caches (eco-stuff/, elm-stuff/, bin/) now live under
# ${CMAKE_BINARY_DIR}/compiler/build-{xhr,kernel}/ and
# ${CMAKE_BINARY_DIR}/test/<pkg>/, shadowed in via the configure-time scaffolding
# in compiler/CMakeLists.txt and test/CMakeLists.txt. `rm -rf build/` resets
# everything; `ninja clean` removes ninja-tracked outputs but leaves the
# compiler's runtime caches alone — that's fine, the bootstrap chain and the
# Stage 5 stale-.ecot sweep handle staleness themselves.

# ============================================================================
# LSS_022 kernel parametricity license -- rot guard
#
# A `TypeFaithful` row in Compiler/Monomorphize/Solver/KernelSetFacts.elm asserts a
# property of a C++ BODY, and on the strength of it the monomorphizer stops
# poisoning that kernel's arrow positions. Edit the body, and the assertion
# can become false with nothing failing -- the symptom is a wrong fast-dispatch
# stamp, i.e. a miscompile. Elm tests cannot read files, so the guard is a
# build-tree check: sha256 every audited file, AND cross-check that the
# kernels pinned in kernel-license-files.csv are exactly the licensed rows (so
# a new licensed row with no pin fails loudly instead of going unguarded
# forever), and that every row has an audit in kernel-license-audit.csv.
#
# It lives HERE, not in test/CMakeLists.txt where the script sits, because
# test/ is added EXCLUDE_FROM_ALL -- a custom target defined there never joins
# the default graph and would silently never run. At this level `cmake --build
# build` runs it, and therefore so do `check` and `full`. It costs
# milliseconds.
#
# The DEPENDS list is read from the files CSV at configure time, so touching
# an audited kernel body re-runs the check without a reconfigure. Adding a NEW
# licensed row does need a reconfigure to pin its file -- the coverage half of
# the check is what catches that case.
# ============================================================================
set(KERNEL_LICENSE_MANIFEST
        "${CMAKE_SOURCE_DIR}/compiler/src/Compiler/Monomorphize/Solver/kernel-license-files.csv")
set(KERNEL_LICENSE_CHECKER
        "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-license-manifest.sh")
set(KERNEL_LICENSE_DEPS
        "${KERNEL_LICENSE_CHECKER}"
        "${CMAKE_SOURCE_DIR}/compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm"
        "${CMAKE_SOURCE_DIR}/compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv"
        # The intrinsic ANNOTATION table is the same species of claim about C++
        # (plans/kernel-intrinsic-annotations.md) and the checker harvests it
        # alongside the license table, so it is an input here too.
        "${CMAKE_SOURCE_DIR}/compiler/src/Compiler/Type/KernelIntrinsics.elm")
if(EXISTS "${KERNEL_LICENSE_MANIFEST}")
    list(APPEND KERNEL_LICENSE_DEPS "${KERNEL_LICENSE_MANIFEST}")
    file(STRINGS "${KERNEL_LICENSE_MANIFEST}" _license_lines REGEX "^[A-Za-z]+\\.[^,]+,[^,]+,")
    foreach(_line IN LISTS _license_lines)
        # "<kernel>,<repo-relative path>,<sha256>,<audited>"
        string(REGEX REPLACE "^[^,]+,([^,]+),.*$" "\\1" _licensed_file "${_line}")
        # Guard, not decoration: file(STRINGS) splits lines at non-ASCII bytes,
        # so a stray fragment can match a hex-ish pattern and yield a path that
        # does not exist. Depending on it wedges the build graph with "missing
        # and no known rule to make it". A path that genuinely IS missing is
        # caught by the checker itself, with a real message.
        if(EXISTS "${CMAKE_SOURCE_DIR}/${_licensed_file}")
            list(APPEND KERNEL_LICENSE_DEPS "${CMAKE_SOURCE_DIR}/${_licensed_file}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES KERNEL_LICENSE_DEPS)
endif()

add_custom_command(
        OUTPUT "${CMAKE_BINARY_DIR}/kernel-license-manifest.stamp"
        COMMAND sh "${KERNEL_LICENSE_CHECKER}" "${CMAKE_SOURCE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/kernel-license-manifest.stamp"
        DEPENDS ${KERNEL_LICENSE_DEPS}
        COMMENT "Checking LSS_022 kernel license manifest"
        VERBATIM
)
add_custom_target(kernel-license-check ALL
        DEPENDS "${CMAKE_BINARY_DIR}/kernel-license-manifest.stamp")

# ============================================================================
# The tables of what kernels and effect managers read and build
#
# Compiler/IR/Kernel/Visibility.elm says, by hand, which types the C++ depends
# on; the compiler stores every other type in a shorter form where it can. A
# kernel function or a manager that nobody entered there can give a program
# wrong data, so `guida` is not built while one is missing. Two checks: the
# tables against the packages' Elm source and the C++ (with a test of that
# check), and the types with one constructor of modules that import a kernel.
# A few tenths of a second, only when an input changed.
#
# The elm and elm-explorations packages are not in the repository:
# compiler/kernel-inventory.csv lists what they contain. `full` compares it
# with the packages its tests have downloaded.
# ============================================================================
if(TARGET guida)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(KERNEL_VISIBILITY_DEPS
            "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-visibility.py"
            "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-visibility-test.py"
            "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-maybe.py"
            "${CMAKE_SOURCE_DIR}/scripts/check-kernel-opaque.py"
            "${CMAKE_SOURCE_DIR}/compiler/kernel-inventory.csv"
            "${CMAKE_SOURCE_DIR}/compiler/src/Compiler/IR/Kernel/Visibility.elm")
    # CONFIGURE_DEPENDS: a new kernel module or manager must run the check too.
    foreach(_dir eco-kernel system-kernel experimental-kernel eco-test/package)
        file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/${_dir}/src/*.elm")
        list(APPEND KERNEL_VISIBILITY_DEPS ${_files})
    endforeach()
    foreach(_dir elm-kernel/src elm-explorations-kernel/src system-kernel/src eco-kernel/src experimental-kernel/src
                 eco-test/package/cpp runtime/src/platform)
        file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/${_dir}/*.cpp" "${CMAKE_SOURCE_DIR}/${_dir}/*.hpp")
        list(APPEND KERNEL_VISIBILITY_DEPS ${_files})
    endforeach()
    add_custom_command(
            OUTPUT "${CMAKE_BINARY_DIR}/kernel-visibility.stamp"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-visibility.py" "${CMAKE_SOURCE_DIR}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-visibility-test.py" "${CMAKE_SOURCE_DIR}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-maybe.py" --self-test
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-maybe.py" "${CMAKE_SOURCE_DIR}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-kernel-opaque.py"
            COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/kernel-visibility.stamp"
            DEPENDS ${KERNEL_VISIBILITY_DEPS}
            COMMENT "Checking the entries of kernels and effect managers in Visibility.elm, and the Maybes that kernels build"
            VERBATIM
    )
    add_custom_target(kernel-visibility-check ALL
            DEPENDS "${CMAKE_BINARY_DIR}/kernel-visibility.stamp")
    add_dependencies(guida kernel-visibility-check)
endif()

# ============================================================================
# The TLA+ model canary, see test/tla/README.md "The canary"
# (plans/threaded-gc-tla-verification.md section 7).
#
# The TLA+ models under test/tla/ and the weak-memory drivers under test/genmc/
# each describe some GC concurrency code. test/tla/manifest.txt pins that code
# (whole files, TLA-REGION marked regions, per-file censuses of every atomic and
# lock line, and the footprint rows' re-derivation greps). When pinned code
# changes, the canary reports it (a WARNING by default; with ECO_TLA_CANARY_STRICT=ON
# the build fails) until every model the pin names has an AUDIT.md verdict for
# the new code. Like kernel-license-check it lives HERE, in ALL,
# because test/ is EXCLUDE_FROM_ALL. It needs only sh, awk and sha256sum, and
# costs about a second, only when an input changed.
#
# DEPENDS covers every allocator source (the census coverage check must see a
# new atomic in ANY of them), every file the manifest pins, and the registries.
# A new TLA-REGION marker outside those files needs a reconfigure; the marker
# coverage check catches the case where that was forgotten.
#
# ECO_TLA_CANARY_STRICT (default OFF while the TLA+ work is young): OFF prints
# the report and a WARNING banner but lets the build continue; ON fails it.
# ============================================================================
option(ECO_TLA_CANARY_STRICT "Fail the build when the TLA+ model canary (see test/tla/README.md) fails; OFF only warns" OFF)
set(TLA_CANARY_MANIFEST "${CMAKE_SOURCE_DIR}/test/tla/manifest.txt")
set(TLA_CANARY_CHECKER "${CMAKE_SOURCE_DIR}/test/scripts/check-tla-manifest.sh")
if(EXISTS "${TLA_CANARY_MANIFEST}")
    # CONFIGURE_DEPENDS: adding or deleting an allocator file re-globs, so a deleted header never
    # stays a dependency of tla-canary.stamp with "no known rule to make it".
    file(GLOB _tla_canary_alloc CONFIGURE_DEPENDS
            "${CMAKE_SOURCE_DIR}/runtime/src/allocator/*.cpp"
            "${CMAKE_SOURCE_DIR}/runtime/src/allocator/*.hpp"
            "${CMAKE_SOURCE_DIR}/runtime/src/allocator/*.h")
    file(GLOB _tla_canary_maps CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/test/tla/*/MAPPING.md")
    set(TLA_CANARY_DEPS
            "${TLA_CANARY_CHECKER}"
            "${TLA_CANARY_MANIFEST}"
            "${CMAKE_SOURCE_DIR}/test/tla/footprint-greps.txt"
            "${CMAKE_SOURCE_DIR}/test/tla/models.txt"
            ${_tla_canary_alloc}
            ${_tla_canary_maps})
    if(EXISTS "${CMAKE_SOURCE_DIR}/test/genmc/drivers.txt")
        list(APPEND TLA_CANARY_DEPS "${CMAKE_SOURCE_DIR}/test/genmc/drivers.txt")
    endif()
    file(STRINGS "${TLA_CANARY_MANIFEST}" _tla_canary_lines
            REGEX "^(file|region|census) +[0-9a-f-]+ +[^ ]+ ")
    foreach(_line IN LISTS _tla_canary_lines)
        # "<kind>  <sha256>  <repo-relative path>  <id>  <models>"
        string(REGEX REPLACE "^[a-z]+ +[0-9a-f-]+ +([^ ]+) .*$" "\\1" _tla_pinned "${_line}")
        # Only existing files: a missing one is reported by the checker itself.
        if(EXISTS "${CMAKE_SOURCE_DIR}/${_tla_pinned}")
            list(APPEND TLA_CANARY_DEPS "${CMAKE_SOURCE_DIR}/${_tla_pinned}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES TLA_CANARY_DEPS)
    if(ECO_TLA_CANARY_STRICT)
        add_custom_command(
                OUTPUT "${CMAKE_BINARY_DIR}/tla-canary.stamp"
                COMMAND sh "${TLA_CANARY_CHECKER}" "${CMAKE_SOURCE_DIR}"
                COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/tla-canary.stamp"
                DEPENDS ${TLA_CANARY_DEPS}
                COMMENT "Checking the TLA+ model canary (test/tla/manifest.txt; see test/tla/README.md)"
                VERBATIM
        )
    else()
        # Warn mode: a failure prints the report and a banner but does not fail
        # the build. The stamp is touched only on a clean check, so a failing
        # canary re-runs (and warns again) on every build until it is resolved.
        add_custom_command(
                OUTPUT "${CMAKE_BINARY_DIR}/tla-canary.stamp"
                COMMAND sh -c "if sh \"$0\" \"$1\"; then touch \"$2\"; else printf '\\n%s\\n%s\\n%s\\n\\n' '********************************************************************************' 'WARNING: TLA+ model canary FAILED (see test/tla/README.md). Build continues: warn mode.' '         Configure with -DECO_TLA_CANARY_STRICT=ON to make this an error.' >&2; fi"
                        "${TLA_CANARY_CHECKER}" "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/tla-canary.stamp"
                DEPENDS ${TLA_CANARY_DEPS}
                COMMENT "Checking the TLA+ model canary (test/tla/manifest.txt; see test/tla/README.md; warn mode)"
                VERBATIM
        )
    endif()
    add_custom_target(tla-canary ALL
            DEPENDS "${CMAKE_BINARY_DIR}/tla-canary.stamp")
endif()

# TLA+ models of the threaded GC's concurrent protocols (test/tla/README.md,
# plans/threaded-gc-tla-verification.md §6): the tla-check and tla-check-deep
# targets. Not in ALL; they need Java and tla2tools.jar when they run.
option(ECO_TLA "Define the TLA+ model-checking targets tla-check / tla-check-deep" ON)
if(ECO_TLA)
    add_subdirectory(test/tla)
endif()

# Usage: cmake --build build --target rebuild
add_custom_target(rebuild
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target clean
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
    COMMENT "Clean, rebuild all targets"
    USES_TERMINAL
)

# The native backend's gates and convenience targets (register-guards, check, run-tests, stress,
# full); the JVM backend's (eco-jvm, check-jvm, full-jvm) follow them, and bootstrap-jvm is in
# compiler/cmake/JvmBootstrap.cmake.
if(ECO_NATIVE_BACKEND)

# Register guards (plans/threaded-gc-register-repros-impl.md Step 27): the unit xfail
# guards (`test --filter "xfail CR-"`) and the fork-harness arms
# (test/gc-heap-tsan/fork_arms.txt, run_fork_arms.py: separate g++ sub-builds in
# ${CMAKE_BINARY_DIR}/fork-det). OPT-IN: out of ALL, check and full (Gate A); the
# guards fork, abort by design and run for minutes. ECO_TEST_XFAIL=strict makes every
# reproduced xfail row fail (unit guards, the validate-only CR-028, the fork and trace arms and
# the TSan race arms): the whole list of open register defects, red until each is fixed.
#   cmake --build build --target register-guards          (quick tier)
#   cmake --build build --target register-guards-stress   (stress tier, never gating)
# CR-028's guard needs ECO_HEAP_VALIDATE (its V11 walk is compiled out otherwise), so the
# target also builds the unit test binary in a validate tree: ECO_REGISTER_VALIDATE_DIR
# (default build-validate beside this tree's source), configured here if it has no cache.
set(ECO_REGISTER_VALIDATE_DIR "${CMAKE_SOURCE_DIR}/build-validate" CACHE PATH
    "Build tree with ECO_HEAP_VALIDATE=ON used by register-guards for the validate-only guards")
# No `test` target in ECO_GLIBC_OUTPUT_RUNTIME or ECO_FRONTEND_ONLY trees (the static bundle's
# runtime stage, the *-frontend presets), so no register-guards there either.
if(TARGET test)
add_custom_target(register-guards
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/run_register_guards.sh
            $<TARGET_FILE:test> ${ECO_REGISTER_VALIDATE_DIR} ${CMAKE_SOURCE_DIR} ${CMAKE_COMMAND}
            ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER} ${CMAKE_BINARY_DIR}/fork-det
    DEPENDS test
    COMMENT "Register guards: unit xfail CR- guards, CR-028 in the validate tree, harness arms (fork, trace, TSan)"
    USES_TERMINAL VERBATIM)
endif()
add_custom_target(register-guards-stress
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/gc-heap-tsan/run_fork_arms.py --tier stress
            --build-dir=${CMAKE_BINARY_DIR}/fork-det
    COMMENT "Register guards, stress tier (fork-harness storms; report only)"
    USES_TERMINAL VERBATIM)

# Every ECO_* variable lowering names is keyed, bypasses, or is audited run-only for the eco-run
# object cache, and the cache's unit and digest tests pass (plans/eco-run-jit-13-warm-start-cache.md,
# JITC_001..003).
set(_eco_run_cache_checks)
if(NOT WIN32 AND TARGET EcoRunDriver AND TARGET eco-run-cache-test)
    set(_eco_run_cache_checks
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-run-cache-env.py
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-run-cache-env-test.sh ${CMAKE_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-unit-digest-test
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-cache-test)
endif()
# Usage: cmake --build build --target check
# Usage with filter: TEST_FILTER=elm cmake --build build --target check
#
# Gate A in guides/bootstrap.md: build the default ALL graph (which
# includes Stage 1 / guida) and run the JIT E2E suite. The JIT runner
# compiles each Elm test through Stage 1's `compiler/bin/index.js`
# (guida.js, built by stock elm with eco's JS kernels linked in), so only
# Stage 1 is needed — no Stage 2+ build.
add_custom_target(check
    # No GC root push may grow with the input
    # (plans/kernel-root-stack-bounded-rooting.md step 9).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-root-bounded.py ${CMAKE_SOURCE_DIR}
    # Large bodies only through the accessors, never resolved (plans/large-object-space.md D4).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-large-body-access.sh ${CMAKE_SOURCE_DIR}
    # Reserved ctor tags in Compiler.IR.Runtime.CtorTag must equal the runtime's (SD-18).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-ctor-tags.sh ${CMAKE_SOURCE_DIR}
    # Every GC external root scanner is registered with a name.
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-scanner-names.py ${CMAKE_SOURCE_DIR}
    # Every alias of a kernel declares one arity, and Abi.debugArity agrees with elm/core (MONO_037).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-alias-arity.py ${CMAKE_SOURCE_DIR}
    # Kernel source rules (plans/kernel-lib-bug-fixes.md): every eco-kernel export under ECO_KERNEL_GUARD,
    # no throwing std::filesystem overloads, no C bool at the kernel ABI (REP_ABI_001), no dead null test
    # after Allocator::resolve, the ECO_KLOG copies agree, no weak RNG in WebSocket, no strerror on the
    # HTTP server worker.
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-kernel-guard.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-filesystem-nothrow.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-abi-bool.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-resolve-null-guards.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-klog-copies.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-ws-rng.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-httpserver-strerror.sh ${CMAKE_SOURCE_DIR}
    # No two sibling folders of the compiler source depend on each other, under either reading
    # (plans/compiler-source-tree-reorganization.md, rule 4).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/compiler/scripts/check-folder-cycles.py ${CMAKE_SOURCE_DIR}/compiler/src
    COMMAND python3 ${CMAKE_SOURCE_DIR}/compiler/scripts/check-folder-cycles.py ${CMAKE_SOURCE_DIR}/compiler/src --merge
    # Every config field code generation reads has a Config.hash token, or the fragment cache's
    # stamp would not tell its values apart (plans/incremental-front-end-04-mlir-fragment-cache.md C3).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-config-hash-coverage.py ${CMAKE_SOURCE_DIR}
    # Every E2E program has a row in the JVM manifest, or the JVM suites would never run it.
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/jvm/jvm_corpus.py check-manifest
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
    ${_eco_run_cache_checks}
    # The static_assert translation units (test/static-asserts), compiled with the build tree's flags, and
    # the kernel archives' exported C names (REP_ABI_001), so after the build.
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/run-static-asserts.sh ${CMAKE_BINARY_DIR}
    COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD_DIR=${CMAKE_BINARY_DIR}
        sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-c-symbols.sh ${CMAKE_SOURCE_DIR}
    # The program archives' thread_locals fit the static TLS a dlopened program gets (Node addon, .so).
    COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD_DIR=${CMAKE_BINARY_DIR}
        sh ${CMAKE_SOURCE_DIR}/test/scripts/check-static-tls.sh ${CMAKE_SOURCE_DIR}
    # The generated JS kernel override module matches compiler/kernel-overrides (plans/js-kernel-overrides.md).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-overrides.sh ${CMAKE_SOURCE_DIR} ${NODE_EXECUTABLE}
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target test
    # The JIT hosts' symbols and the libcall probe's coverage (plans/eco-run-jit-03-symbol-table.md).
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target check-jit-symbols
    COMMAND sh -c "${CMAKE_BINARY_DIR}/test/test $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
    COMMENT "Gate A (incremental): build default ALL + Stage 1, run JIT E2E"
    USES_TERMINAL
)
if(TARGET check-private-unwind)
    add_dependencies(check check-private-unwind)
endif()
if(TARGET check-public-unwind)
    add_dependencies(check check-public-unwind)   # HEAP_105
endif()

# Usage: cmake --build build --target run-tests
# Usage with filter: TEST_FILTER=elm cmake --build build --target run-tests
add_custom_target(run-tests
    COMMAND sh -c "${CMAKE_BINARY_DIR}/test/test $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
    COMMENT "Run tests (no build)"
    USES_TERMINAL
)

# Usage: cmake --build build --target stress
# Usage with filter: TEST_FILTER=reverse cmake --build build --target stress
# Runs the separate stress-test binary (longer/larger Elm programs).
add_custom_target(stress
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target stress-test
    COMMAND sh -c "${CMAKE_BINARY_DIR}/test/stress-test $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
    COMMENT "Build and run Elm stress tests"
    USES_TERMINAL
)

# Usage: cmake --build build --target full
# Usage with filter: TEST_FILTER=elm cmake --build build --target full
#
# Gate A in guides/bootstrap.md (from-clean): clean, rebuild the default
# ALL graph (which includes Stage 1 / guida), then run the JIT E2E suite.
# The JIT runner compiles each Elm test through Stage 1's
# `compiler/bin/index.js` (guida.js, built by stock elm with eco's JS
# kernels linked in), so only Stage 1 is needed — no Stage 2+ build.
# run-js-e2e (compiler/CMakeLists.txt) exists on POSIX hosts only.
# run-node-addon-tests: builds test/elm/src/PortEchoTest.elm as a `.node` addon and runs the Node hosts
# against it (test/embed/run-node-addon-tests.sh): the port round trip, app.stop()'s Promise, and no
# keepalive leaked after a stop, a send after stop or a failed start; and the C++ embedding example
# (examples/cpp-ports). Linux only (`.node` addons are
# glibc-ABI). `full` runs it after the JS suite.
set(_full_node_addon)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET eco-boot-native AND TARGET EcoNodeGlue)
    add_custom_target(run-node-addon-tests
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/embed/run-node-addon-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${NODE_EXECUTABLE}
        DEPENDS eco-boot-native EcoNodeGlue guida
        COMMENT "Running the Node addon (.node) host tests"
        USES_TERMINAL
    )
    set(_full_node_addon COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-node-addon-tests)
endif()
# run-driver-cli-tests: command-line checks of eco-boot-native (test/scripts/check-driver-cli.sh),
# including expected-fail checks for open cpp-review-bugs.md defects. `full` runs it last.
set(_full_driver_cli)
if(NOT WIN32 AND TARGET eco-boot-native)
    add_custom_target(run-driver-cli-tests
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-driver-cli.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR}
        DEPENDS eco-boot-native
        COMMENT "Running the eco-boot-native command-line checks"
        USES_TERMINAL
    )
    set(_full_driver_cli COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-driver-cli-tests)
endif()
# run-eco-run-tests: the eco-run host's own checks (test/eco-run/run-eco-run-tests.sh,
# plans/eco-run-jit-07-host-binary.md). `full` runs it after the driver CLI checks.
set(_full_eco_run)
# The gate of the relations between modules (test/scripts/check-relations.py; plans/spooky-relation-cures.md): each program of
# test/relations edited with a warm unit cache; no unit may be generated again that the edit has nothing to do with. The cases
# about the back end compare the keys of the objects that eco-run makes. About half a minute; local only. Needs RELATIONS_ECO (a
# native eco).
if(NOT WIN32 AND TARGET eco-run)
    add_custom_target(relations
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-relations.py --eco $$RELATIONS_ECO
            --eco-run $<TARGET_FILE:eco-run> --out ${CMAKE_BINARY_DIR}/test/relations
        DEPENDS eco-run
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Running the relations gate (an edit must not reach unrelated modules)"
    )
endif()
# The late passes read other specializations only through tables that tell "not loaded" from "absent" (test/scripts/
# check-whole-program-reads.py; plans/per-module-work-skipping.md, stage 5; invariant MONO_056). Reads the compiler's source only; a second.
if(NOT WIN32)
    add_custom_target(whole-program-reads
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-whole-program-reads.py ${CMAKE_SOURCE_DIR} --self-test
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking that late passes read other specializations through the tables of Reads only"
    )
endif()
# One symbol, one code (test/scripts/check-same-symbol.py): a fixed set of test programs is compiled, and a function that several of
# them have must name the same symbols in all. Less than a minute; local only. Needs RELATIONS_ECO, as above, and an ECO_HOME with
# the packages of the test programs.
if(NOT WIN32)
    add_custom_target(same-symbol
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-same-symbol.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/same-symbol
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking that a symbol stands for one code in every program"
    )
endif()
# Builds that end early because nothing has changed (test/scripts/check-end-early.py; plans/per-module-work-skipping.md, stage 2):
# small programs edited, damaged and built again on the caches of the build before; the output or the error must be that of a clean
# build. About a minute; local only. END_EARLY_ARGS passes options on. Needs RELATIONS_ECO, as above.
if(NOT WIN32)
    add_custom_target(end-early
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-end-early.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/end-early $$END_EARLY_ARGS
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking builds that end early against clean builds"
    )
endif()
# The facts that a build leaves for the next one (test/scripts/check-facts-files.py; plans/per-module-work-skipping.md, stage 5): their
# files damaged, gone, or written by two builds at once. Under a minute; local only. Needs RELATIONS_ECO, as above.
if(NOT WIN32)
    add_custom_target(facts-files
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-facts-files.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/facts-files
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking the files of the facts for the next build"
    )
endif()
# The files that a build keeps of each module (test/scripts/check-module-files.py; invariant BUILD_006): those of another source,
# damaged, or gone beside a d.dat that describes others, as builds at the same time and killed builds leave them; the output must be
# that of a clean build, for MLIR and for JavaScript. A few minutes; local only. Needs RELATIONS_ECO, as above.
if(NOT WIN32)
    add_custom_target(module-files
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-module-files.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/module-files
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking builds on module files that d.dat does not describe"
    )
endif()
# Incremental builds of small programs (plans/per-module-work-skipping.md, stage 1). incremental-small: each program of
# test/incremental/small and test/relations edited and built on the caches of the build before, in several orders; the output
# must be that of a clean build (test/scripts/check-small-edits.py). INCREMENTAL_SMALL_ARGS passes options on. incremental-fuzz:
# the same for random programs and random chains of edits (test/scripts/fuzz-small-edits.py), with the options in FUZZ_ARGS. A few
# minutes at most; local only. Both need RELATIONS_ECO, as above.
if(NOT WIN32)
    add_custom_target(incremental-small
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-small-edits.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/incremental-small $$INCREMENTAL_SMALL_ARGS
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking incremental builds of small programs against clean builds"
    )
    add_custom_target(incremental-fuzz
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/fuzz-small-edits.py --eco $$RELATIONS_ECO
            --out ${CMAKE_BINARY_DIR}/test/incremental-fuzz $$FUZZ_ARGS
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking incremental builds of random programs against clean builds"
    )
endif()
# Programs of the end-to-end tests edited and built on the caches of the build before (test/scripts/check-edited-programs.py;
# plans/per-module-work-skipping.md, stage 6): 40 programs of test/elm/src with one small edit each. Every warm output must be that
# of a clean build, the warm builds must leave work out, and the edited program must run as its clean build does and as stock Elm on
# Node says. A few minutes; local only. EDITED_PROGRAMS_ARGS passes options on. Needs RELATIONS_ECO, as above.
if(NOT WIN32 AND TARGET eco-run)
    add_custom_target(edited-programs
        COMMAND ${CMAKE_SOURCE_DIR}/test/scripts/check-edited-programs.py --eco $$RELATIONS_ECO
            --eco-run $<TARGET_FILE:eco-run> --out ${CMAKE_BINARY_DIR}/test/edited-programs $$EDITED_PROGRAMS_ARGS
        DEPENDS eco-run
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        USES_TERMINAL
        COMMENT "Checking edited end-to-end programs built on the caches of the build before"
    )
endif()

if(NOT WIN32 AND TARGET eco-run AND TARGET eco-boot-native)
    if(ECO_GC_STATS)
        set(_eco_run_stats 1)
    else()
        set(_eco_run_stats 0)
    endif()
    # ECO_RUN_TIERTEST: the test host of tiering (eco-run-tiertest, EcoRun.cmake), for the cases
    # that need its sync mode, its latch and its exit checker.
    add_custom_target(run-eco-run-tests
        COMMAND ${CMAKE_COMMAND} -E env ECO_RUN_TIERTEST=$<TARGET_FILE:eco-run-tiertest>
            sh ${CMAKE_SOURCE_DIR}/test/eco-run/run-eco-run-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run>
            $<TARGET_FILE:eco-boot-native> ${NODE_EXECUTABLE} ${_eco_run_stats}
            $<TARGET_FILE:eco-run-cache-tool>
        DEPENDS eco-run eco-run-tiertest eco-boot-native ecoc guida eco-run-cache-tool
        COMMENT "Running the eco-run host tests"
        USES_TERMINAL
    )

    # The forced tiering legs (plans/eco-run-tiering-06-tier-scheduler.md, 06.5, HEAP_106): the
    # same script with eco-run-tiertest at -O0 and every eligible unit forced hot.
    # run-eco-run-tests-tier is sync mode (each unit is at tier 1 before its first call returns,
    # and a program whose tier-1 code did not run fails); run-eco-run-tests-tier-drain lets the
    # tier threads work beside the program and waits for them before the exit. Not in ALL, `check`
    # or `full`.
    add_custom_target(run-eco-run-tests-tier
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/eco-run/run-eco-run-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run-tiertest>
            $<TARGET_FILE:eco-boot-native> ${NODE_EXECUTABLE} ${_eco_run_stats}
            $<TARGET_FILE:eco-run-cache-tool> tier
        DEPENDS eco-run-tiertest eco-boot-native ecoc guida eco-run-cache-tool
        COMMENT "Running the eco-run host tests with every unit forced to tier 1 (sync)"
        USES_TERMINAL
    )
    add_custom_target(run-eco-run-tests-tier-drain
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/eco-run/run-eco-run-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run-tiertest>
            $<TARGET_FILE:eco-boot-native> ${NODE_EXECUTABLE} ${_eco_run_stats}
            $<TARGET_FILE:eco-run-cache-tool> tier drain
        DEPENDS eco-run-tiertest eco-boot-native ecoc guida eco-run-cache-tool
        COMMENT "Running the eco-run host tests with every unit forced hot and the exit drained"
        USES_TERMINAL
    )
    set(_full_eco_run COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-tests)

    # run-eco-run-tests-tiered: the same script with every eco-run tiering (ECO_RUN_TIER=on) under
    # the default detector, which counts entries and loop iterations in tier-0 code (count-loops,
    # CGEN_108, user ruling U6 of plans/eco-run-tiering.md): each case must pass as it does
    # without. ECO_RUN_TIERTEST enables the test host's cases, the sampler's among them. Not in
    # ALL, `check` or `full`. (Until 2026-12-19 this was run-eco-run-tests-sampling, when the
    # sampler was the default detector.)
    add_custom_target(run-eco-run-tests-tiered
        COMMAND ${CMAKE_COMMAND} -E env ECO_RUN_TESTS_TIER=on
            ECO_RUN_TIERTEST=$<TARGET_FILE:eco-run-tiertest>
            sh ${CMAKE_SOURCE_DIR}/test/eco-run/run-eco-run-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run>
            $<TARGET_FILE:eco-boot-native> ${NODE_EXECUTABLE} ${_eco_run_stats}
            $<TARGET_FILE:eco-run-cache-tool>
        DEPENDS eco-run eco-run-tiertest eco-boot-native ecoc guida eco-run-cache-tool
        COMMENT "Running the eco-run host tests with tiering on (count-loops)"
        USES_TERMINAL
    )

    # run-signal-storm: the I/O families of the JIT E2E suite and run-eco-run-tests with the program
    # thread signalled 10,000 times a second (SYS_013, test/scripts/run-signal-storm.sh). Needs a
    # build with test hooks. Not in ALL, `check` or `full`; its report is in test/signal-storm/.
    add_custom_target(run-signal-storm
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/run-signal-storm.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${CMAKE_BINARY_DIR}/test/signal-storm
        DEPENDS test eco-run eco-boot-native ecoc guida eco-run-cache-tool
        COMMENT "Running the signal storm leg"
        USES_TERMINAL
    )
endif()
# The eco-run gate (plans/eco-run-jit-10-parity-gate.md): the quick leg in `full` (Stage 1 MLIR of
# the JIT suite, a checked-in list), and Gate B2 (the whole AOT corpus under eco-run, Stage 3).
# eco-run is judged by each test's own checks, never against the native executable (the user's
# ruling of 2026-12-22 removed the parity engine).
#
#     cmake --build build --target run-jit-run-e2e-quick   # in `full`, after `test`
#     cmake --build build --target run-jit-run-e2e         # Gate B2, beside run-aot-e2e
#     cmake --build build --target run-jit-run-e2e-gc      # Gate B2 under a 256 KiB nursery
#     cmake --build build --target run-eco-run-process-tests run-eco-run-controls run-eco-run-census
#     TEST_FILTER=eco-system/ cmake --build build --target run-jit-run-e2e
#
# Mode legs forward flags and variables (Design 2a, 9a): ECO_RUN_EXTRA_FLAGS=--eager
# ECO_RUN_E2E_TAG=eager; ECO_JIT_UNIT_MAX_OPS=0 ECO_GC_WALK_CHECK=1 ECO_RUN_E2E_TAG=units0;
# ECO_RUN_EXTRA_FLAGS=--speculate=off ECO_RUN_E2E_TAG=spec-off; ECO_RUN_EXTRA_FLAGS="--speculate=plan
# --jit-threads=$(nproc)" ECO_JIT_UNIT_MAX_OPS=0 ECO_RUN_E2E_TAG=spec-plan. ECO_E2E_DEV_MODE=1 runs
# a target in dev mode; ECO_RUN=<path> replaces the eco-run binary. With TEST_FILTER set a target
# runs the matching tests only and skips quick-check, the census, the process script and the
# controls.
set(_full_eco_run_quick)
if(NOT WIN32 AND TARGET eco-run AND TARGET aot-e2e-runner AND TARGET eco-boot-native)
    set(_er_runner $<TARGET_FILE:aot-e2e-runner>)
    set(_er_bin $<TARGET_FILE:eco-run>)
    set(_er_filter "$\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}")
    # Strings, not lists: they are spliced into `sh -c "..."`, where a list's `;` would split the
    # shell command.
    set(_er_quick_args "--engine=eco-run --mlir-from=jit --eco-run=${_er_bin} --list-file=${CMAKE_SOURCE_DIR}/test/eco-run-quick.txt")
    set(_er_process "sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-process.sh ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${_er_bin} ${NODE_EXECUTABLE}")
    add_custom_target(run-eco-run-process-tests
        COMMAND sh -c "${_er_process}"
        DEPENDS eco-run eco-boot-native guida
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL
        COMMENT "eco-run process behaviour (stdin, streams, signals, closed pipe)")
    add_custom_target(run-jit-run-e2e-quick
        COMMAND ${_er_runner} --self-test
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/eco-run-kernel-families.py
            quick-check ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR}
        COMMAND sh -c "${_er_runner} ${_er_quick_args} ${_er_filter}"
        COMMAND sh -c "[ -n \"$$TEST_FILTER\" ] || ${_er_process}"
        COMMAND sh -c "[ -n \"$$TEST_FILTER\" ] || sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-controls.sh ${_er_runner} ${_er_bin} ${CMAKE_SOURCE_DIR} -- --engine=eco-run --mlir-from=jit"
        DEPENDS aot-e2e-runner eco-run eco-boot-native guida
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL
        COMMENT "Gate A: eco-run quick leg (test/eco-run-quick.txt, JIT-suite MLIR)")
    add_custom_target(run-jit-run-e2e
        COMMAND ${_er_runner} --self-test
        COMMAND sh -c "${_er_runner} --engine=eco-run --eco-run=${_er_bin} ${_er_filter}"
        COMMAND sh -c "[ -n \"$$TEST_FILTER\" ] || python3 ${CMAKE_SOURCE_DIR}/test/scripts/eco-run-kernel-families.py census ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${CMAKE_BINARY_DIR}/test/eco-run-e2e/results-last.tsv"
        COMMAND sh -c "[ -n \"$$TEST_FILTER\" ] || ${_er_process}"
        COMMAND sh -c "[ -n \"$$TEST_FILTER\" ] || sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-controls.sh ${_er_runner} ${_er_bin} ${CMAKE_SOURCE_DIR} --spec-cases -- --engine=eco-run"
        DEPENDS aot-e2e-runner eco-run eco-boot-2
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL
        COMMENT "Gate B2: AOT E2E corpus through eco-run, judged by each test's checks")
    add_custom_target(run-jit-run-e2e-gc
        COMMAND ${CMAKE_COMMAND} -E env
            ECO_HEAP_CONFIG=${CMAKE_SOURCE_DIR}/test/support/heap-tiny-nursery.json
            ECO_RUN_E2E_TIMEOUT_SECONDS=900
            sh -c "${_er_runner} --engine=eco-run --tag=gc --eco-run=${_er_bin} ${_er_filter}"
        DEPENDS aot-e2e-runner eco-run eco-boot-2
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL
        COMMENT "Gate B2 under a tiny nursery")
    # run-jit-run-e2e-tier: the tier legs of Gate B2 over the whole corpus (JIT_E2E_001;
    # plans/eco-run-tiering-10-switch-on.md): tier-all, tier-half, tier-drain, tier-default,
    # tier-gc, tier-gc-caf0 and tier-rtdyld, each its own runner invocation with its own --tag
    # (test/scripts/run-eco-run-tier-legs.sh). Not in ALL, `check` or `full`: a whole-corpus
    # leg takes several minutes. The quick form (eco-run alone on test/eco-run-quick.txt
    # with the JIT suite's MLIR) is the script with `quick` after its four paths.
    if(TARGET eco-run-tiertest)
        add_custom_target(run-jit-run-e2e-tier
            COMMAND ${_er_runner} --self-test
            COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/run-eco-run-tier-legs.sh
                ${_er_runner} ${_er_bin} $<TARGET_FILE:eco-run-tiertest> ${CMAKE_SOURCE_DIR}
            DEPENDS aot-e2e-runner eco-run eco-run-tiertest eco-boot-2
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL
            COMMENT "eco-run with tiering: forced sync, half, drain, the default, tiny nursery, RuntimeDyld")
    endif()
    add_custom_target(run-eco-run-controls
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-controls.sh
            ${_er_runner} ${_er_bin} ${CMAKE_SOURCE_DIR} --spec-cases
            -- --engine=eco-run --mlir-from=jit
        DEPENDS aot-e2e-runner eco-run
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL)
    add_custom_target(run-eco-run-census
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/eco-run-kernel-families.py census
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} ${CMAKE_BINARY_DIR}/test/eco-run-e2e/results-last.tsv
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL)
    set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES
        "${CMAKE_BINARY_DIR}/test/eco-run-quick"
        "${CMAKE_BINARY_DIR}/test/eco-run-process"
        "${CMAKE_BINARY_DIR}/test/eco-run-probes")
    set(_full_eco_run_quick COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
        --target run-jit-run-e2e-quick)
endif()
# run-eco-run-front-tests: `eco run` through Stage 1 up to the hand-over, which the JS stub
# refuses, then the written MLIR through eco-run itself (plans/eco-run-jit-09-cli.md).
set(_full_eco_run_front)
if(NOT WIN32 AND TARGET guida)
    if(TARGET eco-run)
        set(_eco_run_front_bin "ECO_RUN_BIN=$<TARGET_FILE:eco-run>")
        set(_eco_run_front_deps guida eco-run)
    else()
        set(_eco_run_front_bin "ECO_RUN_BIN=")
        set(_eco_run_front_deps guida)
    endif()
    add_custom_target(run-eco-run-front-tests
        COMMAND ${CMAKE_COMMAND} -E env
            GUIDA_JS_PATH=${CMAKE_BINARY_DIR}/compiler/build-xhr/bin/guida.js
            ECO_BUILD_DIR=${CMAKE_BINARY_DIR} ${_eco_run_front_bin}
            ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/test/scripts/eco-run-front.test.js
        DEPENDS ${_eco_run_front_deps}
        COMMENT "Running the eco run front-end tests (Stage 1 + eco-run)"
        USES_TERMINAL)
    set(_full_eco_run_front COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-front-tests)
endif()
set(_full_js_e2e)
set(_full_casemap_check)
if(NOT WIN32)
    set(_full_js_e2e COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-js-e2e
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-js-kernel-override-tests
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-compiler-io-tests
        ${_full_eco_run_front})
    # The case tables must be what the vendored UCD generates, and node's Unicode version must be
    # theirs (plans/char-simple-case-mapping.md).
    set(_full_casemap_check COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-casemap-tables.sh
        ${CMAKE_SOURCE_DIR} ${NODE_EXECUTABLE})
endif()
# elm-kernel's time-code unit tests (test/elm-kernel-time/TimeKernelTest.cpp), next to
# eco-system-core-test.
set(_full_time_test_target)
set(_full_time_test)
if(TARGET elm-kernel-time-test)
    set(_full_time_test_target elm-kernel-time-test)
    set(_full_time_test COMMAND ${CMAKE_BINARY_DIR}/elm-kernel/elm-kernel-time-test)
endif()
# The JVM backend's gates (plans/jvm-phase2-08-driver.md item 7): the full E2E tier on the JVM
# (jvm-e2e-full, test/CMakeLists.txt) and `eco make --output=x.jar` (run-jar-output-tests,
# compiler/CMakeLists.txt). Prepared but off until the JVM E2E tier is green
# (plans/jvm-phase2-06-e2e-full.md); enable with -DECO_FULL_JVM=ON, or by changing the default below.
# They need the pinned JDK (fetched on first use) and eco-jvmc.
option(ECO_FULL_JVM "full also runs the JVM E2E tier and the .jar driver tests" OFF)
set(_full_jvm)
if(ECO_FULL_JVM AND TARGET jvm-e2e-full AND TARGET run-jar-output-tests)
    set(_full_jvm
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-jar-output-tests
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target jvm-e2e-full)
endif()
# The eco-test compatibility corpus on native and node workers (eco-test/tests/compat/compare.py,
# plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md). `full` runs it with
# eco-test/tests/supervisor/stage1-eco.sh as the compiler (Stage 1 plus eco-boot-native), not the native `eco`,
# whose build is the whole bootstrap; the eco-test-compat targets run it with the native `eco`.
set(_full_eco_test_compat)
# Stage 1 has no bundled packages beside it, and the corpus's `tensor` entry depends on eco/system and
# eco/experimental: name their sources (eco-test itself supplies eco/test).
set(ECO_TEST_STAGE1_PACKAGES
    --local-package eco/system=${CMAKE_SOURCE_DIR}/system-kernel
    --local-package eco/experimental=${CMAKE_SOURCE_DIR}/experimental-kernel)
if(NOT WIN32 AND TARGET eco-test AND TARGET eco-boot-native)
    set(_full_eco_test_compat
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target eco-test
        COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD=${CMAKE_BINARY_DIR}
            python3 ${CMAKE_SOURCE_DIR}/eco-test/tests/compat/compare.py --target native
            --compiler ${CMAKE_SOURCE_DIR}/eco-test/tests/supervisor/stage1-eco.sh ${ECO_TEST_STAGE1_PACKAGES} ${ECO_TEST_COMPAT_ARGS}
        COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD=${CMAKE_BINARY_DIR}
            python3 ${CMAKE_SOURCE_DIR}/eco-test/tests/compat/compare.py --target js
            --compiler ${CMAKE_SOURCE_DIR}/eco-test/tests/supervisor/stage1-eco.sh ${ECO_TEST_STAGE1_PACKAGES} ${ECO_TEST_COMPAT_ARGS})
endif()
# The MAX smoke test (runtime/src/max, test/max), when ECO_MAX turned MAX on.
set(_full_max_smoke)
if(TARGET run-max-smoke)
    set(_full_max_smoke COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-max-smoke)
endif()
add_custom_target(full
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-root-bounded.py ${CMAKE_SOURCE_DIR}
    # Large bodies only through the accessors, never resolved (plans/large-object-space.md D4).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-large-body-access.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-homes.sh ${CMAKE_SOURCE_DIR}
    # Reserved ctor tags in Compiler.IR.Runtime.CtorTag must equal the runtime's (SD-18).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-ctor-tags.sh ${CMAKE_SOURCE_DIR}
    # Every GC external root scanner is registered with a name.
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-scanner-names.py ${CMAKE_SOURCE_DIR}
    # Every alias of a kernel declares one arity, and Abi.debugArity agrees with elm/core (MONO_037).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-alias-arity.py ${CMAKE_SOURCE_DIR}
    # Kernel source rules (plans/kernel-lib-bug-fixes.md): every eco-kernel export under ECO_KERNEL_GUARD,
    # no throwing std::filesystem overloads, no C bool at the kernel ABI (REP_ABI_001), no dead null test
    # after Allocator::resolve, the ECO_KLOG copies agree, no weak RNG in WebSocket, no strerror on the
    # HTTP server worker.
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-kernel-guard.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-filesystem-nothrow.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-abi-bool.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-resolve-null-guards.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-klog-copies.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-ws-rng.sh ${CMAKE_SOURCE_DIR}
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-httpserver-strerror.sh ${CMAKE_SOURCE_DIR}
    # No two sibling folders of the compiler source depend on each other, under either reading
    # (plans/compiler-source-tree-reorganization.md, rule 4).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/compiler/scripts/check-folder-cycles.py ${CMAKE_SOURCE_DIR}/compiler/src
    COMMAND python3 ${CMAKE_SOURCE_DIR}/compiler/scripts/check-folder-cycles.py ${CMAKE_SOURCE_DIR}/compiler/src --merge
    # Every config field code generation reads has a Config.hash token, or the fragment cache's
    # stamp would not tell its values apart (plans/incremental-front-end-04-mlir-fragment-cache.md C3).
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-config-hash-coverage.py ${CMAKE_SOURCE_DIR}
    # Every E2E program has a row in the JVM manifest, or the JVM suites would never run it.
    COMMAND python3 ${CMAKE_SOURCE_DIR}/test/jvm/jvm_corpus.py check-manifest
    ${_full_casemap_check}
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target clean
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
    ${_eco_run_cache_checks}
    # The static_assert translation units (test/static-asserts), compiled with the build tree's flags, and
    # the kernel archives' exported C names (REP_ABI_001), so after the build.
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/run-static-asserts.sh ${CMAKE_BINARY_DIR}
    COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD_DIR=${CMAKE_BINARY_DIR}
        sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-c-symbols.sh ${CMAKE_SOURCE_DIR}
    # The program archives' thread_locals fit the static TLS a dlopened program gets (Node addon, .so).
    COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD_DIR=${CMAKE_BINARY_DIR}
        sh ${CMAKE_SOURCE_DIR}/test/scripts/check-static-tls.sh ${CMAKE_SOURCE_DIR}
    # The generated JS kernel override module matches compiler/kernel-overrides (plans/js-kernel-overrides.md).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-overrides.sh ${CMAKE_SOURCE_DIR} ${NODE_EXECUTABLE}
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target test eco-system-core-test eco-system-examples
        ${_full_time_test_target}
    # The JIT hosts' symbols and the libcall probe's coverage (plans/eco-run-jit-03-symbol-table.md).
    COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target check-jit-symbols
    COMMAND ${CMAKE_BINARY_DIR}/system-kernel/eco-system-core-test
    ${_full_time_test}
    COMMAND sh -c "${CMAKE_BINARY_DIR}/test/test $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
    # The checks of kernel-visibility-check again, against the packages that the tests above have downloaded,
    # so that a new version of one is noticed.
    COMMAND sh -c "python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-kernel-visibility.py ${CMAKE_SOURCE_DIR} --packages \"$\${ECO_HOME:-$$HOME/.eco}/${ECO_VERSION_BASE}/packages\""
    COMMAND sh -c "python3 ${CMAKE_SOURCE_DIR}/scripts/check-kernel-opaque.py \"$\${ECO_HOME:-$$HOME/.eco}/${ECO_VERSION_BASE}/packages\""
    # The eco-run quick leg reads the MLIR the `test` run above wrote (plans/eco-run-jit-10-parity-gate.md).
    ${_full_eco_run_quick}
    # The eco-system and elm-conformance suites on the JS target (plans/eco-system-library.md
    # Phase 10, plans/char-simple-case-mapping.md).
    ${_full_js_e2e}
    ${_full_eco_test_compat}
    ${_full_node_addon}
    ${_full_driver_cli}
    ${_full_eco_run}
    ${_full_max_smoke}
    ${_full_jvm}
    COMMENT "Gate A: clean, rebuild default ALL + Stage 1, run eco/system Core unit tests, JIT E2E, the eco-run quick leg, the JS eco-system E2E, the eco-test compatibility corpus, the Node addon tests, the driver CLI checks, the eco-run host tests and (with MAX) the MAX smoke test"
    USES_TERMINAL
)

endif() # ECO_NATIVE_BACKEND (gates)

# The JVM backend's umbrella and gates (plans/jvm-source-layout-and-build.md, "Targets"), none in ALL,
# configured whenever ECO_JVM_BACKEND is ON, with or without the native backend:
#   eco-jvm        what a jar build needs from the JS-hosted front end: guida, eco-jvmc, jvm-runtime
#   check-jvm      the fast JVM tests: every test program in the JVM manifest, the kernel binding table against the libraries and the jar
#                  (jvm-check-kernel-table.py), the kernel ABI census (jvm-check-kernel-abi.sh),
#                  jvm-classfile-test, jvm-dialect-test, jvm-lowering-test, jvm-selftest, jvm-fixtures
#   full-jvm       rebuild the front end (Stage 1), check-jvm, jvm-e2e-full, jvm-e2e-stress,
#                  run-jar-output-tests, the eco-test compatibility corpus on JVM workers
#   bootstrap-jvm  the compiler's self-build on the JVM (compiler/cmake/JvmBootstrap.cmake)
# The steps run one after another, as `full`'s do. A test target this platform does not configure
# (the E2E targets need a POSIX host) is left out.
if(ECO_JVM_BACKEND AND NOT ECO_FRONTEND_ONLY AND NOT ECO_GLIBC_OUTPUT_RUNTIME)
    add_custom_target(eco-jvm)
    add_dependencies(eco-jvm guida eco-jvmc jvm-runtime)

    get_filename_component(_jdk_bin "${ECO_JAVAC}" DIRECTORY)
    set(_check_jvm
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/jvm/jvm_corpus.py check-manifest
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target jvm-runtime
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/jvm-check-kernel-table.py ${ECO_JVM_RUNTIME_JAR}
        COMMAND ${CMAKE_COMMAND} -E env JAVAP=${_jdk_bin}/javap
            bash ${CMAKE_SOURCE_DIR}/test/scripts/jvm-check-kernel-abi.sh
                ${CMAKE_SOURCE_DIR}/test/jvm/census/G1-kernels.tsv ${ECO_JVM_RUNTIME_JAR})
    foreach(_t jvm-classfile-test jvm-dialect-test jvm-lowering-test jvm-selftest jvm-fixtures)
        if(TARGET ${_t})
            list(APPEND _check_jvm COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${_t})
        endif()
    endforeach()
    add_custom_target(check-jvm
        ${_check_jvm}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "JVM gate (fast): kernel table and ABI checks, class files, jvm dialect, lowering, self-tests, fixtures"
        USES_TERMINAL
        VERBATIM)

    set(_full_jvm_steps)
    foreach(_t jvm-e2e-full jvm-e2e-stress run-jar-output-tests)
        if(TARGET ${_t})
            list(APPEND _full_jvm_steps COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${_t})
        endif()
    endforeach()
    # The eco-test compatibility corpus on JVM workers, with Stage 1 plus eco-jvmc as the compiler
    # (eco-test/tests/supervisor/stage1-eco.sh), not the native `eco` (eco-test-compat-jvm uses that).
    if(NOT WIN32 AND TARGET eco-test)
        list(APPEND _full_jvm_steps
            COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target eco-test jvm-jdk
            COMMAND ${CMAKE_COMMAND} -E env ECO_BUILD=${CMAKE_BINARY_DIR}
                python3 ${CMAKE_SOURCE_DIR}/eco-test/tests/compat/compare.py --target jvm
                --compiler ${CMAKE_SOURCE_DIR}/eco-test/tests/supervisor/stage1-eco.sh ${ECO_TEST_STAGE1_PACKAGES} ${ECO_TEST_COMPAT_ARGS})
    endif()
    add_custom_target(full-jvm
        # Rebuild the front end: Stage 1 (guida.js) from scratch, the JVM tools where stale.
        COMMAND ${CMAKE_COMMAND} -E rm -f ${CMAKE_BINARY_DIR}/compiler/build-xhr/bin/guida.js
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target eco-jvm
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target check-jvm
        ${_full_jvm_steps}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "JVM gate: rebuild Stage 1, check-jvm, the JVM E2E and stress tiers, the .jar output tests, the eco-test corpus"
        USES_TERMINAL
        VERBATIM)
endif()
