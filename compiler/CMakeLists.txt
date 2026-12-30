# Guida Elm Compiler build configuration
# This builds the guida compiler (an Elm compiler written in Elm)

# Platforms with pinned toolchain binaries: Linux x86_64, macOS
# arm64, Windows x86_64. The per-platform URL/SHA table lives in
# cmake/toolchain.cmake.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    # supported
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
    # supported (front-end bootstrap; backend port in progress — see
    # plans/build-on-mac.md)
elseif(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64)$")
    # supported (front-end bootstrap; backend port in progress — see
    # plans/build-on-windows.md)
else()
    message(FATAL_ERROR
        "No pinned Elm toolchain binaries for this platform. "
        "System=${CMAKE_SYSTEM_NAME} Processor=${CMAKE_SYSTEM_PROCESSOR}.")
endif()

# Find Node.js and the package manager. The Elm toolchain itself (elm,
# elm-format, elm-test-rs) is fetched by cmake/toolchain.cmake — see below.
find_program(NODE_EXECUTABLE node REQUIRED)
find_program(PNPM_EXECUTABLE pnpm REQUIRED)
find_program(PYTHON3_EXECUTABLE python3 REQUIRED)
# GNU /usr/bin/time wraps Stages 5 and 7a so the front-end MLIR-emit timings
# (wall, CPU, RSS, page faults, ctx switches) can be summarized in a table.
# macOS /usr/bin/time is BSD time (no -v); require GNU time from
# `brew install gnu-time`, which installs as `gtime`. On Windows the wrapper
# is skipped entirely — the stages run unwrapped and the per-stage timing
# log files are not produced (the bootstrap target chain doesn't depend on
# them, only the human-readable summary in the workflow's post-step does).
if(APPLE)
    find_program(GNU_TIME_EXECUTABLE NAMES gtime REQUIRED)
elseif(WIN32)
    set(GNU_TIME_EXECUTABLE "" CACHE INTERNAL
        "GNU time unavailable on Windows; bootstrap stages run unwrapped.")
else()
    find_program(GNU_TIME_EXECUTABLE NAMES time PATHS /usr/bin NO_DEFAULT_PATH REQUIRED)
endif()

# A pre-built argument list for the timing wrapper. Empty on Windows so a
# COMMAND that prepends it is a plain unwrapped command. The -v/-o pair is
# expanded literally on POSIX; the per-stage call sites set the log path.
if(GNU_TIME_EXECUTABLE)
    set(GNU_TIME_PREFIX_CMD ${GNU_TIME_EXECUTABLE})
else()
    set(GNU_TIME_PREFIX_CMD "")
endif()

message(STATUS "Found Node.js: ${NODE_EXECUTABLE}")
message(STATUS "Found pnpm:    ${PNPM_EXECUTABLE}")
message(STATUS "Found python3: ${PYTHON3_EXECUTABLE}")
if(GNU_TIME_EXECUTABLE)
    message(STATUS "Found GNU time: ${GNU_TIME_EXECUTABLE}")
else()
    message(STATUS "GNU time: skipped (Windows host — stages run unwrapped)")
endif()

