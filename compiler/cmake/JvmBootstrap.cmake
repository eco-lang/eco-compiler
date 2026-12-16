# The compiler self-build on the JVM (plans/jvm-phase2-09-bootstrap.md; master plan T-BOOT). None
# of these targets is in ALL or in `full`. The work is done by test/scripts/jvm-bootstrap.sh (steps
# stage1, jar1, smoke, stage2, verify); outputs go to build/compiler/build-jvm/bin/:
#
#   eco-compiler-jvm-mlir    J1a  the JS-hosted compiler (Stage 1 guida.js) compiles the compiler
#                                 under the JVM profile -> M1 eco-compiler-jvm.mlir (about 15 min, 10 GB)
#   eco-jar                  J1b  eco-jvmc M1 -> jar1 eco-compiler.jar
#   jvm-bootstrap-smoke           jar1 and the JS-hosted compiler compile test/jvm/bootstrap-smoke.tsv;
#                                 every output must be byte-identical (always runs)
#   eco-compiler-jvm-stage2  J2   jar1 on the JVM compiles the compiler -> M2 eco-compiler-jvm-2.mlir,
#                                 eco-jvmc M2 -> jar2 eco-compiler-2.jar; and, through the jar output
#                                 kind (`make --output=eco-compiler-3.jar`) -> jar3
#   jvm-bootstrap                 requires M1 == M2 and jar1 == jar2 == jar3 byte for byte -> jvm-bootstrap.stamp
#   bootstrap-jvm                 an alias of jvm-bootstrap, named like the native `bootstrap`
#
# The long steps run in the console pool (one at a time, output visible); with HEAVY_LOCK=<file> in
# the environment each self-compile also waits for that flock (test/scripts/jvm-bootstrap.sh). Included from
# compiler/CMakeLists.txt under ECO_JVM_BACKEND; needs the front end (guida) and the back end (eco-jvmc).

if(ECO_FRONTEND_ONLY OR ECO_GLIBC_OUTPUT_RUNTIME)
    return()
endif()

set(_boot_bin "${CMAKE_BINARY_DIR}/compiler/build-jvm/bin")
set(_boot_m1 "${_boot_bin}/eco-compiler-jvm.mlir")
set(_boot_jar1 "${_boot_bin}/eco-compiler.jar")
set(_boot_m2 "${_boot_bin}/eco-compiler-jvm-2.mlir")
set(_boot_jar2 "${_boot_bin}/eco-compiler-2.jar")
set(_boot_jar3 "${_boot_bin}/eco-compiler-3.jar")
set(_boot_script "${CMAKE_SOURCE_DIR}/test/scripts/jvm-bootstrap.sh")
set(_boot_guida "${CMAKE_BINARY_DIR}/compiler/build-xhr/bin/guida.js")
file(MAKE_DIRECTORY "${_boot_bin}")

# The compile inputs of M1: the compiler, its bundled packages and the profile.
file(GLOB_RECURSE _boot_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/compiler/src/*.elm"
    "${CMAKE_SOURCE_DIR}/eco-kernel/src/*.elm"
    "${CMAKE_SOURCE_DIR}/eco-kernel/src/*.js"
    "${CMAKE_SOURCE_DIR}/system-kernel/src/*.elm"
    "${CMAKE_SOURCE_DIR}/system-kernel/src/*.js")

set(_boot_env "${CMAKE_COMMAND}" -E env
    "BUILD=${CMAKE_BINARY_DIR}"
    "GUIDA_JS_PATH=${_boot_guida}"
    "ECO_JVMC=$<TARGET_FILE:eco-jvmc>"
    "RUNTIME_JAR=${ECO_JVM_RUNTIME_JAR}"
    "JAVA=${ECO_JAVA}"
    "VERSION_DIR=${CMAKE_BINARY_DIR}/compiler/version"
    bash "${_boot_script}")

add_custom_command(
    OUTPUT "${_boot_m1}"
    COMMAND ${_boot_env} stage1
    DEPENDS "${_boot_guida}" ${_boot_sources} "${CMAKE_SOURCE_DIR}/test/jvm/eco-jvm-profile.json"
        "${_boot_script}"
    COMMENT "J1a: guida.js compiles the compiler under the JVM profile (eco-compiler-jvm.mlir, timed)"
    USES_TERMINAL
    VERBATIM)
add_custom_target(eco-compiler-jvm-mlir DEPENDS "${_boot_m1}")
add_dependencies(eco-compiler-jvm-mlir guida)

add_custom_command(
    OUTPUT "${_boot_jar1}"
    COMMAND ${_boot_env} jar1
    DEPENDS "${_boot_m1}" eco-jvmc "${ECO_JVM_RUNTIME_JAR}" "${_boot_script}"
    COMMENT "J1b: eco-jvmc eco-compiler-jvm.mlir -> eco-compiler.jar"
    VERBATIM)
add_custom_target(eco-jar DEPENDS "${_boot_jar1}")
add_dependencies(eco-jar eco-compiler-jvm-mlir eco-jvmc jvm-runtime jvm-jdk)

add_custom_target(jvm-bootstrap-smoke
    COMMAND ${_boot_env} smoke
    DEPENDS "${_boot_jar1}"
    COMMENT "JVM bootstrap smoke: eco-compiler.jar vs guida.js on test/jvm/bootstrap-smoke.tsv"
    USES_TERMINAL
    VERBATIM)
add_dependencies(jvm-bootstrap-smoke eco-jar)

add_custom_command(
    OUTPUT "${_boot_m2}" "${_boot_jar2}"
    COMMAND ${_boot_env} stage2
    DEPENDS "${_boot_jar1}" "${ECO_JVM_RUNTIME_JAR}" eco-jvmc "${_boot_script}"
    COMMENT "J2: eco-compiler.jar compiles the compiler on the JVM (eco-compiler-jvm-2.mlir, timed)"
    USES_TERMINAL
    VERBATIM)
add_custom_command(
    OUTPUT "${_boot_jar3}"
    COMMAND ${_boot_env} stage2jar
    DEPENDS "${_boot_jar1}" "${ECO_JVM_RUNTIME_JAR}" eco-jvmc "${_boot_script}" "${_boot_m2}"
    COMMENT "J2j: eco-compiler.jar runs make --output=eco-compiler-3.jar on the compiler (timed)"
    USES_TERMINAL
    VERBATIM)
add_custom_target(eco-compiler-jvm-stage2 DEPENDS "${_boot_m2}" "${_boot_jar2}" "${_boot_jar3}")
add_dependencies(eco-compiler-jvm-stage2 eco-jar)

add_custom_command(
    OUTPUT "${_boot_bin}/jvm-bootstrap.stamp"
    COMMAND ${_boot_env} verify
    DEPENDS "${_boot_m1}" "${_boot_m2}" "${_boot_jar1}" "${_boot_jar2}" "${_boot_jar3}"
    COMMENT "JVM bootstrap fixed point: M1 == M2, jar1 == jar2"
    VERBATIM)
add_custom_target(jvm-bootstrap DEPENDS "${_boot_bin}/jvm-bootstrap.stamp")
add_dependencies(jvm-bootstrap eco-compiler-jvm-stage2)

# bootstrap-jvm: the JVM counterpart of the native `bootstrap` (plans/jvm-source-layout-and-build.md),
# an alias of jvm-bootstrap.
add_custom_target(bootstrap-jvm)
add_dependencies(bootstrap-jvm jvm-bootstrap)
