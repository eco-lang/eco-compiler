# The JVM backend's Java build (plans/jvm-source-layout-and-build.md, "Build"): plain Java,
# compiled with the pinned JDK's javac (EcoJdk.cmake), no build tool, no third-party library.
# Included from the root CMakeLists.txt under ECO_JVM_BACKEND, before any directory that adds Java
# sources or names the jar. It defines
#
#   eco_jvm_add_sources(<root>)   registers a Java source root (a directory holding package
#                                 folders, e.g. <kernel folder>/jvm/src) of eco-runtime.jar. The
#                                 runtime (runtime/jvm/src) and each kernel folder call it;
#                                 runtime/jvm/CMakeLists.txt, added after them, compiles every root
#                                 into the one jar.
#   eco_jvm_argfile(<path> <srcs>...)
#                                 writes a javac @argfile listing the sources
#   ECO_JVM_JAVA_RELEASE          the Java SE level the backend targets (javac --release, and the
#                                 class-file major version the lowering emits: 27 -> 71)
#   ECO_JVM_JAVAC_FLAGS           the javac flags of every Java target
#   ECO_JVM_OUT                   build/jvm, where the jars and class directories go
#   ECO_JVM_RUNTIME_JAR           build/jvm/eco-runtime.jar (cache), built by target jvm-runtime
#   ECO_JVM_CP_SEP                the class-path separator of the host
#
# and the JDK's targets and variables (EcoJdk.cmake: jvm-jdk, ECO_JAVA, ECO_JAVAC, ECO_JAR, ...).

include(EcoJdk)

# Independent of the pinned JDK, which must be at least this.
set(ECO_JVM_JAVA_RELEASE 27)
if(ECO_PIN_JDK_FEATURE LESS ECO_JVM_JAVA_RELEASE)
    message(FATAL_ERROR "deps/versions.env pins Java ${ECO_PIN_JDK_FEATURE}; the JVM backend "
        "targets Java ${ECO_JVM_JAVA_RELEASE} (cmake/EcoJvm.cmake ECO_JVM_JAVA_RELEASE)")
endif()

set(ECO_JVM_OUT "${CMAKE_BINARY_DIR}/jvm")
set(ECO_JVM_RUNTIME_JAR "${ECO_JVM_OUT}/eco-runtime.jar" CACHE INTERNAL
    "The JVM backend's runtime + kernel jar (built by target jvm-runtime)")
file(MAKE_DIRECTORY "${ECO_JVM_OUT}")

if(WIN32)
    set(ECO_JVM_CP_SEP "$<SEMICOLON>")
else()
    set(ECO_JVM_CP_SEP ":")
endif()

set(ECO_JVM_JAVAC_FLAGS --release ${ECO_JVM_JAVA_RELEASE} -encoding UTF-8 -Xlint:all -Werror)

# The source roots of eco-runtime.jar, in the order they were added (runtime/jvm/CMakeLists.txt
# sorts the files, so the order does not reach javac). Cleared at each configure.
set_property(GLOBAL PROPERTY ECO_JVM_SOURCE_ROOTS "")

function(eco_jvm_add_sources root)
    if(NOT IS_DIRECTORY "${root}")
        message(FATAL_ERROR "eco_jvm_add_sources: ${root} is not a directory")
    endif()
    set_property(GLOBAL APPEND PROPERTY ECO_JVM_SOURCE_ROOTS "${root}")
endfunction()

# Writes a javac @argfile listing SOURCES (quoted, forward slashes); rewritten only when the list
# changes, so the commands that read it re-run on a change of the file set, not on every configure.
function(eco_jvm_argfile _path)
    set(_content "")
    foreach(_src IN LISTS ARGN)
        string(APPEND _content "\"${_src}\"\n")
    endforeach()
    file(CONFIGURE OUTPUT "${_path}" CONTENT "${_content}" @ONLY)
endfunction()
