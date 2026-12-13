# The JVM backend's Java code (plans/jvm-backend-00-master.md, D10/D11): plain Java, compiled
# with the pinned JDK's javac (cmake/EcoJdk.cmake), no build tool, no third-party library.
#
#   jvm-jdk        fetch the pinned JDK (cmake/EcoJdk.cmake)
#   jvm-runtime    runtime/src + kernel/src -> build/jvm/classes -> build/jvm/eco-runtime.jar
#   jvm-selftest   test/ against that jar -> build/jvm/test-classes, then run every self-test
#   jvm-box-census tools/boxcensus -> build/jvm/eco-box-census.jar (the box census agent)
#
# Nothing here is in ALL: only building one of these targets compiles Java (or fetches the JDK).
# Added from the root CMakeLists.txt under ECO_JVM_BACKEND.

include(EcoJdk)

# The Java SE level the backend targets: javac --release, and the class-file major version the
# lowering emits (27 -> 71). Independent of the pinned JDK, which must be at least this.
set(ECO_JVM_JAVA_RELEASE 27)
if(ECO_PIN_JDK_FEATURE LESS ECO_JVM_JAVA_RELEASE)
    message(FATAL_ERROR "deps/versions.env pins Java ${ECO_PIN_JDK_FEATURE}; the JVM backend "
        "targets Java ${ECO_JVM_JAVA_RELEASE} (jvm/CMakeLists.txt ECO_JVM_JAVA_RELEASE)")
endif()

set(_out "${CMAKE_BINARY_DIR}/jvm")
set(ECO_JVM_RUNTIME_JAR "${_out}/eco-runtime.jar" CACHE INTERNAL
    "The JVM backend's runtime + kernel jar (built by target jvm-runtime)")
file(MAKE_DIRECTORY "${_out}")

if(WIN32)
    set(_cp_sep "$<SEMICOLON>")
else()
    set(_cp_sep ":")
endif()

# Writes a javac @argfile listing SOURCES (quoted, forward slashes); rewritten only when the list
# changes, so the commands below re-run on a change of the file set, not on every configure.
function(_eco_jvm_argfile _path)
    set(_content "")
    foreach(_src IN LISTS ARGN)
        string(APPEND _content "\"${_src}\"\n")
    endforeach()
    file(CONFIGURE OUTPUT "${_path}" CONTENT "${_content}" @ONLY)
endfunction()

set(_javac_flags --release ${ECO_JVM_JAVA_RELEASE} -encoding UTF-8 -Xlint:all -Werror)

