# The JVM backend's Java test targets (plans/jvm-source-layout-and-build.md): plain Java, compiled
# with the pinned JDK's javac (cmake/EcoJdk.cmake, cmake/EcoJvm.cmake), no build tool.
#
#   jvm-selftest   selftest/ and hosts/ against build/jvm/eco-runtime.jar -> build/jvm/test-classes,
#                  then run every self-test
#   jvm-box-census tools/boxcensus -> build/jvm/eco-box-census.jar (the box census agent)
#
# Nothing here is in ALL: only building one of these targets compiles Java (or fetches the JDK).
# Added from test/CMakeLists.txt under ECO_JVM_BACKEND; the jar itself is runtime/jvm/CMakeLists.txt's.

set(_out "${ECO_JVM_OUT}")
set(_cp_sep "${ECO_JVM_CP_SEP}")
set(_javac_flags ${ECO_JVM_JAVAC_FLAGS})

# --- jvm-selftest -----------------------------------------------------------------------------
# Every .java file under selftest/ is a self-test: its class (package from its directory, so
# selftest/eco/runtime/FooTest.java is eco.runtime.FooTest and sees eco.runtime's package-private
# members) has a main that exits non-zero on failure. Shared helpers that are not self-tests live
# in a directory named support/ and are compiled but not run; so are the E2E port hosts in hosts/
# (package hosts; test/scripts/run-jvm-e2e.js compiles them itself and attaches them with
# -Deco.port.host), compiled here so that a change that breaks them fails jvm-selftest. Each
# self-test runs with -ea and -Deco.jdk.feature=<JDK_FEATURE>. The target always runs the tests;
# it recompiles them only when a test source or the jar changed.
file(GLOB_RECURSE _selftest_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/selftest/*.java")
file(GLOB_RECURSE _host_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/hosts/*.java")
set(_test_srcs ${_selftest_srcs} ${_host_srcs})
list(SORT _test_srcs)
eco_jvm_argfile("${_out}/selftest.sources" ${_test_srcs})
set(_test_runs)
list(SORT _selftest_srcs)
foreach(_src IN LISTS _selftest_srcs)
    file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}/selftest" "${_src}")
    if(_rel MATCHES "(^|/)support/")
        continue()
    endif()
    string(REGEX REPLACE "\\.java$" "" _class "${_rel}")
    string(REPLACE "/" "." _class "${_class}")
    list(APPEND _test_runs
        COMMAND "${CMAKE_COMMAND}" -E echo "jvm-selftest: ${_class}"
        COMMAND "${ECO_JAVA}" -ea "-Deco.jdk.feature=${ECO_PIN_JDK_FEATURE}"
            -cp "${ECO_JVM_RUNTIME_JAR}${_cp_sep}${_out}/test-classes" "${_class}")
endforeach()
if(_test_srcs)
    set(_test_javac
        COMMAND "${ECO_JAVAC}" ${_javac_flags} -cp "${ECO_JVM_RUNTIME_JAR}"
            -d "${_out}/test-classes" "@${_out}/selftest.sources")
else()
    set(_test_javac)
    set(_test_runs COMMAND "${CMAKE_COMMAND}" -E echo "jvm-selftest: no self-tests in test/jvm/selftest")
endif()
add_custom_command(
    OUTPUT "${_out}/test-classes.stamp"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_out}/test-classes"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/test-classes"
    ${_test_javac}
    COMMAND "${CMAKE_COMMAND}" -E touch "${_out}/test-classes.stamp"
    DEPENDS ${_test_srcs} "${_out}/selftest.sources" "${ECO_JVM_RUNTIME_JAR}" ${ECO_JDK_DEPENDS}
    COMMENT "Compiling the JVM self-tests (${CMAKE_CURRENT_SOURCE_DIR}/selftest, hosts)"
    VERBATIM)
add_custom_target(jvm-selftest
    ${_test_runs}
    DEPENDS "${_out}/test-classes.stamp"
    COMMENT "Running the JVM self-tests"
    USES_TERMINAL
    VERBATIM)
add_dependencies(jvm-selftest jvm-runtime jvm-jdk)

# --- jvm-box-census ---------------------------------------------------------------------------
# The box census agent (plans/jvm-phase4-01-box-census.md, tools/boxcensus/README.md): a Java agent
# that counts every primitive box an eco program makes, by site. Standalone: it names no runtime class
# at compile time, so it does not depend on jvm-runtime.
file(GLOB_RECURSE _census_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/boxcensus/src/*.java")
list(SORT _census_srcs)
eco_jvm_argfile("${_out}/box-census.sources" ${_census_srcs})
file(CONFIGURE OUTPUT "${_out}/box-census.manifest"
    CONTENT "Premain-Class: eco.tools.boxcensus.BoxCensus\n" @ONLY)
add_custom_command(
    OUTPUT "${_out}/eco-box-census.jar"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_out}/box-census-classes"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/box-census-classes"
    COMMAND "${ECO_JAVAC}" ${_javac_flags} -d "${_out}/box-census-classes" "@${_out}/box-census.sources"
    COMMAND "${ECO_JAR}" --create --file "${_out}/eco-box-census.jar" --manifest "${_out}/box-census.manifest"
        -C "${_out}/box-census-classes" .
    DEPENDS ${_census_srcs} "${_out}/box-census.sources" "${_out}/box-census.manifest" ${ECO_JDK_DEPENDS}
    COMMENT "Building eco-box-census.jar (${CMAKE_CURRENT_SOURCE_DIR}/tools/boxcensus)"
    VERBATIM)
add_custom_target(jvm-box-census DEPENDS "${_out}/eco-box-census.jar")
add_dependencies(jvm-box-census jvm-jdk)
