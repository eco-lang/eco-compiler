# eco-test: the test runner (plans/eco-0.3.0-elm-explorations.md, Part 3; front end:
# plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md).
#
#   eco-test        the C++ tool: elm-test-rs's command line, the build of the tests, the supervisor (11).
#                   In ALL; it needs neither LLVM nor the JVM, only the header-only Spawn/PlatformPaths/JsonTape
#                   code and runtime/src/platform/Spawn.cpp.
#   eco-test-unit   its C++ unit tests (not in ALL): `cmake --build build --target eco-test-unit`, then
#                   `build/eco-test/eco-test-unit [filter]`; the supervisor's tests start eco-test-fake-worker.
#   eco-test-fake-worker  a worker with no Elm that speaks the protocol (tests/unit/FakeWorker.cpp; not in ALL).
#
# Sources are listed explicitly: CMake globs at configure time, so a new file would not be built until a
# reconfigure. The package eco/test (package/) and its kernel are plan 10's: the C++ library EcoTest_TestRunner
# and the Java root are defined by package/cpp/CMakeLists.txt, which the root CMakeLists.txt adds with the other
# kernel folders (before the compiler and the runtime jar, so this directory, added after the compiler, cannot).

# The templates, compiled in as string constants (cmake/EmbedText.cmake), so that eco-test needs no file of its
# own at run time.
set(ECO_TEST_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(ECO_TEST_EMBEDDED)
foreach(_pair "Runner.elm:RunnerTemplate:kRunnerTemplate" "Tests.elm:TestsTemplate:kTestsTemplate")
    string(REPLACE ":" ";" _parts "${_pair}")
    list(GET _parts 0 _input)
    list(GET _parts 1 _header)
    list(GET _parts 2 _name)
    add_custom_command(
        OUTPUT ${ECO_TEST_GENERATED_DIR}/${_header}.hpp
        COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/templates/${_input}
                -DOUTPUT=${ECO_TEST_GENERATED_DIR}/${_header}.hpp -DNAME=${_name}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedText.cmake
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/templates/${_input} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedText.cmake
        COMMENT "Embedding eco-test/templates/${_input}"
        VERBATIM)
    list(APPEND ECO_TEST_EMBEDDED ${ECO_TEST_GENERATED_DIR}/${_header}.hpp)
endforeach()

# The tool's sources, shared by the tool and the unit tests: the front end (plan 09) and the supervisor, the result
# stream and the reporters (plan 11).
set(ECO_TEST_CORE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Cli.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Project.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Discover.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Generate.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Compile.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/FrontEnd.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Watch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/MappedFile.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/WorkerIo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Results.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Report.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReportConsole.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReportConsoleDebug.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReportJson.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReportJunit.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReportExercism.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ExternalSort.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Supervisor.cpp
    ${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp
    ${CMAKE_SOURCE_DIR}/runtime/src/platform/SignalReserve.cpp
    ${ECO_TEST_EMBEDDED}
)

# posix_spawn_file_actions_addchdir_np, as runtime/src/codegen/CMakeLists.txt checks it for the runtime
# libraries (plans/spawn-not-fork.md); without it Spawn.cpp runs the child through /bin/sh to cd.
if(NOT WIN32)
    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(posix_spawn_file_actions_addchdir_np "spawn.h" ECO_SPAWN_HAVE_ADDCHDIR_NP)
    if(ECO_SPAWN_HAVE_ADDCHDIR_NP)
        set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp
            PROPERTIES COMPILE_DEFINITIONS ECO_SPAWN_HAVE_ADDCHDIR_NP=1)
    endif()
endif()

file(STRINGS ${CMAKE_SOURCE_DIR}/version.txt ECO_TEST_VERSION LIMIT_COUNT 1)

# Applies the settings every eco-test target shares.
function(eco_test_configure target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    # eco-test/src first: elm-kernel/src/json has a JsonWrite.hpp of its own, so JsonTape is included as
    # "json/JsonTape.hpp" from elm-kernel/src.
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${ECO_TEST_GENERATED_DIR}
        ${CMAKE_SOURCE_DIR}/runtime/src
        ${CMAKE_SOURCE_DIR}/elm-kernel/src)
    target_compile_definitions(${target} PRIVATE
        ECO_TEST_VERSION="${ECO_TEST_VERSION}"
        ECO_TEST_DEV_PACKAGE="${CMAKE_CURRENT_SOURCE_DIR}/package")
    # The build tree's eco, when this configuration has the target (the jvm and native presets do; a
    # front-end-only configuration may not).
    if(TARGET eco)
        target_compile_definitions(${target} PRIVATE ECO_TEST_DEV_ECO="$<TARGET_FILE:eco>")
    endif()
    # The build tree's JDK and runtime jar, for JVM workers when neither $ECO_TEST_JAVA nor $ECO_TEST_RUNTIME_JAR is
    # set (Supervisor.cpp workerCommand; used only when the files exist).
    target_compile_definitions(${target} PRIVATE
        ECO_TEST_DEV_JAVA="${CMAKE_BINARY_DIR}/toolchain/jdk/bin/java"
        ECO_TEST_DEV_RUNTIME_JAR="${CMAKE_BINARY_DIR}/jvm/eco-runtime.jar")
    find_package(Threads REQUIRED)
    target_link_libraries(${target} PRIVATE Threads::Threads)
endfunction()

add_executable(eco-test ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp ${ECO_TEST_CORE_SOURCES})
eco_test_configure(eco-test)

# A worker that speaks the protocol with no Elm (plan 11 step 7): the supervisor's unit tests drive it, and
# plan 12's scale step runs it at 10^8 tests. Not in ALL.
add_executable(eco-test-fake-worker EXCLUDE_FROM_ALL
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/FakeWorker.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/MappedFile.cpp)
eco_test_configure(eco-test-fake-worker)

add_executable(eco-test-unit EXCLUDE_FROM_ALL
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/UnitMain.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/CliTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/ProjectTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/DiscoverTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/ReportTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/SupervisorTest.cpp
    ${ECO_TEST_CORE_SOURCES})
eco_test_configure(eco-test-unit)
target_include_directories(eco-test-unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
# The supervisor tests start the fake worker; its --fixture mode plays the results of tests/unit/fixture/.
add_dependencies(eco-test-unit eco-test-fake-worker)
target_compile_definitions(eco-test-unit PRIVATE
    ECO_TEST_FAKE_WORKER="$<TARGET_FILE:eco-test-fake-worker>"
    ECO_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/fixture")

# Installs eco-test and the eco/test package into a bundle, under `component` (Bundle, BundleDarwin or
# BundleWindows): bin/eco-test next to bin/eco (`eco test` looks for it there), and the package's Elm sources
# at share/eco/test/package, where eco finds bundled packages (Builder.Stuff.bundledPackages) and eco-test
# finds the package (FrontEnd.cpp, findTestPackage). The package filter is experimental-kernel's, also
# leaving out the package's C++ kernel (cpp/, shipped as a library by plan 10) and its own test project
# (tests/). Called from the root CMakeLists.txt's bundle sections.
function(eco_test_install_bundle component)
    install(TARGETS eco-test RUNTIME DESTINATION bin COMPONENT ${component})
    # The package is plan 10's; until it exists the bundle has no eco/test, and eco-test reports that it
    # cannot find it.
    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/eco-test/package/elm.json)
        message(WARNING "eco-test/package/elm.json does not exist: the bundle will not contain eco/test")
        return()
    endif()
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/eco-test/package/
            DESTINATION share/eco/test/package
            COMPONENT ${component}
            FILES_MATCHING
                PATTERN "elm.json"
                PATTERN "*.elm"
                PATTERN "*.js"
                PATTERN "artifacts.dat"
                PATTERN "typed-artifacts.dat"
                PATTERN "docs.json"
                # The package's licence, and those of the vendored elm-test-runner modules (src/Eco/Test/Internal/,
                # README.md): BSD-3-Clause asks that they go with every copy.
                PATTERN "LICENSE"
                PATTERN "LICENSE_*"
                PATTERN "README.md"
                REGEX "/elm-stuff(/|$)" EXCLUDE
                REGEX "/jvm(/|$)" EXCLUDE
                REGEX "/node_modules(/|$)" EXCLUDE
                REGEX "/scripts(/|$)" EXCLUDE
                REGEX "/\\.docs-package(/|$)" EXCLUDE
                REGEX "/cpp(/|$)" EXCLUDE
                REGEX "/tests(/|$)" EXCLUDE)
endfunction()

# The compatibility corpus (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 1-2, 6):
# tests/compat/compare.py runs elm-test-rs (the fetched 3.0.1) and eco-test on each project of tests/compat/ and
# compares their normalised JSON reports and exit codes, then runs the Tensor property suite
# (test/eco-elm-explorations) on eco-test alone. These targets use the build tree's native `eco` (so building them
# builds the bootstrap when it is stale); `full` and `full-jvm` run the same script with
# tests/supervisor/stage1-eco.sh instead, so that they never start the bootstrap. TEST_FILTER (comma-separated
# substrings of project names: `passing`, `fuzz`, `tensor`, ...) selects projects, as for run-js-e2e.
#   cmake --build build --target eco-test-compat          (native workers)
#   cmake --build build --target eco-test-compat-js       (node workers; dev-mode runners, M13)
#   cmake --build build --target eco-test-compat-jvm      (JVM workers)
set(ECO_TEST_COMPAT_ARGS
    --build ${CMAKE_BINARY_DIR}
    --eco-test $<TARGET_FILE:eco-test>
    --elm-test-rs ${ELM_TEST_RS_EXECUTABLE}
    --elm ${ELM_EXECUTABLE}
    --local-package eco/system=${CMAKE_SOURCE_DIR}/system-kernel
    --local-package eco/experimental=${CMAKE_SOURCE_DIR}/experimental-kernel)
set(ECO_TEST_COMPAT_ARGS ${ECO_TEST_COMPAT_ARGS} PARENT_SCOPE)
if(TARGET eco AND NOT WIN32)
    add_custom_target(eco-test-compat
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compat/compare.py --target native
            --compiler $<TARGET_FILE:eco> ${ECO_TEST_COMPAT_ARGS}
        DEPENDS eco eco-test
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "eco-test compatibility corpus against elm-test-rs, native workers"
        USES_TERMINAL
        VERBATIM)
    add_custom_target(eco-test-compat-js
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compat/compare.py --target js
            --compiler $<TARGET_FILE:eco> ${ECO_TEST_COMPAT_ARGS}
        DEPENDS eco eco-test
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "eco-test compatibility corpus against elm-test-rs, node workers"
        USES_TERMINAL
        VERBATIM)
    if(ECO_JVM_BACKEND AND TARGET jvm-runtime AND TARGET jvm-jdk)
        add_custom_target(eco-test-compat-jvm
            COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compat/compare.py --target jvm
                --compiler $<TARGET_FILE:eco> ${ECO_TEST_COMPAT_ARGS}
            DEPENDS eco eco-test jvm-runtime jvm-jdk
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            COMMENT "eco-test compatibility corpus against elm-test-rs, JVM workers"
            USES_TERMINAL
            VERBATIM)
    endif()
endif()