# Paths
set(COMPILER_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

include(${COMPILER_DIR}/cmake/toolchain.cmake)

# ----------------------------------------------------------------------------
# Version_Build.elm — build-time-injected user-facing version string.
#
# The baseline (e.g. "0.2.0") lives in /work/version.txt — the single source
# of truth for the marketing version. For dev builds we append
# `-dev-<12-char commit hash>` (plus `-dirty` when tracked files differ from
# HEAD) so CI artefacts identify their commit; for tagged releases the release
# engineer passes `-DECO_VERSION_OVERRIDE=0.2.0` (or whatever the tag value is)
# and that is shipped verbatim.
#
# The stamped module is generated into the build tree (ECO_VERSION_GEN_DIR) and
# linked into each bootstrap root as `version/`, which their elm.json lists as
# a source directory. The checked-in baseline in compiler/src-version/ (listed
# by compiler/elm.json) serves plain compiles and is never rewritten, so a
# build leaves the source tree clean.
# ----------------------------------------------------------------------------
# ECO_VERSION_BASE and ECO_VERSION_USER_FACING come from cmake/EcoVersion.cmake, which the
# top-level CMakeLists.txt includes before any add_subdirectory(), so eco-run prints the same
# string (plans/eco-run-jit-15-tooling-and-release.md, D9).
include(${CMAKE_SOURCE_DIR}/cmake/EcoVersion.cmake)

set(ECO_VERSION_GEN_DIR "${CMAKE_BINARY_DIR}/compiler/version")
set(ECO_VERSION_BUILD_ELM "${ECO_VERSION_GEN_DIR}/Compiler/Elm/Version_Build.elm")
configure_file(
    "${COMPILER_DIR}/cmake/Version_Build.elm.in"
    "${ECO_VERSION_BUILD_ELM}"
    @ONLY)

# Build-tree shadow root for the Stage 1 XHR Elm application. We materialize
# elm.json + src/tests symlinks here at configure time so stock Elm
# and the bootstrap chain emit bin/, elm-stuff/, eco-stuff/ inside the CMake
# binary directory rather than into the source tree.
set(BUILD_XHR_DIR "${CMAKE_BINARY_DIR}/compiler/build-xhr")
file(MAKE_DIRECTORY ${BUILD_XHR_DIR})
file(COPY ${COMPILER_DIR}/cmake/bootstrap/build-xhr/elm.json
    DESTINATION ${BUILD_XHR_DIR})
file(COPY ${COMPILER_DIR}/elm-application.json
    DESTINATION ${BUILD_XHR_DIR})
include(${CMAKE_SOURCE_DIR}/cmake/EcoCreateDirLink.cmake)
eco_create_dir_link(${COMPILER_DIR}/src     ${BUILD_XHR_DIR}/src)
eco_create_dir_link(${COMPILER_DIR}/tests   ${BUILD_XHR_DIR}/tests)
eco_create_dir_link(${ECO_VERSION_GEN_DIR}  ${BUILD_XHR_DIR}/version)
# The stock-Elm copies of the eco/system and eco/kernel modules the compiler and its tests import
# (plans/stage1-direct-kernel-linking.md §6), generated into ${BUILD_XHR_DIR}/src-stage1 by the rule below.
# compiler/src-stage1 links to it so that compiler/elm.json (plain compiles, editor tooling) sees the same
# modules; it is git-ignored.
set(STAGE1_KERNELS_DIR ${BUILD_XHR_DIR}/src-stage1)
file(MAKE_DIRECTORY ${STAGE1_KERNELS_DIR})
eco_create_dir_link(${STAGE1_KERNELS_DIR} ${COMPILER_DIR}/src-stage1)

set(COMPILER_OUTPUT "${BUILD_XHR_DIR}/bin/guida.js")
set(ELM_ENTRY "${COMPILER_DIR}/src/Terminal/Main.elm")
# ELM_EXECUTABLE is provided by cmake/toolchain.cmake above.

# Collect all Elm source files for dependency tracking
file(GLOB_RECURSE ELM_SOURCES
    "${COMPILER_DIR}/src/*.elm"
)
list(APPEND ELM_SOURCES "${ECO_VERSION_BUILD_ELM}")

# Also track key config files
set(COMPILER_CONFIG_FILES
    "${BUILD_XHR_DIR}/elm.json"
    "${COMPILER_DIR}/package.json"
    "${COMPILER_DIR}/pnpm-lock.yaml"
    "${COMPILER_DIR}/scripts/post-process-stock-elm.js"
    "${COMPILER_DIR}/scripts/link-stock-elm-kernels.js"
    "${COMPILER_DIR}/scripts/apply-overrides.js"
    "${COMPILER_DIR}/scripts/kernel-overrides-lib.js"
)
# The JS kernel overrides (plans/js-kernel-overrides.md): post-process-stock-elm.js applies them to Stage 1.
file(GLOB _kernel_override_files CONFIGURE_DEPENDS "${COMPILER_DIR}/kernel-overrides/*.js")
list(APPEND COMPILER_CONFIG_FILES ${_kernel_override_files})

# Install Node runtime libraries via pnpm. The Elm toolchain itself is no
# longer in package.json; cmake/toolchain.cmake fetches those binaries with
# pinned SHAs. `--frozen-lockfile` + `ignore-scripts=true` (in .npmrc) keep
# this install hermetic.
set(NPM_STAMP "${CMAKE_CURRENT_BINARY_DIR}/pnpm_install.stamp")

add_custom_command(
    OUTPUT ${NPM_STAMP}
    COMMAND ${PNPM_EXECUTABLE} install --frozen-lockfile --prefer-offline
    COMMAND ${CMAKE_COMMAND} -E touch ${NPM_STAMP}
    DEPENDS "${COMPILER_DIR}/package.json" "${COMPILER_DIR}/pnpm-lock.yaml"
    WORKING_DIRECTORY ${COMPILER_DIR}
    COMMENT "Installing Node runtime libs via pnpm"
)

# Step 0: the stock-Elm copies of the eco/system and eco/kernel modules (plans/stage1-direct-kernel-linking.md
# §6), whose kernel references are stubs, and kernels.json listing the stubs. The modules are those that
# compiler/src and compiler/tests import, so the rule also depends on those sources.
set(ECO_SYSTEM_DIR ${CMAKE_SOURCE_DIR}/system-kernel)
set(ECO_EXPERIMENTAL_DIR ${CMAKE_SOURCE_DIR}/experimental-kernel)
set(ECO_KERNEL_DIR ${CMAKE_SOURCE_DIR}/eco-kernel)
file(GLOB_RECURSE _stage1_package_elm CONFIGURE_DEPENDS ${ECO_SYSTEM_DIR}/src/*.elm ${ECO_KERNEL_DIR}/src/*.elm)
file(GLOB_RECURSE _stage1_scanned_elm CONFIGURE_DEPENDS ${COMPILER_DIR}/src/*.elm ${COMPILER_DIR}/tests/*.elm)
file(GLOB _stage1_kernel_js CONFIGURE_DEPENDS ${ECO_SYSTEM_DIR}/src/Eco/Kernel/*.js ${ECO_KERNEL_DIR}/src/Eco/Kernel/*.js)
add_custom_command(
    OUTPUT ${STAGE1_KERNELS_DIR}/GENERATED ${STAGE1_KERNELS_DIR}/kernels.json
    COMMAND ${NODE_EXECUTABLE} ${COMPILER_DIR}/scripts/make-stage1-kernels.js ${STAGE1_KERNELS_DIR} ${BUILD_XHR_DIR}/elm.json
    DEPENDS ${_stage1_package_elm} ${_stage1_scanned_elm}
        ${BUILD_XHR_DIR}/elm.json
        ${COMPILER_DIR}/scripts/make-stage1-kernels.js
        ${ECO_SYSTEM_DIR}/scripts/stock-elm-rewrite.js
    COMMENT "Generating the stock-Elm eco/system and eco/kernel modules"
)

# Step 1: Build the compiler with stock Elm, then post-process it into what eco's JS backend would emit: the
# Eco kernels it reaches, then the kernel overrides (post-process-stock-elm.js).
add_custom_command(
    OUTPUT ${COMPILER_OUTPUT}
    COMMAND ${ELM_EXECUTABLE} make --output=${COMPILER_OUTPUT} ${ELM_ENTRY}
    COMMAND ${NODE_EXECUTABLE} ${COMPILER_DIR}/scripts/post-process-stock-elm.js ${COMPILER_OUTPUT} ${STAGE1_KERNELS_DIR}
    DEPENDS ${NPM_STAMP} ${ELM_SOURCES} ${COMPILER_CONFIG_FILES}
        ${STAGE1_KERNELS_DIR}/GENERATED ${_stage1_kernel_js}
    WORKING_DIRECTORY ${BUILD_XHR_DIR}
    COMMENT "Building guida compiler (step 1: stock Elm)"
)

# Create target for the compiler
add_custom_target(guida ALL DEPENDS ${COMPILER_OUTPUT})

# Convenience wrapper: run the elm-test-rs suite against the build-xhr shadow
# root. Replaces `cd compiler && npx elm-test-rs --project build-xhr`.
#
# elm-test-rs invokes the elm compiler as a subprocess and discovers it via
# PATH, so we prepend the CMake-fetched toolchain dir.
# PATH separator is ':' on POSIX, ';' on Windows.
if(WIN32)
    set(_path_sep ";")
else()
    set(_path_sep ":")
endif()
# Pure-Elm tests of the eco/system package (System.File.Path golden tables), run with stock
# elm 0.19.1 (plans/eco-system-library.md Phase 4.1). Regenerate the golden module with
# `node system-kernel/scripts/gen-path-golden.js`.
add_custom_target(eco-system-elm-tests
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${TOOLCHAIN_BIN}${_path_sep}$ENV{PATH}"
        ${ELM_TEST_RS_EXECUTABLE} --compiler ${ELM_EXECUTABLE}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/system-kernel/tests
    COMMENT "Running elm-test-rs for eco/system (system-kernel/tests)"
    USES_TERMINAL
    VERBATIM
)

# eco/system's docs.json, shipped in the bundle next to its Elm sources (plans/eco-system-library.md
# Phase 9.1). Built with stock elm 0.19.1 from the generated stock-elm copy (D12, D13): the real
# package uses kernel imports and effect modules, which stock elm rejects. Written into the source
# tree (system-kernel/docs.json is git-ignored), where the bundle install rules pick it up.
set(ECO_SYSTEM_DOCS_PKG ${CMAKE_BINARY_DIR}/eco-system-docs-package)
file(GLOB_RECURSE _eco_system_docs_srcs CONFIGURE_DEPENDS ${ECO_SYSTEM_DIR}/src/*.elm)
add_custom_command(
    OUTPUT ${ECO_SYSTEM_DIR}/docs.json
    COMMAND ${NODE_EXECUTABLE} ${ECO_SYSTEM_DIR}/scripts/make-docs-package.js ${ECO_SYSTEM_DOCS_PKG}
    COMMAND ${CMAKE_COMMAND} -E chdir ${ECO_SYSTEM_DOCS_PKG}
        ${ELM_EXECUTABLE} make --docs=${ECO_SYSTEM_DIR}/docs.json
    DEPENDS ${_eco_system_docs_srcs} ${ECO_SYSTEM_DIR}/elm.json ${ECO_SYSTEM_DIR}/README.md
        ${ECO_SYSTEM_DIR}/scripts/make-docs-package.js ${ECO_SYSTEM_DIR}/scripts/stock-elm-rewrite.js
    COMMENT "Building eco/system docs.json with stock elm (generated docs package)"
    VERBATIM
)
add_custom_target(eco-system-docs ALL DEPENDS ${ECO_SYSTEM_DIR}/docs.json)

# The example programs (examples/system, plans/eco-system-library.md Phase 9.3), the compute
# benchmarks (examples/benchmarks) and the embedding example's Elm program (examples/cpp-ports), each
# its own project, are compiled, not run, by `full`, so an API change that breaks them is caught.
# They are built in optimized mode, as every standard build is (plans/dev-and-optimized-modes.md).
# (run-node-addon-tests also builds and runs the embedding example.) Output goes to the build tree;
# the examples' own eco-stuff/ caches are git-ignored.
file(GLOB _eco_system_examples CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/examples/system/src/*.elm)
set(_eco_system_example_cmds)
foreach(_ex ${_eco_system_examples})
    get_filename_component(_name ${_ex} NAME_WE)
    list(APPEND _eco_system_example_cmds
        COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
            ${NODE_EXECUTABLE} ${COMPILER_DIR}/bin/index.js make src/${_name}.elm
            --optimize
            --local-package eco/system=${ECO_SYSTEM_DIR}
            --output=${CMAKE_BINARY_DIR}/eco-system-examples/${_name}.mlir)
endforeach()
list(APPEND _eco_system_example_cmds
    COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_SOURCE_DIR}/examples/benchmarks
        ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
        ${NODE_EXECUTABLE} ${COMPILER_DIR}/bin/index.js make src/Bench.elm
        --optimize
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --local-package eco/experimental=${ECO_EXPERIMENTAL_DIR}
        --output=${CMAKE_BINARY_DIR}/eco-system-examples/Bench.mlir
    COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_SOURCE_DIR}/examples/cpp-ports
        ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
        ${NODE_EXECUTABLE} ${COMPILER_DIR}/bin/index.js make src/Upcase.elm
        --optimize
        --output=${CMAKE_BINARY_DIR}/eco-system-examples/Upcase.mlir)
add_custom_target(eco-system-examples
    ${_eco_system_example_cmds}
    DEPENDS guida
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/examples/system
    COMMENT "Compiling the example programs (examples/system, examples/benchmarks, examples/cpp-ports)"
    VERBATIM
)

# The JS-target E2E suites (plans/eco-system-library.md Phase 10, decision D15;
# plans/char-case-mapping-elm-exact.md Step 0): test/scripts/run-js-e2e.js compiles every
# test/eco-system, test/elm-conformance, test/elm-explorations and test/eco-elm-explorations test
# to JS with Stage 1 (guida.js), runs it with node
# against its own HTTP test server, and checks the same CHECK / CHECK-NOT / EXIT / STDIN
# directives as the native harness (plus `-- SKIP-JS: <reason>`, not allowed in elm-conformance).
# Work files go to ${CMAKE_BINARY_DIR}/test/js-e2e/<project>. `full` runs it after the native suite.
# Usage: cmake --build build --target run-js-e2e
#        TEST_FILTER=Stream cmake --build build --target run-js-e2e   (comma-separated substrings)
if(NOT WIN32)
    add_custom_target(run-js-e2e
        COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
            sh -c "${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scripts/run-js-e2e.js --build-dir ${CMAKE_BINARY_DIR} --repo-root ${CMAKE_SOURCE_DIR} $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
        DEPENDS guida
        COMMENT "Running the JS-target E2E tests (eco-system, elm-conformance, elm-explorations, eco-elm-explorations) on node"
        USES_TERMINAL
    )
    # The JS kernel overrides (plans/js-kernel-overrides.md): what the JS backend emits between the
    # kernel code and the Elm code, the source-map offset that counts it, and apply-overrides.js on
    # small synthetic stock-Elm outputs; and the post-processing of stock-Elm builds
    # (plans/stage1-direct-kernel-linking.md): post-process-stock-elm.js and make-stage1-kernels.js.
    # `full` runs it after run-js-e2e.
    add_custom_target(run-js-kernel-override-tests
        COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
            ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/test/scripts/js-kernel-overrides.test.js
                ${CMAKE_SOURCE_DIR}/test/scripts/stock-elm-post-process.test.js
                ${CMAKE_SOURCE_DIR}/test/scripts/stage1-kernels-generator.test.js
        DEPENDS guida
        COMMENT "Running the JS kernel override tests (node)"
        USES_TERMINAL
    )
    # The compiler's IO wrappers over eco/system on a real file system (plans/compiler-io-on-eco-system.md
    # §10.2a): canonicalize through links, directory removal, and `eco install` answering no at the end
    # of input. test/scripts/compiler-io.test.js builds test/compiler-io/IoProbe.elm from compiler/src
    # with Stage 1, and its local-package test adds and removes its own entry in the eco home's package
    # cache. `full` runs it after run-js-kernel-override-tests.
    # It also runs test/scripts/jar-output.test.js (`eco make --output=x.jar`,
    # plans/jvm-phase2-08-driver.md): its cases that need no JVM tools always run; those that need
    # eco-jvmc, eco-runtime.jar and java run only when they are already built (run-jar-output-tests
    # below builds them and runs the file in full).
    # And test/scripts/incremental-check.test.js: which modules an incremental build may reuse (BUILD_001).
    add_custom_target(run-compiler-io-tests
        COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
            ECO_BUILD_DIR=${CMAKE_BINARY_DIR}
            ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/test/scripts/compiler-io.test.js
                ${CMAKE_SOURCE_DIR}/test/scripts/jar-output.test.js
                ${CMAKE_SOURCE_DIR}/test/scripts/incremental-check.test.js
        DEPENDS guida
        COMMENT "Running the compiler IO tests (node)"
        USES_TERMINAL
    )
    # `eco make --output=x.jar` end to end on the JS host (T-DRIVER host 1): builds the JVM tools first,
    # so every case of jar-output.test.js runs. Not part of full (see the jvm-e2e block in
    # test/CMakeLists.txt for how to add it).
    if(TARGET eco-jvmc AND TARGET jvm-runtime)
        add_custom_target(run-jar-output-tests
            COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
                ECO_BUILD_DIR=${CMAKE_BINARY_DIR} ECO_JAVA=${ECO_JAVA}
                ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/test/scripts/jar-output.test.js
            DEPENDS guida eco-jvmc jvm-runtime jvm-jdk
            COMMENT "Running the eco make --output=x.jar tests (node)"
            USES_TERMINAL
        )
    endif()
endif()

# The test bundle is built by stock elm like Stage 1, so elm-test-rs compiles it through
# scripts/elm-stock-post-processed, which post-processes it as Stage 1 is (plans/stage1-direct-kernel-linking.md
# D2, D8): the .cmd launcher on Windows, the sh one elsewhere.
if(WIN32)
    set(_elm_stock_post_processed ${COMPILER_DIR}/scripts/elm-stock-post-processed.cmd)
else()
    set(_elm_stock_post_processed ${COMPILER_DIR}/scripts/elm-stock-post-processed)
endif()
add_custom_target(elm-tests
    # The harness must compile through Compiler.Pipeline.Steps, as a build does
    # (plans/staging-honesty-and-production-test-pipeline.md P1.3).
    COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-test-pipeline-production.sh ${CMAKE_SOURCE_DIR}
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${TOOLCHAIN_BIN}${_path_sep}$ENV{PATH}"
        "ECO_STOCK_ELM=${ELM_EXECUTABLE}" "ECO_STAGE1_GENERATED=${STAGE1_KERNELS_DIR}"
        ${ELM_TEST_RS_EXECUTABLE} --project ${BUILD_XHR_DIR} --compiler ${_elm_stock_post_processed} --fuzz 1
    DEPENDS guida eco-system-elm-tests
    WORKING_DIRECTORY ${COMPILER_DIR}
    COMMENT "Running elm-test-rs against build-xhr shadow root"
    USES_TERMINAL
    VERBATIM
)

# The compiler's own elm-test suite under eco-test, natively
# (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 5). Its project is
# build/compiler/build-eco-tests: the native compiler's dependencies (build-kernel/elm.json) plus build-xhr's test
# dependencies, the source directories src and version linked as build-kernel's are, and no src-stage1 (eco/kernel
# and eco/system come through --local-package, as in the bootstrap stages). tests/ holds copies of compiler/tests'
# modules (sync-tests.cmake, at build time; copies, not links, which elm's module crawl sees twice) minus the
# modules that cannot be built outside Stage 1 (ruling M10):
#   System/IOErrorTest.elm (3 tests) imports FileSystem.Internal, which eco/system does not expose, to make
#     FileSystem.Error values; eco/system's public API makes one only from a failed IO task or a Stream.Failure,
#     neither of which a pure test can produce, so it cannot be rewritten against the public API.
# The expected count is elm-tests' (the build-xhr suite, not eco-system-elm-tests') minus those 3 tests.
# Stage1/LinkedKernelsTest.elm stays in: it checks what Stage 1's kernel link provides (SeqDict equality, Hashed
# printing); natively those are the real kernels, so it passes but tests nothing Stage-1-specific there.
# The compiler's tests keep the Expect.all batching of plans/bulk-test-checking.md (user decision U9).
# The suite is run in chunks, one eco-test run (and one runner) per chunk (test/scripts/run-eco-elm-tests.py): a
# single runner of the whole suite is a 134 MB MLIR module whose native lowering does not fit in 12.5 GB even with
# --split-codegen=1. Slow (about ten native optimized builds of the compiler with a part of its tests) and not part of
# `check` or `full`: cmake --build build --target eco-elm-tests. ECO_ELM_TESTS_WORKERS sets --workers (every native
# worker builds its runner's whole plain-test list, ruling M3); ECO_ELM_TESTS_HEAVY_PER_CHUNK bounds a chunk.
set(BUILD_ECO_TESTS_DIR "${CMAKE_BINARY_DIR}/compiler/build-eco-tests")
file(MAKE_DIRECTORY ${BUILD_ECO_TESTS_DIR})
file(COPY ${COMPILER_DIR}/cmake/bootstrap/build-eco-tests/elm.json DESTINATION ${BUILD_ECO_TESTS_DIR})
eco_create_dir_link(${COMPILER_DIR}/src     ${BUILD_ECO_TESTS_DIR}/src)
eco_create_dir_link(${ECO_VERSION_GEN_DIR}  ${BUILD_ECO_TESTS_DIR}/version)
set(ECO_ELM_TESTS_EXCLUDED "System/IOErrorTest.elm")
set(ECO_ELM_TESTS_WORKERS 8 CACHE STRING "eco-elm-tests: the number of eco-test workers")
set(ECO_ELM_TESTS_HEAVY_PER_CHUNK 15 CACHE STRING
    "eco-elm-tests: at most this many catalogue-importing test modules per runner (test/scripts/run-eco-elm-tests.py)")
# The target itself is defined at the end of this file, after `eco`.

# Step 2: Self-compile with eco kernel JS

# Build-tree shadow for stages 2–8 (kernel JS + native bootstrap chain).
set(BUILD_KERNEL_DIR "${CMAKE_BINARY_DIR}/compiler/build-kernel")
file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR})
file(COPY
    ${COMPILER_DIR}/cmake/bootstrap/build-kernel/elm.json
    ${COMPILER_DIR}/cmake/bootstrap/build-kernel/heap-config.json
    ${COMPILER_DIR}/cmake/bootstrap/build-kernel/inject-mem.js
    ${COMPILER_DIR}/cmake/bootstrap/build-kernel/run-eol2.js
    DESTINATION ${BUILD_KERNEL_DIR})
eco_create_dir_link(${COMPILER_DIR}/src                   ${BUILD_KERNEL_DIR}/src)
eco_create_dir_link(${ECO_VERSION_GEN_DIR}                 ${BUILD_KERNEL_DIR}/version)
eco_create_dir_link(${CMAKE_SOURCE_DIR}/eco-kernel/src ${BUILD_KERNEL_DIR}/src-kernel)
# Mirror the install layout in the build tree so the build-tree `eco` / `eco-quick`
# binaries auto-resolve the bundled `eco/kernel` package exactly as an installed
# binary does. Builder.Stuff.resolveBundledPackages probes
# dirname(exe)/../share/eco/kernel/eco-kernel; dirname(exe) for these binaries
# is ${BUILD_KERNEL_DIR}/bin, so the kernel must appear at
# ${BUILD_KERNEL_DIR}/share/eco/kernel/eco-kernel. Without this, a clean
# `eco make` of an app depending on eco/kernel fails dependency solving (eco/kernel
# is not in the registry), surfacing as INCOMPATIBLE DEPENDENCIES. The link target
# is the kernel package root (elm.json + src/), matching the
# install(DIRECTORY eco-kernel DESTINATION share/eco/kernel/eco-kernel) rules.
file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR}/share/eco/kernel)
eco_create_dir_link(${CMAKE_SOURCE_DIR}/eco-kernel ${BUILD_KERNEL_DIR}/share/eco/kernel/eco-kernel)
# Same for the bundled `eco/system` package: Builder.Stuff.resolveBundledPackages
# also probes dirname(exe)/../share/eco/system/system-kernel.
file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR}/share/eco/system)
eco_create_dir_link(${CMAKE_SOURCE_DIR}/system-kernel ${BUILD_KERNEL_DIR}/share/eco/system/system-kernel)
# And the bundled `eco/experimental` package (plans/eco-experimental-package.md).
file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR}/share/eco/experimental)
eco_create_dir_link(${CMAKE_SOURCE_DIR}/experimental-kernel ${BUILD_KERNEL_DIR}/share/eco/experimental/experimental-kernel)
# And eco-test's: the bundled `eco/test` package (Builder.Stuff.bundledPackages probes
# dirname(exe)/../share/eco/test/package, where eco_test_install_bundle installs it), and `eco test`'s binary, which
# Terminal.Test looks for next to `eco` (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md, Design 8).
file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR}/share/eco/test)
eco_create_dir_link(${CMAKE_SOURCE_DIR}/eco-test/package ${BUILD_KERNEL_DIR}/share/eco/test/package)
if(NOT WIN32)
    file(MAKE_DIRECTORY ${BUILD_KERNEL_DIR}/bin)
    if(NOT IS_SYMLINK ${BUILD_KERNEL_DIR}/bin/eco-test)
        file(CREATE_LINK ${CMAKE_BINARY_DIR}/eco-test/eco-test ${BUILD_KERNEL_DIR}/bin/eco-test SYMBOLIC)
    endif()
endif()
# Stages 2+ run with no npm packages: eco/kernel's and eco/system's JS kernels use only Node's
# built-in modules. (build-kernel/node_modules used to link to compiler/node_modules for
# Eco.Kernel.Http.js's `require('adm-zip')`; that kernel is gone, plans/compiler-io-on-eco-system.md.)
file(REMOVE ${BUILD_KERNEL_DIR}/node_modules)

set(ECO_BOOT_OUTPUT        "${BUILD_KERNEL_DIR}/bin/eco-boot.js")
set(ECO_BOOT_RUNNER_OUTPUT "${BUILD_KERNEL_DIR}/bin/eco-boot-runner.js")

# Collect kernel source files for dependency tracking
file(GLOB_RECURSE KERNEL_SOURCES
    "${COMPILER_DIR}/../eco-kernel/src/Eco/*.elm"
    "${COMPILER_DIR}/../eco-kernel/src/Eco/Kernel/*.js"
    # eco/system: the compiler does its file, console, environment and HTTP IO through it
    # (plans/compiler-io-on-eco-system.md).
    "${ECO_SYSTEM_DIR}/src/*.elm"
    "${ECO_SYSTEM_DIR}/src/Eco/Kernel/*.js"
)

# The Elm compiler caches compiled package artifacts at <local-package>/artifacts.dat
# and <local-package>/typed-artifacts.dat (see Builder.Stuff.typedPackageArtifacts).
# When --local-package eco/kernel=<eco-kernel> is used, that root is the
# checked-out source tree, so the caches land in-tree. They are gitignored, and
# we need `cmake --build build --target clean` to wipe them — otherwise edits
# to eco-kernel/src/Eco/Kernel/*.js are masked by the stale artifact cache
# and never reach the bundled compiler. .gitignore: eco-kernel/.gitignore
# already lists artifacts.dat / typed-artifacts.dat.
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES
    "${COMPILER_DIR}/../eco-kernel/artifacts.dat"
    "${COMPILER_DIR}/../eco-kernel/typed-artifacts.dat"
    "${ECO_SYSTEM_DIR}/artifacts.dat"
    "${ECO_SYSTEM_DIR}/typed-artifacts.dat"
    "${ECO_EXPERIMENTAL_DIR}/artifacts.dat"
    "${ECO_EXPERIMENTAL_DIR}/typed-artifacts.dat"
)

# Pre-baked runner contents — written at configure time into the CMake build
# dir, then copied into place by each stage. This is the trivial Node
# entrypoint that loads eco-boot{,-2}.js and invokes Terminal.Main; it used to
# be written inline by scripts/build-self.sh / build-verify.sh. Going through
# file(CONFIGURE) + cmake -E copy sidesteps the shell-quoting nightmare of
# embedding the literal source as a `sh -c "printf ..."` step.
set(ECO_BOOT_RUNNER_TEMPLATE   "${CMAKE_CURRENT_BINARY_DIR}/eco-boot-runner.template.js")
set(ECO_BOOT_2_RUNNER_TEMPLATE "${CMAKE_CURRENT_BINARY_DIR}/eco-boot-2-runner.template.js")
# file(CONFIGURE) rewrites a template only when its text changes: file(WRITE) would bump its mtime at every
# configure, and since Stage 2 depends on it, every reconfigure would make `eco` (the whole bootstrap) dirty.
file(CONFIGURE OUTPUT ${ECO_BOOT_RUNNER_TEMPLATE}
    CONTENT "const { Elm } = require(\"./eco-boot.js\");\nElm.Terminal.Main.init();\n")
file(CONFIGURE OUTPUT ${ECO_BOOT_2_RUNNER_TEMPLATE}
    CONTENT "const { Elm } = require(\"./eco-boot-2.js\");\nElm.Terminal.Main.init();\n")

# `eco-boot-runner.js` is required by Stage 3 onwards. Make sure bin/ exists
# explicitly (clean wipes the whole tree) before copying the runner in.
add_custom_command(
    OUTPUT ${ECO_BOOT_OUTPUT} ${ECO_BOOT_RUNNER_OUTPUT}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUILD_KERNEL_DIR}/bin
    # index.js loads guida.js via require(GUIDA_JS_PATH ?? default). Pass the
    # absolute build-tree path so non-default CMake build dirs (e.g. debug/)
    # resolve correctly.
    COMMAND ${CMAKE_COMMAND} -E env "GUIDA_JS_PATH=${COMPILER_OUTPUT}"
        ${NODE_EXECUTABLE} --stack-size=65536 --max-old-space-size=16384 --expose-gc
        ${COMPILER_DIR}/bin/index.js make
        --optimize
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=${ECO_BOOT_OUTPUT}
        ${ELM_ENTRY}
    COMMAND ${CMAKE_COMMAND} -E copy ${ECO_BOOT_RUNNER_TEMPLATE} ${ECO_BOOT_RUNNER_OUTPUT}
    DEPENDS ${COMPILER_OUTPUT} ${ELM_SOURCES} ${KERNEL_SOURCES}
        ${ECO_BOOT_RUNNER_TEMPLATE} "${BUILD_KERNEL_DIR}/elm.json"
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Building eco-boot compiler (step 2: kernel)"
)

add_custom_target(eco-boot DEPENDS ${ECO_BOOT_OUTPUT} ${ECO_BOOT_RUNNER_OUTPUT})

# Step 3: eco-boot self-compilation verification
set(ECO_BOOT_2_OUTPUT        "${BUILD_KERNEL_DIR}/bin/eco-boot-2.js")
set(ECO_BOOT_2_RUNNER_OUTPUT "${BUILD_KERNEL_DIR}/bin/eco-boot-2-runner.js")

# Stage 3 produces eco-boot-2.js AND its matching runner; Stages 4 and 5 both
# invoke the runner.
add_custom_command(
    OUTPUT ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_2_RUNNER_OUTPUT}
    COMMAND ${NODE_EXECUTABLE} --stack-size=65536 --max-old-space-size=16384 --expose-gc
        bin/eco-boot-runner.js make
        --optimize
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-boot-2.js
        ${ELM_ENTRY}
    COMMAND ${CMAKE_COMMAND} -E copy ${ECO_BOOT_2_RUNNER_TEMPLATE} ${ECO_BOOT_2_RUNNER_OUTPUT}
    DEPENDS ${ECO_BOOT_OUTPUT} ${ECO_BOOT_RUNNER_OUTPUT} ${ELM_SOURCES} ${KERNEL_SOURCES}
        ${ECO_BOOT_2_RUNNER_TEMPLATE}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Building eco-boot-2 (step 3: self-verify)"
)

add_custom_target(eco-boot-2 DEPENDS ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_2_RUNNER_OUTPUT})

# ============================================================================
# Stages 4–8: native bootstrap chain
#
# Opt-in: `cmake --build build --target bootstrap` runs the full chain with
# both fixed-point checks. Each stage's output depends on its predecessor +
# the same ${ELM_SOURCES} ${KERNEL_SOURCES} globs used for stages 2/3, so an
# edit anywhere in compiler/src or eco-kernel/src reruns the whole chain.
# ============================================================================

# -- Stage 4a: eco-boot-2.js self-compiles → eco-boot-3.js
set(ECO_BOOT_3_OUTPUT "${BUILD_KERNEL_DIR}/bin/eco-boot-3.js")

add_custom_command(
    OUTPUT ${ECO_BOOT_3_OUTPUT}
    COMMAND ${NODE_EXECUTABLE} --stack-size=65536 --max-old-space-size=16384 --expose-gc
        bin/eco-boot-2-runner.js make
        --optimize
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-boot-3.js
        ${ELM_ENTRY}
    DEPENDS ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_2_RUNNER_OUTPUT}
        ${ELM_SOURCES} ${KERNEL_SOURCES}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Stage 4a: eco-boot-2.js → eco-boot-3.js"
)

add_custom_target(eco-boot-3 DEPENDS ${ECO_BOOT_3_OUTPUT})

# -- Stage 4b: JS fixed-point check (eco-boot-2.js == eco-boot-3.js)
set(ECO_BOOT_VERIFY_STAMP "${CMAKE_CURRENT_BINARY_DIR}/eco-boot-verify.stamp")

add_custom_command(
    OUTPUT ${ECO_BOOT_VERIFY_STAMP}
    COMMAND ${CMAKE_COMMAND} -E compare_files ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_3_OUTPUT}
    COMMAND ${CMAKE_COMMAND} -E touch ${ECO_BOOT_VERIFY_STAMP}
    DEPENDS ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_3_OUTPUT}
    COMMENT "Stage 4b: JS fixed-point check (eco-boot-2.js == eco-boot-3.js)"
)

add_custom_target(eco-boot-verify DEPENDS ${ECO_BOOT_VERIFY_STAMP})

# -- Stage 5: eco-boot-2.js → eco-compiler.mlir
# Stale .ecot caches from a prior MLIR build cause crashes during
# monomorphization (e.g. `Union not found: SCC`). Stages 2–4 don't write or
# invalidate .ecot files, so any pre-existing .ecot under build-kernel/eco-stuff
# must be wiped before running this stage.
#
# Front-end MLIR emit is wrapped in /usr/bin/time -v so wall/CPU/RSS stats land
# in STAGE5_TIME_LOG; print-mlir-timings.py summarizes them in a table at the
# end of `mlir-timing-report` / `bootstrap`.
set(ECO_COMPILER_MLIR "${BUILD_KERNEL_DIR}/bin/eco-compiler.mlir")
set(STAGE5_TIME_LOG   "${BUILD_KERNEL_DIR}/timing-stage5.txt")

# Stage 5 prefix: GNU /usr/bin/time on POSIX, empty on Windows where the
# wrapper is unavailable (see top-of-file GNU_TIME_EXECUTABLE block).
if(GNU_TIME_EXECUTABLE)
    set(_stage5_time_prefix ${GNU_TIME_EXECUTABLE} -v -o ${STAGE5_TIME_LOG})
    set(_stage5_byproducts ${STAGE5_TIME_LOG})
else()
    set(_stage5_time_prefix "")
    set(_stage5_byproducts "")
endif()

add_custom_command(
    OUTPUT ${ECO_COMPILER_MLIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUILD_KERNEL_DIR}/eco-stuff
    # Cross-platform replacement for `find ... -name *.ecot -delete`.
    COMMAND ${CMAKE_COMMAND}
        "-DECO_DIR=${BUILD_KERNEL_DIR}/eco-stuff"
        "-DECO_PATTERN=*.ecot"
        "-DECO_RECURSIVE=1"
        -P ${CMAKE_SOURCE_DIR}/cmake/EcoDeletePattern.cmake
    # --max-old-space-size=16384: pin the V8 heap explicitly. Node's default
    # old-space limit scales with host RAM (~4 GB on big machines, ~2 GB on
    # small ones). Under the solver mono engine (the 2026-07-22 default) the
    # JS-hosted self-compile needs ~12 GB — it passes in 12 GB and OOMs below
    # that, so all node-hosted bootstrap stages are pinned to 12 GiB.
    # RAISED to 16 GiB (V8's maximum) on 2026-09-14: under solver+LSS the
    # self-compile's V8 peak is ~11.8 GB and a 12 GiB cap GC-death-spirals
    # (benchmarks/lss-opt.md).
    #
    # Stage 5 therefore turns lambda-set specialization off (ECO_MONO_LSS=0).
    # The solver engine without it is the lightest setting: measured
    # 2026-12-28 with this heap limit, 9.0 GB resident at the peak, while the
    # substitution engine passed 13 GB and was killed (a 29 GB host that ran
    # other builds too). That engine cannot be used here anyway: it loses
    # types, so its programs hold every Maybe in the ordinary form, which the
    # native kernels do not take (invariant MONO_053).
    #
    # Stage 5's only job is to produce a CORRECT native front-end (Stage 6).
    # Its MLIR is less optimized than the solver+LSS default, so nothing
    # shipped is built from it: Stage 7a re-emits the compiler with the native
    # front-end at the default setting, and Stages 7b, 8 and 9a all lower THAT
    # MLIR.
    COMMAND ${_stage5_time_prefix}
        ${CMAKE_COMMAND} -E env ECO_MONO_ENGINE=solver ECO_MONO_LSS=0
        ${NODE_EXECUTABLE} --stack-size=65536 --max-old-space-size=16384 --expose-gc
        bin/eco-boot-2-runner.js make
        --optimize
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-compiler.mlir
        ${ELM_ENTRY}
    BYPRODUCTS ${_stage5_byproducts}
    # Ordering edge: Stage 5 must wait for Stage 4b's JS fixed-point diff so
    # the bootstrap chain runs in the order documented in guides/bootstrap.md.
    # Without this, Ninja is free to start Stage 5 the moment Stage 3's
    # eco-boot-2.js exists, racing past the Stage 4 verification.
    DEPENDS ${ECO_BOOT_2_OUTPUT} ${ECO_BOOT_2_RUNNER_OUTPUT}
        ${ECO_BOOT_VERIFY_STAMP}
        ${ELM_SOURCES} ${KERNEL_SOURCES}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Stage 5: eco-boot-2.js → eco-compiler.mlir (no lambda sets, timed)"
)

add_custom_target(eco-compiler-mlir DEPENDS ${ECO_COMPILER_MLIR})

# ============================================================================
# Stages 6–9 require the native backend (eco-boot-native from
# runtime/src/codegen). Without it (ECO_NATIVE_BACKEND off: the `jvm` preset,
# or ECO_FRONTEND_ONLY, a front-end-only configure — stages 1–5 are pure
# Node/Elm) the backend targets don't exist, and the
# $<TARGET_FILE:eco-boot-native> generator expressions below would be
# configure-time errors — so the whole back half is gated off.
# ============================================================================
if(ECO_NATIVE_BACKEND)

# -- Stage 6: eco-compiler.mlir → eco-compiler (native ELF)
# eco-boot-native is defined in runtime/src/codegen/CMakeLists.txt.
set(ECO_COMPILER_ELF "${BUILD_KERNEL_DIR}/bin/eco-compiler")

add_custom_command(
    OUTPUT ${ECO_COMPILER_ELF}
    COMMAND $<TARGET_FILE:eco-boot-native>
        ${ECO_COMPILER_MLIR}
        -o ${ECO_COMPILER_ELF}
    DEPENDS ${ECO_COMPILER_MLIR} eco-boot-native
    COMMENT "Stage 6: eco-compiler.mlir → eco-compiler (native ELF)"
)

add_custom_target(eco-compiler DEPENDS ${ECO_COMPILER_ELF})

# -- Stage 7a: eco-compiler self-compiles → eco-compiler-boot.mlir
# Front-end MLIR emit wrapped in /usr/bin/time -v, paralleling Stage 5. Runs at
# the compiler's default mono engine (solver + LSS), so this is the optimized
# MLIR: Stage 7b lowers it to eco-compiler-boot and Stage 9a lowers it into
# the unified `eco`.
set(ECO_COMPILER_BOOT_MLIR "${BUILD_KERNEL_DIR}/bin/eco-compiler-boot.mlir")
set(STAGE7A_TIME_LOG       "${BUILD_KERNEL_DIR}/timing-stage7a.txt")

if(GNU_TIME_EXECUTABLE)
    set(_stage7a_time_prefix ${GNU_TIME_EXECUTABLE} -v -o ${STAGE7A_TIME_LOG})
    set(_stage7a_byproducts ${STAGE7A_TIME_LOG})
else()
    set(_stage7a_time_prefix "")
    set(_stage7a_byproducts "")
endif()
# The native stages compile without the front end's caches of an earlier build (the fragment cache and the state file). With
# them, a stage run again would take what it wrote before, and the fixed point would compare a bundle with itself. A build with
# --optimize keeps no caches by default (the setting `incremental`), and so writes no module files either; the file turns the
# two caches off whatever that default is. The compilers that run on Node have no such caches.
set(ECO_CACHES_OFF_CONFIG "${COMPILER_DIR}/cmake/bootstrap/caches-off.json")

add_custom_command(
    OUTPUT ${ECO_COMPILER_BOOT_MLIR}
    COMMAND ${_stage7a_time_prefix}
        ${ECO_COMPILER_ELF} make
        --optimize
        --config ${ECO_CACHES_OFF_CONFIG}
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-compiler-boot.mlir
        ${ELM_ENTRY}
    BYPRODUCTS ${_stage7a_byproducts}
    DEPENDS ${ECO_COMPILER_ELF} ${ELM_SOURCES} ${KERNEL_SOURCES}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Stage 7a: eco-compiler → eco-compiler-boot.mlir (timed)"
)

# -- Stage 7b: eco-compiler-boot.mlir → eco-compiler-boot (native ELF)
# eco-boot-native invocation wrapped in /usr/bin/time -v so the lowering+link
# stats line up next to the Stage 5 and 7a front-end stats in the report.
set(ECO_COMPILER_BOOT_ELF "${BUILD_KERNEL_DIR}/bin/eco-compiler-boot")
set(STAGE7B_TIME_LOG      "${BUILD_KERNEL_DIR}/timing-stage7b.txt")

if(GNU_TIME_EXECUTABLE)
    set(_stage7b_time_prefix ${GNU_TIME_EXECUTABLE} -v -o ${STAGE7B_TIME_LOG})
    set(_stage7b_byproducts ${STAGE7B_TIME_LOG})
else()
    set(_stage7b_time_prefix "")
    set(_stage7b_byproducts "")
endif()
add_custom_command(
    OUTPUT ${ECO_COMPILER_BOOT_ELF}
    COMMAND ${_stage7b_time_prefix}
        $<TARGET_FILE:eco-boot-native>
        ${ECO_COMPILER_BOOT_MLIR}
        -o ${ECO_COMPILER_BOOT_ELF}
    BYPRODUCTS ${_stage7b_byproducts}
    DEPENDS ${ECO_COMPILER_BOOT_MLIR} eco-boot-native
    COMMENT "Stage 7b: eco-compiler-boot.mlir → eco-compiler-boot (native ELF, timed)"
)

add_custom_target(eco-compiler-boot DEPENDS ${ECO_COMPILER_BOOT_ELF})

# -- Stage 8a: eco-compiler-boot self-compiles → eco-compiler-boot-2.mlir
set(ECO_COMPILER_BOOT_2_MLIR "${BUILD_KERNEL_DIR}/bin/eco-compiler-boot-2.mlir")

add_custom_command(
    OUTPUT ${ECO_COMPILER_BOOT_2_MLIR}
    COMMAND ${ECO_COMPILER_BOOT_ELF} make
        --optimize
        --config ${ECO_CACHES_OFF_CONFIG}
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-compiler-boot-2.mlir
        ${ELM_ENTRY}
    DEPENDS ${ECO_COMPILER_BOOT_ELF} ${ELM_SOURCES} ${KERNEL_SOURCES}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Stage 8a: eco-compiler-boot → eco-compiler-boot-2.mlir"
)

# -- Stage 8b: eco-compiler-boot-2.mlir → eco-compiler-boot-2 (native ELF)
set(ECO_COMPILER_BOOT_2_ELF "${BUILD_KERNEL_DIR}/bin/eco-compiler-boot-2")

add_custom_command(
    OUTPUT ${ECO_COMPILER_BOOT_2_ELF}
    COMMAND $<TARGET_FILE:eco-boot-native>
        ${ECO_COMPILER_BOOT_2_MLIR}
        -o ${ECO_COMPILER_BOOT_2_ELF}
    DEPENDS ${ECO_COMPILER_BOOT_2_MLIR} eco-boot-native
    COMMENT "Stage 8b: eco-compiler-boot-2.mlir → eco-compiler-boot-2 (native ELF)"
)

# -- Stage 8c: native fixed-point check (eco-compiler-boot == eco-compiler-boot-2)
#
# On ELF (Linux): compare the linked binaries byte-for-byte. ld.bfd / lld
# produce deterministic output for identical input, so binary equality is
# the strongest form of the fixed-point invariant.
#
# On Mach-O (Darwin) AND PE (Windows): compare the .mlir files instead. ld64
# emits an LC_UUID derived from the linked content's MD5 (deterministic for
# the same content) AND a build-time timestamp in LC_BUILD_VERSION /
# LC_VERSION_MIN_MACOSX (not deterministic without SOURCE_DATE_EPOCH); PE
# carries the same hazard (COFF header TimeDateStamp and friends), so
# lld-link output of identical input is not guaranteed bit-for-bit equal.
# Comparing eco-compiler-boot.mlir vs eco-compiler-boot-2.mlir asserts the
# SAME invariant — Stage 6's binary and Stage 7b's binary produce
# byte-equal MLIR when self-compiling — without depending on linker
# bit-for-bit determinism. The hashed-content path-determinism is the
# property we actually care about for the bootstrap chain; binary
# equality on ELF is an artifact of ELF linker determinism, not a
# stronger semantic requirement.
set(BOOTSTRAP_STAMP "${CMAKE_CURRENT_BINARY_DIR}/bootstrap.stamp")

if(APPLE OR WIN32)
    add_custom_command(
        OUTPUT ${BOOTSTRAP_STAMP}
        COMMAND ${CMAKE_COMMAND} -E compare_files
            ${ECO_COMPILER_BOOT_MLIR} ${ECO_COMPILER_BOOT_2_MLIR}
        COMMAND ${CMAKE_COMMAND} -E touch ${BOOTSTRAP_STAMP}
        DEPENDS ${ECO_COMPILER_BOOT_ELF} ${ECO_COMPILER_BOOT_2_ELF}
                ${ECO_COMPILER_BOOT_MLIR} ${ECO_COMPILER_BOOT_2_MLIR}
        COMMENT "Stage 8c: native fixed-point check (MLIR equality: eco-compiler-boot.mlir == eco-compiler-boot-2.mlir)"
    )
else()
    add_custom_command(
        OUTPUT ${BOOTSTRAP_STAMP}
        COMMAND ${CMAKE_COMMAND} -E compare_files ${ECO_COMPILER_BOOT_ELF} ${ECO_COMPILER_BOOT_2_ELF}
        COMMAND ${CMAKE_COMMAND} -E touch ${BOOTSTRAP_STAMP}
        DEPENDS ${ECO_COMPILER_BOOT_ELF} ${ECO_COMPILER_BOOT_2_ELF}
        COMMENT "Stage 8c: native fixed-point check (eco-compiler-boot == eco-compiler-boot-2)"
    )
endif()

# ============================================================================
# Stage 9: unified `eco` single-file compiler
#
# Stage 9 fuses the front-end (Stage 6's eco-compiler) and the back-end
# (eco-boot-native's lowering+linking pipeline) into one ELF binary. From the
# user's perspective `eco` is a drop-in replacement for `elm make` that also
# accepts extension-less / unknown `--output=` names, which trigger the
# in-process MLIR -> ELF pipeline via the `Eco.NativeDriver.lowerAndLink`
# kernel intrinsic backed by EcoNativeDriverStatic.
#
# Phase 1: build eco-compiler-boot.mlir → eco-stage9.o (eco-boot-native
# --emit=obj). The input is Stage 7a's solver+LSS MLIR — the same MLIR whose
# lowering (Stage 7b) passed the Stage 8c fixed point — NOT Stage 5's
# eco-compiler.mlir without lambda sets, which only exists to build Stage 6.
# → link with EcoEntryStatic + EcoRuntimeStatic + all kernels +
# EcoNativeDriverStatic (under --whole-archive so the strong
# eco_native_lower_and_link symbol is pulled in to satisfy the weak undef
# from EcoKernel_NativeDriver).
# ============================================================================

# -- Stage 9a: lower eco-compiler-boot.mlir (Stage 7a, solver+LSS) to a
#    relocatable object for `eco`.
set(ECO_STAGE9_OBJ "${BUILD_KERNEL_DIR}/bin/eco-stage9.o")

add_custom_command(
    OUTPUT ${ECO_STAGE9_OBJ}
    COMMAND $<TARGET_FILE:eco-boot-native>
        ${ECO_COMPILER_BOOT_MLIR}
        --emit=obj
        --internalize-keep=eco_main,__eco_init_globals
        -o ${ECO_STAGE9_OBJ}
    # Ordering edge: gate Stage 9 on the Stage 8c native fixed-point stamp so
    # that building `eco` first runs the ENTIRE bootstrap chain — every gateway
    # and self-compilation check the `bootstrap` target enforces. Stage 9's own
    # inputs (eco-compiler-boot.mlir + eco-boot-native) are ready at the end
    # of Stage 7a, which would otherwise let Ninja race Stage 9 ahead of
    # Stages 7b–8. ${BOOTSTRAP_STAMP} (Stage 8c) transitively requires Stage 7b's ELF
    # (eco-compiler-boot) AND Stage 8b's ELF (eco-compiler-boot-2) AND the
    # byte-equality diff between them, so depending on it forces the chain
    # through Stages 6, 7, and 8 — and therefore through BOTH fixed-point
    # checks: Stage 4b's JS check (pulled in transitively via Stage 5's
    # eco-boot-verify.stamp dep) and Stage 8c's native check here — before
    # eco-stage9.o is produced. This subsumes the previous Stage-7b-ELF gate.
    DEPENDS ${ECO_COMPILER_BOOT_MLIR} eco-boot-native ${BOOTSTRAP_STAMP}
    COMMENT "Stage 9a: eco-compiler-boot.mlir → eco-stage9.o"
)

# Mark as external so add_executable accepts it as a precompiled source.
set_source_files_properties(${ECO_STAGE9_OBJ} PROPERTIES
    GENERATED TRUE
    EXTERNAL_OBJECT TRUE
)

# -- Stage 9b: link the unified `eco` ELF binary.
#
# Per-module ElmKernel / EcoKernel libs are listed explicitly because the
# umbrella INTERFACE targets don't reliably pull static archives. The link
# line is wrapped in --start-group / --end-group via raw `-Wl,*` strings
# (CMake 3.20 lacks LINK_GROUP). ElmKernel_Utils is whole-archived so its
# Order-singleton registrar (Eco_Kernel_Order_register_gc_roots) is always
# linked — same reason eco-boot.cpp's linkExecutable does it. The
# EcoNativeDriverStatic whole-archive is what makes the strong
# eco_native_lower_and_link symbol present, so the kernel intrinsic's weak
# undef resolves to a working implementation.
# EXCLUDE_FROM_ALL: `eco` transitively depends on eco-stage9.o, which gates on
# the Stage 8c native fixed-point stamp (see Stage 9a above), so its closure is
# now the ENTIRE bootstrap chain — Stages 1–8 plus both fixed-point checks
# (Stage 4b JS, Stage 8c native) — followed by Stage 9. Without
# EXCLUDE_FROM_ALL, every `cmake --build build` (and therefore the `full`
# Gate-A target) would run that whole chain. We want default builds to stop at
# Stage 2 (Gate A's prerequisite); Stage 9 only builds on explicit request via
# `--target eco`, `--target eco-bootstrap`, or `--target bootstrap`.
# Shared link configuration for the unified `eco` binary and its siblings
# (eco-quick for dev iteration; eco-static-link-probe under ECO_STATIC). All
# three want byte-identical link lines; this function is the single source.
#
# Dev Linux links use the discovered LLD with -z notext. Absolute stackmap
# function addresses remain loader-relocated in allocated memory, as in BFD's
# previous DT_TEXTREL output. Release/static builds retain the BFD opt-in/default;
# non-PIE musl links keep the preset linker and need no text relocations.
#
# Static-link extras (see plans/static-link-eco-binary.md):
#   ECO_STATIC && ECO_STATIC_MUSL → Stage B: nothing here. The -static link,
#     libc++ runtime, compiler-rt builtins, and LLVM libunwind all arrive via
#     the preset's global EXE_LINKER_FLAGS, and compiler-rt replaces libgcc so
#     no _Unwind_* collision arises.
#   ECO_STATIC (glibc) → Stage A: pull libstdc++ and libgcc into the binary
#     so the only shared deps left are glibc + the dynamic linker.
#     --allow-multiple-definition resolves the _Unwind_* collision between
#     clang's auto-added libgcc_eh.a (from -static-libgcc) and the explicit
#     LLVM libunwind.a (eco::llvm_libunwind); libunwind.a is earlier in the
#     link line, so its definitions win.
#
# Library list: per-module ElmKernel / EcoKernel libs are listed explicitly
# because the umbrella INTERFACE targets don't reliably pull static archives.
# --start-group / --end-group are raw `-Wl,*` strings (CMake 3.20 lacks
# LINK_GROUP). ElmKernel_Utils is whole-archived so its Order-singleton
# registrar (Eco_Kernel_Order_register_gc_roots) is always linked — same
# reason eco-boot.cpp's linkExecutable does it. EcoNativeDriverStatic is
# wrapped in --whole-archive so its strong eco_native_lower_and_link
# definition reliably overrides the weak stub in EcoEntryStatic regardless
# of the linker's archive policy — lld picks the first archive that
# satisfies an undef, which is the weak stub, and never pulls in the strong
# member otherwise. The handful of extra objects (EcoBackend, EcoPipeline,
# LoweringStats) is the price; none of them ship problematic static
# initializers.
#
# stdc++ + curl/ssl/crypto/zip (dynamic build only): under ECO_STATIC,
# libstdc++.a arrives via the driver's -static-libstdc++ at the right place,
# and curl/ssl/crypto/zip reach the link as transitive PRIVATE deps of
# EcoKernel_Http (pkg-config's Libs.private closure on Debian, or the
# FetchContent libzip target). Adding bare `-lstdc++ -lcurl …` here under
# ECO_STATIC would re-resolve to the .so siblings and defeat the static link.
include(${CMAKE_SOURCE_DIR}/cmake/EcoMuslAllocator.cmake)
function(eco_apply_unified_link target)
    # The in-process JVM lowering (plans/jvm-phase2-08-driver.md): EcoJvmDriverStatic's strong
    # eco_jvm_lower_to_jar must override the weak stub in EcoEntryStatic exactly as
    # EcoNativeDriverStatic's does, so it is force-loaded beside it. Without the JVM backend
    # (ECO_JVM_BACKEND off) the stub stays and `eco make --output=x.jar` reports rc=-1.
    set(_eco_jvm_driver)
    set(_eco_jvm_force_load)
    set(_eco_jvm_wholearchive)
    if(TARGET EcoJvmDriverStatic)
        set(_eco_jvm_driver EcoJvmDriverStatic)
        set(_eco_jvm_force_load "-Wl,-force_load,$<TARGET_FILE:EcoJvmDriverStatic>")
        set(_eco_jvm_wholearchive "/WHOLEARCHIVE:$<TARGET_FILE:EcoJvmDriverStatic>")
    endif()
    # The eco/system kernels (EcoSystem_*): eco does its own file, console,
    # environment and HTTP IO through eco/system (plans/compiler-io-on-eco-system.md),
    # so every module library is linked into eco itself, and eco also passes
    # them to the AOT link of user programs (EcoBootConfig.h).
    set(_eco_system_libs)
    foreach(mod ${ECO_SYSTEM_MODS})
        if(TARGET EcoSystem_${mod})
            list(APPEND _eco_system_libs EcoSystem_${mod})
        endif()
    endforeach()
    # eco/experimental's kernels too (plans/eco-experimental-package.md): eco passes them to the AOT
    # link of user programs alongside eco/system's.
    foreach(mod ${ECO_EXPERIMENTAL_MODS})
        if(TARGET EcoExperimental_${mod})
            list(APPEND _eco_system_libs EcoExperimental_${mod})
        endif()
    endforeach()
    # And the elm-explorations kernels (elm-explorations-kernel/): eco passes them to the AOT link of
    # user programs alongside eco/system's.
    foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
        if(TARGET ElmExplorations_${mod})
            list(APPEND _eco_system_libs ElmExplorations_${mod})
        endif()
    endforeach()
    # And eco/test's (eco-test/package/cpp/): the worker kernel of eco-test, linked into the runner eco builds.
    foreach(mod ${ECO_TEST_MODS})
        if(TARGET EcoTest_${mod})
            list(APPEND _eco_system_libs EcoTest_${mod})
        endif()
    endforeach()

    # eco's own allocator and LLVM libc's memory functions on static musl (shared with eco-run,
    # cmake/EcoMuslAllocator.cmake; plans/eco-run-jit-07-host-binary.md, M17).
    eco_link_musl_memfuncs_and_allocator(${target})

    # The build id names the compiler in the stamp of its caches (Eco.Hash.executableHash, CGEN_118).
    # Without one it hashes its whole file on every build. As for eco-run (runtime/src/jit/EcoRun.cmake),
    # the last --build-id on the line wins over the driver's default.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(${target} PRIVATE "LINKER:--build-id=sha1")
    endif()

    if(APPLE)
        # Darwin link line: ld64 via Apple Clang driver, no group syntax,
        # -force_load instead of --whole-archive, no libgcc/libstdc++/
        # libpthread/libm (libSystem+libc++ from SDK), no allow-multiple-
        # definition (system libunwind has no _Unwind_* collision). Same
        # archive list as the GNU branch below.
        #
        # ld64 is sensitive to archive ORDER for undefined-symbol resolution
        # only on the first scan; circular deps inside the Eco kernel /
        # runtime (EffectRegistry <-> Scheduler, etc.) are resolved by ld64's
        # repeated scan policy without explicit grouping.
        #
        # IMPORTANT: `-Wl,-force_load,$<TARGET_FILE:X>` only injects the
        # archive's file path. It does NOT carry through the target's
        # INTERFACE_LINK_LIBRARIES (e.g. EcoNativeDriverStatic's PUBLIC deps
        # on the static LLVM/MLIR component archives, which is where the
        # backend — LLVMInitializeAArch64* etc. — lives). The bare target
        # names below the force_load lines exist so target_link_libraries
        # walks the INTERFACE graph; ld64 dedupes the duplicate archive
        # path automatically.
        target_link_libraries(${target} PRIVATE
            # Force-load directives: pulls every member regardless of
            # whether a defined-symbol referrer exists.
            #   - EcoEntryStatic: standalone main() in eco_entry.cpp.
            #   - ElmKernel_Utils: Order LT/EQ/GT singleton registrar
            #     (Eco_Kernel_Order_register_gc_roots).
            #   - EcoNativeDriverStatic: its strong eco_native_lower_and_link
            #     must override the weak undef in EcoEntryStatic; ld64's
            #     archive-resolution would otherwise keep the weak stub.
            "-Wl,-force_load,$<TARGET_FILE:EcoEntryStatic>"
            "-Wl,-force_load,$<TARGET_FILE:ElmKernel_Utils>"
            "-Wl,-force_load,$<TARGET_FILE:EcoNativeDriverStatic>"
            ${_eco_jvm_force_load}
            # Same targets listed bare — propagates INTERFACE_LINK_LIBRARIES.
            EcoEntryStatic
            ElmKernel_Utils
            EcoNativeDriverStatic
            ${_eco_jvm_driver}
            # Regular archives — pulled by undefined-symbol resolution AND
            # bring their own INTERFACE deps through CMake.
            EcoRuntimeStatic
            ElmKernel_Basics ElmKernel_Bitwise ElmKernel_Char ElmKernel_String
            ElmKernel_List ElmKernel_JsArray ElmKernel_Debug ElmKernel_Scheduler
            ElmKernel_Platform ElmKernel_Process ElmKernel_VirtualDom ElmKernel_Json
            ElmKernel_Browser ElmKernel_Bytes ElmKernel_File ElmKernel_Http
            ElmKernel_Parser ElmKernel_Regex ElmKernel_Time ElmKernel_Url
            ElmKernel_EffectRegistry
            EcoKernel_MVar EcoKernel_Hash EcoKernel_NativeDriver EcoKernel_GC
            EcoKernel_Crash
            ${_eco_system_libs}
            # Vendored libzip (FetchContent target) + brew openssl@3 statics.
            # Both not in the SDK; mirrored from the AOT link in
            # runtime/src/codegen/EcoNativeDriver.cpp::linkExecutableDarwin.
            "$<TARGET_FILE:zip>"
            "${ECO_DARWIN_LIBSSL_A}"
            "${ECO_DARWIN_LIBCRYPTO_A}"
            # System libs from the SDK. libSystem is implicit; libc++ /
            # libcurl / libz come in via short -l names.
            c++ curl z
            # System libunwind on Darwin (= LLVM libunwind upstream).
            # cmake/LLVMLibunwind.cmake short-circuits to an empty interface
            # target on APPLE, so this line is effectively a no-op but kept
            # for symmetry with the GNU branch below.
            eco::llvm_libunwind
        )

        # Strip symbols on Release builds. ld64's `-S` removes the symbol
        # table from the executable (keeps the link-time __LINKEDIT debug
        # section). On RelWithDebInfo we keep symbols for crash backtraces.
        if(CMAKE_BUILD_TYPE STREQUAL "Release")
            target_link_options(${target} PRIVATE LINKER:-S)
        endif()
        return()
    endif()

    if(WIN32)
        # Win64 unified link: lld-link (MSVC ABI) via the CMake link driver.
        # /MT static CRT comes from CMAKE_MSVC_RUNTIME_LIBRARY (win-build
        # preset). This mirrors linkExecutableWindows (the AOT link) in
        # runtime/src/codegen/EcoNativeDriver.cpp — NOT the GNU branch below
        # (no -Wl group syntax, no -fuse-ld, no pthread/m/stdc++/ssl/crypto).
        #
        # /WHOLEARCHIVE: is the MSVC equivalent of ld64 -force_load /
        # GNU --whole-archive: pull every member so the strong
        # eco_native_lower_and_link in EcoNativeDriverStatic overrides the weak
        # stub in EcoEntryStatic, and ElmKernel_Utils' Order singleton
        # registrar survives. /INCREMENTAL:NO is mandatory (E-W1): incremental
        # linking inserts e9-jmp thunks at .text start that would make the GC
        # stackmap fnAddresses miss the real entry points.
        target_link_options(${target} PRIVATE
            /INCREMENTAL:NO
            "/WHOLEARCHIVE:$<TARGET_FILE:EcoEntryStatic>"
            "/WHOLEARCHIVE:$<TARGET_FILE:ElmKernel_Utils>"
            "/WHOLEARCHIVE:$<TARGET_FILE:EcoNativeDriverStatic>"
            ${_eco_jvm_wholearchive})
        target_link_libraries(${target} PRIVATE
            # Bare targets propagate INTERFACE_LINK_LIBRARIES; the
            # /WHOLEARCHIVE: directives above carry the force-load semantics.
            EcoEntryStatic
            ElmKernel_Utils
            EcoNativeDriverStatic
            ${_eco_jvm_driver}
            EcoRuntimeStatic
            ElmKernel_Basics ElmKernel_Bitwise ElmKernel_Char ElmKernel_String
            ElmKernel_List ElmKernel_JsArray ElmKernel_Debug ElmKernel_Scheduler
            ElmKernel_Platform ElmKernel_Process ElmKernel_VirtualDom ElmKernel_Json
            ElmKernel_Browser ElmKernel_Bytes ElmKernel_File ElmKernel_Http
            ElmKernel_Parser ElmKernel_Regex ElmKernel_Time ElmKernel_Url
            ElmKernel_EffectRegistry
            EcoKernel_MVar EcoKernel_Hash EcoKernel_NativeDriver EcoKernel_GC
            EcoKernel_Crash
            ${_eco_system_libs}
            # Vendored statics: libcurl (schannel TLS), libzip, zlib. No
            # OpenSSL on Windows (SHA via BCrypt). Same set as the AOT link.
            libcurl_static zip zlibstatic
            # Windows SDK import libs (kernel32 implicit; rest pulled by
            # schannel TLS + BCrypt + sockets).
            kernel32 user32 ws2_32 crypt32 bcrypt secur32 advapi32)
        return()
    endif()

    if(ECO_LINK_WITH_BFD)
        target_link_options(${target} PRIVATE -fuse-ld=bfd)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ECO_STATIC_MUSL)
        # Absolute stackmap function addresses need loader relocations in PIE,
        # exactly as BFD's DT_TEXTREL output. Do not weaken stackmap retention.
        target_link_options(${target} PRIVATE "-fuse-ld=${ECO_SYSTEM_LD}" -Wl,-z,notext)
    endif()

    if(ECO_STATIC AND NOT ECO_STATIC_MUSL)
        target_link_options(${target} PRIVATE
            -static-libstdc++ -static-libgcc
            -Wl,--allow-multiple-definition)
    endif()

    target_link_libraries(${target} PRIVATE
        "-Wl,--start-group"
        EcoEntryStatic
        EcoRuntimeStatic
        "-Wl,--whole-archive"
        ElmKernel_Utils
        "-Wl,--no-whole-archive"
        ElmKernel_Basics ElmKernel_Bitwise ElmKernel_Char ElmKernel_String
        ElmKernel_List ElmKernel_JsArray ElmKernel_Debug ElmKernel_Scheduler
        ElmKernel_Platform ElmKernel_Process ElmKernel_VirtualDom ElmKernel_Json
        ElmKernel_Browser ElmKernel_Bytes ElmKernel_File ElmKernel_Http
        ElmKernel_Parser ElmKernel_Regex ElmKernel_Time ElmKernel_Url
        ElmKernel_EffectRegistry
        EcoKernel_MVar EcoKernel_Hash EcoKernel_NativeDriver EcoKernel_GC
        EcoKernel_Crash
        ${_eco_system_libs}
        # --whole-archive forces every object in EcoNativeDriverStatic into
        # the link so the strong eco_native_lower_and_link overrides the weak
        # stub in EcoEntryStatic. Required for lld (ECO_STATIC_MUSL preset),
        # whose archive-resolution policy keeps the first-found weak symbol
        # and never pulls the strong member; bfd happens to prefer strong
        # over weak from later archives in the group, but that's not portable.
        "-Wl,--whole-archive"
        EcoNativeDriverStatic
        ${_eco_jvm_driver}
        "-Wl,--no-whole-archive"
        "-Wl,--end-group"
        pthread m
        eco::llvm_libunwind
    )

    if(NOT ECO_STATIC)
        target_link_libraries(${target} PRIVATE stdc++ curl ssl crypto zip)
    endif()

    # Strip symbols from the release binary. The dev presets keep debug
    # info to support post-mortem investigation, but a shipped `eco` and
    # AOT outputs built under it should be as small as practical.
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        target_link_options(${target} PRIVATE LINKER:--strip-all)
    endif()
endfunction()

add_executable(eco EXCLUDE_FROM_ALL ${ECO_STAGE9_OBJ})
set_target_properties(eco PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${BUILD_KERNEL_DIR}/bin"
)
eco_apply_unified_link(eco)

# Stage C: install the eco binary alongside the lib/eco-runtime/ tree
# rooted in runtime/src/codegen/CMakeLists.txt. Bundle scope is MUSL-only.
# COMPONENT Bundle isolates this install rule from MLIR/FetchContent's
# auto-generated install rules — see the matching comment in the top-level
# CMakeLists.txt.
if(ECO_STATIC_MUSL AND ECO_BUNDLE_EXE_NAME STREQUAL "eco")
    install(TARGETS eco RUNTIME DESTINATION bin COMPONENT Bundle)
elseif(ECO_STATIC_MUSL)
    # Another name (ECO_BUNDLE_EXE_NAME, eco-jvm in the release-jvm bundle). install(TARGETS)
    # cannot rename, and CPack strips only what install(TARGETS) installs, so the strip is here.
    install(PROGRAMS $<TARGET_FILE:eco> DESTINATION bin RENAME ${ECO_BUNDLE_EXE_NAME}
            COMPONENT Bundle)
    install(CODE "execute_process(COMMAND \"${CMAKE_STRIP}\" -s
                      \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/${ECO_BUNDLE_EXE_NAME}\"
                      RESULT_VARIABLE _rc)
                  if(NOT _rc EQUAL 0)
                      message(FATAL_ERROR \"strip of bin/${ECO_BUNDLE_EXE_NAME} failed\")
                  endif()" COMPONENT Bundle)
elseif(APPLE)
    # M4 Darwin bundle: install Stage 9's unified eco binary under bin/eco
    # next to the project archives at lib/eco-runtime/project/. Same shape
    # as the Linux Stage C rule above, just gated on BundleDarwin so it
    # joins the rest of the Darwin install rules in the top-level
    # CMakeLists.txt (lib/eco-runtime/project/*.a, kernel sources, etc.).
    install(TARGETS eco RUNTIME DESTINATION bin COMPONENT BundleDarwin)
elseif(WIN32)
    # W4 Windows bundle: install Stage 9's unified eco.exe under bin/eco.exe
    # next to lib/eco-runtime/project/*.lib. Same shape as the Darwin rule
    # above, just gated on BundleWindows so it joins the rest of the
    # Windows install rules in the top-level CMakeLists.txt
    # (lib/eco-runtime/project/*.lib, kernel sources, examples). The eco
    # target is EXCLUDE_FROM_ALL so win-aot.yml must `cmake --build build
    # --target eco` before invoking `--target package`.
    install(TARGETS eco RUNTIME DESTINATION bin COMPONENT BundleWindows)
endif()

# eco-run beside eco (index 3.4; plans/eco-run-jit-15-tooling-and-release.md D10; SYS_012).
# install(PROGRAMS), so CPack's strip does not remove the two GDB JIT symbols the Release
# POST_BUILD strip kept (runtime/src/jit/EcoRun.cmake). On Windows eco-run.exe, unverified (master
# ruling M31 U2).
if(TARGET eco-run AND ECO_STATIC_MUSL AND NOT ECO_BUNDLE_TOOLS)
    # No eco-run in this bundle (ECO_BUNDLE_TOOLS OFF: the release-jvm bundle).
elseif(TARGET eco-run AND ECO_STATIC_MUSL)
    install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT Bundle)
elseif(TARGET eco-run AND APPLE)
    install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT BundleDarwin)
elseif(TARGET eco-run AND WIN32)
    install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT BundleWindows)
endif()

# -- Stage 9a (quick) + eco-quick: dev-iteration sibling of `eco`.
#
# Same MLIR → .o lowering and same link line as `eco`, but the
# eco-stage9-quick.o custom-command deliberately drops the BOOTSTRAP_STAMP
# gate. eco-compiler-boot.mlir is invariant under C++ edits (Stage 7a's
# product of the Elm sources), so once it exists from a prior successful
# bootstrap we can re-link the unified binary against modified runtime /
# kernel C++ without re-running Stages 6–8. Built explicitly via
# `--target eco-quick`. Use `--target eco` for the production binary that
# enforces the full bootstrap chain.
set(ECO_STAGE9_QUICK_OBJ "${BUILD_KERNEL_DIR}/bin/eco-stage9-quick.o")

add_custom_command(
    OUTPUT ${ECO_STAGE9_QUICK_OBJ}
    COMMAND $<TARGET_FILE:eco-boot-native>
        ${ECO_COMPILER_BOOT_MLIR}
        --emit=obj
        --internalize-keep=eco_main,__eco_init_globals
        -o ${ECO_STAGE9_QUICK_OBJ}
    # ECO_COMPILER_BOOT_MLIR is deliberately NOT in DEPENDS — eco-quick is a
    # dev-iteration target and any dep edge that makes ninja rebuild the
    # MLIR would cascade through Stages 2–7a on every CMakeLists touch
    # (auto-reconfigure bumps runner-script mtimes). The MLIR is still read
    # as an input at command time; if it does not exist eco-boot-native
    # surfaces a clear error. Users edit Elm sources by running
    # `--target bootstrap` to refresh the MLIR, then iterate on C++ via
    # `--target eco-quick`.
    DEPENDS eco-boot-native
    COMMENT "Stage 9a (quick): eco-compiler-boot.mlir → eco-stage9-quick.o"
)
set_source_files_properties(${ECO_STAGE9_QUICK_OBJ} PROPERTIES
    GENERATED TRUE
    EXTERNAL_OBJECT TRUE
)

add_executable(eco-quick EXCLUDE_FROM_ALL ${ECO_STAGE9_QUICK_OBJ})
set_target_properties(eco-quick PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${BUILD_KERNEL_DIR}/bin"
)
eco_apply_unified_link(eco-quick)

# `eco run` starts eco-run (plans/eco-run-jit-09-cli.md); building eco builds it too, so the
# build-tree path baked into EcoBootConfig.h exists.
if(TARGET eco-run)
    add_dependencies(eco eco-run)
    add_dependencies(eco-quick eco-run)
endif()

# `eco make --output=x.jar` with the native compiler (plans/jvm-phase2-08-driver.md, T-DRIVER host 2):
# test/scripts/check-eco-jar-output.sh against `eco` (run-eco-jar-output-tests) or the dev-iteration
# `eco-quick` (run-eco-quick-jar-output-tests). Not part of full: `eco` needs the whole bootstrap.
if(NOT WIN32 AND TARGET eco-jvmc AND TARGET jvm-runtime)
    foreach(_eco_bin eco eco-quick)
        if(_eco_bin STREQUAL "eco")
            set(_eco_jar_target run-eco-jar-output-tests)
        else()
            set(_eco_jar_target run-eco-quick-jar-output-tests)
        endif()
        add_custom_target(${_eco_jar_target}
            COMMAND ${CMAKE_COMMAND} -E env ECO_JAVA=${ECO_JAVA}
                sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-jar-output.sh
                ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:${_eco_bin}>
            DEPENDS ${_eco_bin} guida eco-jvmc jvm-runtime jvm-jdk
            COMMENT "Running eco make --output=x.jar with the native ${_eco_bin}"
            USES_TERMINAL
        )
    endforeach()
endif()

# Static-link probe (Stage A verification). Same kernel + runtime dep tree
# as `eco` but with a trivial main() instead of the MLIR-generated Stage-9
# object. Lets us exercise the static link path (ldd / readelf) without
# running the Elm bootstrap chain. EXCLUDE_FROM_ALL — default builds skip
# it; built explicitly via `--target eco-static-link-probe`.
if(ECO_STATIC)
    add_executable(eco-static-link-probe EXCLUDE_FROM_ALL
        ${CMAKE_CURRENT_BINARY_DIR}/static_link_probe.cpp
    )
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/static_link_probe.cpp
        "int main() { return 0; }\n")
    set_target_properties(eco-static-link-probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${BUILD_KERNEL_DIR}/bin"
    )
    eco_apply_unified_link(eco-static-link-probe)
endif()

set(ECO_STAGE9_OUTPUT "${BUILD_KERNEL_DIR}/bin/eco")
add_custom_target(eco-bootstrap DEPENDS eco)

# -- Stage 9b: eco self-compiles to a second binary (eco-2).
#
# Have `eco` compile its own front-end source through its in-process
# NativeDriver to a second binary. This proves the unified `eco` can
# self-host: drive the front-end, lower the MLIR, and link an ELF.
#
# There is deliberately NO eco == eco-2 byte-equality check. Only `eco` itself
# embeds the LLVM/MLIR lowering back-end (the strong eco_native_lower_and_link
# from EcoNativeDriverStatic). Programs `eco` produces — including eco-2 — are
# ordinary AOT binaries: the kernel intrinsic resolves to the weak stub and no
# back-end is linked in. So eco (~226 MB, ~165k llvm::/mlir:: symbols) and
# eco-2 (~73 MB, none) differ by construction. A successful Stage 9b
# self-compile is the success criterion for the unified binary.
set(ECO_STAGE9_2_OUTPUT "${BUILD_KERNEL_DIR}/bin/eco-2")

add_custom_command(
    OUTPUT ${ECO_STAGE9_2_OUTPUT}
    COMMAND ${CMAKE_COMMAND} -E env "NODE_OPTIONS=--max-old-space-size=16384"
        ${ECO_STAGE9_OUTPUT} make
        --optimize
        --config ${ECO_CACHES_OFF_CONFIG}
        --kernel-package eco/compiler
        --local-package eco/kernel=${COMPILER_DIR}/../eco-kernel
        --local-package eco/system=${ECO_SYSTEM_DIR}
        --output=bin/eco-2
        ${ELM_ENTRY}
    DEPENDS ${ECO_STAGE9_OUTPUT} ${ELM_SOURCES} ${KERNEL_SOURCES}
    WORKING_DIRECTORY ${BUILD_KERNEL_DIR}
    COMMENT "Stage 9b: eco → eco-2 (in-process MLIR -> ELF via NativeDriver)"
)

# `eco-verify` now just drives the Stage 9b self-compile (eco → eco-2); see the
# note above for why there is no eco == eco-2 equality check.
add_custom_target(eco-verify DEPENDS ${ECO_STAGE9_2_OUTPUT})

# ============================================================================
# MLIR-pipeline compile-timing report
#
# Stages 5, 7a, and 7b each leave a `/usr/bin/time -v` log behind. The script
# pairs each log with the stage's output file (the resulting .mlir text or
# native ELF) and prints a side-by-side comparison table. The arg shape is
#   <title> <label> <time-log> <output-file> [...]
# so adding/removing columns is just an arg-list edit on the caller side.
# ============================================================================
set(MLIR_TIMING_SCRIPT "${COMPILER_DIR}/cmake/print-mlir-timings.py")
set(MLIR_TIMING_ARGS
    "MLIR pipeline compile timings"
    "Stage 5 (JS → MLIR)"   ${STAGE5_TIME_LOG}  ${ECO_COMPILER_MLIR}
    "Stage 7a (ELF → MLIR)" ${STAGE7A_TIME_LOG} ${ECO_COMPILER_BOOT_MLIR}
    "Stage 7b (MLIR → ELF)" ${STAGE7B_TIME_LOG} ${ECO_COMPILER_BOOT_ELF}
)

# Standalone target — prints whatever timing data is currently on disk. Safe
# to invoke before any stage has run; missing data renders as '-'. Useful
# after partial builds (e.g. `--target eco-compiler-mlir`) to see Stage 5 in
# isolation.
add_custom_target(mlir-timing-report
    COMMAND ${PYTHON3_EXECUTABLE} ${MLIR_TIMING_SCRIPT} ${MLIR_TIMING_ARGS}
    COMMENT "MLIR pipeline compile-timing report"
    VERBATIM
)

# incremental-build: the compiler built by itself after an edit, with the front end's caches of the build before, must be the one
# that a clean build makes, one with no eco-stuff folder and without caches (test/scripts/check-incremental-build.py). The stages above build without them, so
# `bootstrap` runs this with one edit. INCREMENTAL_ARGS passes options on, as in
# `INCREMENTAL_ARGS="--edits all" cmake --build build --target incremental-build`.
set(_bootstrap_incremental)
if(NOT WIN32)
    set(_incremental_build ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scripts/check-incremental-build.py
        --require-build-id --kernel-project ${BUILD_KERNEL_DIR})
    add_custom_target(incremental-build
        COMMAND ${_incremental_build} --eco $<TARGET_FILE:eco> --out ${CMAKE_BINARY_DIR}/test/incremental-build $$INCREMENTAL_ARGS
        USES_TERMINAL
        COMMENT "Running the incremental build gate (the compiler after an edit, with the caches)"
    )
    set(_bootstrap_incremental COMMAND ${_incremental_build} --eco $<TARGET_FILE:eco> --out ${CMAKE_BINARY_DIR}/test/incremental-build-bootstrap)
endif()

# run-eco-run-cli-tests: `eco run` through the bootstrapped native eco (Stage 9) and eco-run
# (test/scripts/check-eco-run-cli.sh, plans/eco-run-jit-09-cli.md). Not in `full`: building eco
# runs the bootstrap chain, so this target does not depend on eco; `bootstrap` runs it as its
# last step. ECO_RUN_CLI_ECO=<path> tests another eco (eco-quick).
set(_bootstrap_eco_run_cli)
if(NOT WIN32 AND TARGET eco-run)
    add_custom_target(run-eco-run-cli-tests
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-cli.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run> $<TARGET_FILE:eco>
        DEPENDS eco-run
        COMMENT "Running the eco run command-line checks (native eco)"
        USES_TERMINAL)
    set(_bootstrap_eco_run_cli
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-cli-tests)
endif()

# Aggregate: run the full bootstrap chain with the two fixed-point checks
# (Stage 4b JS, Stage 8c native intermediate) plus the Stage 9b unified-eco
# self-compile, then print the MLIR-pipeline timing table, then run
# `run-eco-run-cli-tests` (the one test step of `bootstrap`;
# plans/eco-run-jit-09-cli.md).
add_custom_target(bootstrap
    COMMAND ${PYTHON3_EXECUTABLE} ${MLIR_TIMING_SCRIPT} ${MLIR_TIMING_ARGS}
    ${_bootstrap_incremental}
    ${_bootstrap_eco_run_cli}
    DEPENDS ${ECO_BOOT_VERIFY_STAMP}
        ${BOOTSTRAP_STAMP}
        ${ECO_STAGE9_2_OUTPUT}
    VERBATIM
)

endif() # ECO_NATIVE_BACKEND (Stages 6-9)

# Bootstrap outputs (${BUILD_XHR_DIR}/bin/, ${BUILD_KERNEL_DIR}/bin/,
# elm-stuff/, eco-stuff/) now live entirely under ${CMAKE_BINARY_DIR}. The
# add_custom_command OUTPUTs are ninja-tracked so `ninja clean` removes the
# generated *.js / *.mlir / native executables.
#
# build-kernel/eco-stuff/ is ALSO registered for clean below. Without this,
# `cmake --build build --target full` (which does ninja clean + rebuild)
# wipes build-kernel/bin/ but leaves eco-stuff/ behind — the next Stage 2
# build then mixes the freshly rebuilt guida.js against the prior run's
# cached .eci/.eco/.ecot artifacts and crashes with "Map.! given key is not
# an element in the map" via Eco.Crash.crash.
# Cleaning eco-stuff/ along with bin/ keeps the bootstrap chain re-runnable
# after `--target full` at the cost of re-doing a clean cache from scratch.
# (build-xhr/elm-stuff/ is left alone — Stage 1 uses stock Elm, whose cache
# format is far more stable.)
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES
    "${BUILD_KERNEL_DIR}/eco-stuff"
)

# The compiler's self-build on the JVM (jvm-bootstrap and its steps; plans/jvm-phase2-09-bootstrap.md),
# beside the native bootstrap above.
if(ECO_JVM_BACKEND)
    include(${COMPILER_DIR}/cmake/JvmBootstrap.cmake)
endif()

# eco-elm-tests (the project build/compiler/build-eco-tests is set up above, before Step 2), here because it
# needs the `eco` target.
if(TARGET eco)
    add_custom_target(eco-elm-tests
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-test-pipeline-production.sh ${CMAKE_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND} -DSOURCE=${COMPILER_DIR}/tests -DDEST=${BUILD_ECO_TESTS_DIR}/tests
            "-DEXCLUDE=${ECO_ELM_TESTS_EXCLUDED}"
            -P ${COMPILER_DIR}/cmake/bootstrap/build-eco-tests/sync-tests.cmake
        COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/run-eco-elm-tests.py
            --eco-test $<TARGET_FILE:eco-test> --project ${BUILD_ECO_TESTS_DIR} --compiler $<TARGET_FILE:eco>
            --local-package eco/kernel=${ECO_KERNEL_DIR}
            --local-package eco/system=${ECO_SYSTEM_DIR}
            --fuzz 1 --workers ${ECO_ELM_TESTS_WORKERS} --heavy-per-chunk ${ECO_ELM_TESTS_HEAVY_PER_CHUNK}
        DEPENDS eco eco-test
        WORKING_DIRECTORY ${COMPILER_DIR}
        COMMENT "Running the compiler's elm-test suite under eco-test, natively (build-eco-tests)"
        USES_TERMINAL
        VERBATIM
    )
endif()

# The native compile-error gate (plans/eco-0.3.0-elm-exp-issue-fixes.md F1): the E2E harness's
# test/elm-compile-errors programs, compiled by the bootstrapped native `eco` instead of Stage 1
# (ECO_E2E_COMPILER, test/ElmE2ETestBase.hpp). Each must be rejected with its CHECK'd report title. Like
# eco-elm-tests it depends on `eco`, so building it builds the bootstrap when that is stale; not part of
# `check` or `full`. TEST_FILTER narrows it further to the programs whose file names start with it
# (TEST_FILTER=InfiniteType):
#   cmake --build build --target native-compile-errors
if(TARGET eco AND TARGET test)
    add_custom_target(native-compile-errors
        COMMAND ${CMAKE_COMMAND} -E env ECO_E2E_COMPILER=$<TARGET_FILE:eco>
            sh -c "${CMAKE_BINARY_DIR}/test/test --filter \"elm-compile-errors/$\${TEST_FILTER}\""
        DEPENDS eco test
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Native compile-error gate: test/elm-compile-errors compiled by the native eco"
        USES_TERMINAL
    )
endif()