# --- jvm-runtime ------------------------------------------------------------------------------
# The jar is STORED (--no-compress): `eco make --output=x.jar` and `eco-jvmc --bundle-runtime` copy
# its entries verbatim into a program jar, and their reader handles stored entries only (E10,
# runtime/src/codegen/jvm/JarWriter.h readStoredJar).
# Every source is recompiled into a fresh classes/ directory, so a deleted source leaves no stale
# class in the jar. With no sources yet, javac is skipped and the jar holds only a manifest.
file(GLOB_RECURSE _runtime_srcs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/*.java"
    "${CMAKE_CURRENT_SOURCE_DIR}/kernel/src/*.java")
list(SORT _runtime_srcs)
_eco_jvm_argfile("${_out}/eco-runtime.sources" ${_runtime_srcs})
if(_runtime_srcs)
    set(_runtime_javac
        COMMAND "${ECO_JAVAC}" ${_javac_flags} -d "${_out}/classes" "@${_out}/eco-runtime.sources")
else()
    set(_runtime_javac)
endif()
# The kernel twin table (design_docs/jvm-backend/kernel-twins.md §3) travels inside the jar as the
# resource META-INF/eco/kernel-twins.tsv: generated from the compiled kernels (a first jar of the
# classes, read by jvm/kernel/tools/KernelTwins.java), then the jar is made again with it, so every
# host that bundles or runs this runtime (eco-jvmc --bundle-runtime, the E2E runner) lowers with the
# twins this runtime has. A copy goes to build/jvm/kernel-twins.tsv. Entry timestamps are fixed
# (--date), so the same classes give the same jar.
set(_twins_tool "${CMAKE_CURRENT_SOURCE_DIR}/kernel/tools/KernelTwins.java")
set(_twins_tsv "${_out}/kernel-twins.tsv")
set(_jar_date --date=1980-01-01T00:00:02Z)
if(EXISTS "${_twins_tool}" AND _runtime_srcs)
    set(_runtime_twins
        COMMAND "${ECO_JAR}" --create --no-compress ${_jar_date} --file "${_out}/eco-runtime-classes.jar"
            -C "${_out}/classes" .
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/classes/META-INF/eco"
        COMMAND "${ECO_JAVA}" "${_twins_tool}" "${_out}/eco-runtime-classes.jar"
            "${_out}/classes/META-INF/eco/kernel-twins.tsv"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_out}/classes/META-INF/eco/kernel-twins.tsv" "${_twins_tsv}"
        COMMAND "${CMAKE_COMMAND}" -E rm -f "${_out}/eco-runtime-classes.jar")
    set(_runtime_twins_deps "${_twins_tool}")
else()
    set(_runtime_twins COMMAND "${CMAKE_COMMAND}" -E rm -f "${_twins_tsv}")
    set(_runtime_twins_deps)
endif()
add_custom_command(
    OUTPUT "${ECO_JVM_RUNTIME_JAR}"
    BYPRODUCTS "${_twins_tsv}"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_out}/classes"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/classes"
    ${_runtime_javac}
    ${_runtime_twins}
    COMMAND "${ECO_JAR}" --create --no-compress ${_jar_date} --file "${ECO_JVM_RUNTIME_JAR}" -C "${_out}/classes" .
    DEPENDS ${_runtime_srcs} "${_out}/eco-runtime.sources" ${_runtime_twins_deps} ${ECO_JDK_DEPENDS}
    COMMENT "Building eco-runtime.jar (${CMAKE_CURRENT_SOURCE_DIR}/runtime/src, kernel/src)"
    VERBATIM)
add_custom_target(jvm-runtime DEPENDS "${ECO_JVM_RUNTIME_JAR}")
# The table alone (build/jvm/kernel-twins.tsv), for tools that want the file: made with the jar.
add_custom_target(jvm-kernel-twins DEPENDS "${ECO_JVM_RUNTIME_JAR}")
add_dependencies(jvm-runtime jvm-jdk)

# --- jvm-selftest -----------------------------------------------------------------------------
# Every .java file under test/ is a self-test: its class (package from its directory, so
# test/eco/runtime/FooTest.java is eco.runtime.FooTest and sees eco.runtime's package-private
# members) has a main that exits non-zero on failure. Shared helpers that are not self-tests live
# in a directory named support/ and are compiled but not run; so are the E2E port hosts in hosts/
# (test/scripts/run-jvm-e2e.js attaches them with -Deco.port.host). Each self-test runs with -ea, --enable-native-access=ALL-UNNAMED (eco.kernel.io.Posix) and
# -Deco.jdk.feature=<JDK_FEATURE>. The target always runs the tests; it recompiles them only when
# a test source or the jar changed.
file(GLOB_RECURSE _test_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test/*.java")
list(SORT _test_srcs)
_eco_jvm_argfile("${_out}/selftest.sources" ${_test_srcs})
set(_test_runs)
foreach(_src IN LISTS _test_srcs)
    file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}/test" "${_src}")
    if(_rel MATCHES "(^|/)support/" OR _rel MATCHES "^hosts/")
        continue()
    endif()
    string(REGEX REPLACE "\\.java$" "" _class "${_rel}")
    string(REPLACE "/" "." _class "${_class}")
    list(APPEND _test_runs
        COMMAND "${CMAKE_COMMAND}" -E echo "jvm-selftest: ${_class}"
        COMMAND "${ECO_JAVA}" -ea --enable-native-access=ALL-UNNAMED "-Deco.jdk.feature=${ECO_PIN_JDK_FEATURE}"
            -cp "${ECO_JVM_RUNTIME_JAR}${_cp_sep}${_out}/test-classes" "${_class}")
endforeach()
if(_test_srcs)
    set(_test_javac
        COMMAND "${ECO_JAVAC}" ${_javac_flags} -cp "${ECO_JVM_RUNTIME_JAR}"
            -d "${_out}/test-classes" "@${_out}/selftest.sources")
else()
    set(_test_javac)
    set(_test_runs COMMAND "${CMAKE_COMMAND}" -E echo "jvm-selftest: no self-tests in jvm/test")
endif()
add_custom_command(
    OUTPUT "${_out}/test-classes.stamp"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_out}/test-classes"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/test-classes"
    ${_test_javac}
    COMMAND "${CMAKE_COMMAND}" -E touch "${_out}/test-classes.stamp"
    DEPENDS ${_test_srcs} "${_out}/selftest.sources" "${ECO_JVM_RUNTIME_JAR}" ${ECO_JDK_DEPENDS}
    COMMENT "Compiling the JVM self-tests (${CMAKE_CURRENT_SOURCE_DIR}/test)"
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
_eco_jvm_argfile("${_out}/box-census.sources" ${_census_srcs})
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

# The compiler self-build on the JVM (plans/jvm-phase2-09-bootstrap.md): jvm-bootstrap and its steps.
add_subdirectory(bootstrap)
