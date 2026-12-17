# The JVM backend's Java build (plans/jvm-source-layout-and-build.md, "Build"): plain Java,
# compiled with the pinned JDK's javac (EcoJdk.cmake), no build tool. Third-party Java enters only as
# vendored sources under a vendor/ folder, with their license and a README naming the version and any
# local patch, registered with eco_jvm_add_vendor_sources and compiled without eco's lint flags
# (commonmark-java, elm-explorations-kernel/vendor/commonmark-java/, the first such library; its
# notice is in THIRD_PARTY_NOTICES.md, which the jar carries as META-INF/THIRD_PARTY_NOTICES.md).
# Included from the root CMakeLists.txt under ECO_JVM_BACKEND, before any directory that adds Java
# sources or names the jar. It defines
#
#   eco_jvm_add_sources(<root>)   registers a Java source root (a directory holding package
#                                 folders, e.g. <kernel folder>/jvm/src) of eco-runtime.jar. The
#                                 runtime (runtime/jvm/src) and each kernel folder call it;
#                                 runtime/jvm/CMakeLists.txt, added after them, compiles every root
#                                 into the one jar.
#   eco_jvm_add_vendor_sources(<root> [RESOURCES <res-root>])
#                                 registers a vendored third-party Java source root (and a root of
#                                 resources it reads, copied into the jar as they are).
#                                 runtime/jvm/CMakeLists.txt compiles the vendor roots first, with
#                                 ECO_JVM_VENDOR_JAVAC_FLAGS, into the jar's class directory, then
#                                 eco's roots against them. The check-jvm-*.sh scans compile them into
#                                 a separate directory on -cp, so they scan only eco's classes.
#   eco_jvm_argfile(<path> <srcs>...)
#                                 writes a javac @argfile listing the sources
#   ECO_JVM_JAVA_RELEASE          the Java SE level the backend targets (javac --release, and the
#                                 class-file major version the lowering emits: 27 -> 71)
#   ECO_JVM_JAVAC_FLAGS           the javac flags of every Java target
#   ECO_JVM_VENDOR_JAVAC_FLAGS    the javac flags of vendored third-party sources (no lint)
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
set(ECO_JVM_VENDOR_JAVAC_FLAGS --release ${ECO_JVM_JAVA_RELEASE} -encoding UTF-8 -nowarn)

# The source roots of eco-runtime.jar, in the order they were added (runtime/jvm/CMakeLists.txt
# sorts the files, so the order does not reach javac). Cleared at each configure.
set_property(GLOBAL PROPERTY ECO_JVM_SOURCE_ROOTS "")

# The vendored third-party roots of eco-runtime.jar (sources, and resources). Cleared at each configure.
set_property(GLOBAL PROPERTY ECO_JVM_VENDOR_SOURCE_ROOTS "")
set_property(GLOBAL PROPERTY ECO_JVM_VENDOR_RESOURCE_ROOTS "")

function(eco_jvm_add_vendor_sources root)
    cmake_parse_arguments(PARSE_ARGV 1 _v "" "" "RESOURCES")
    if(NOT IS_DIRECTORY "${root}")
        message(FATAL_ERROR "eco_jvm_add_vendor_sources: ${root} is not a directory")
    endif()
    set_property(GLOBAL APPEND PROPERTY ECO_JVM_VENDOR_SOURCE_ROOTS "${root}")
    foreach(_res IN LISTS _v_RESOURCES)
        if(NOT IS_DIRECTORY "${_res}")
            message(FATAL_ERROR "eco_jvm_add_vendor_sources: ${_res} is not a directory")
        endif()
        set_property(GLOBAL APPEND PROPERTY ECO_JVM_VENDOR_RESOURCE_ROOTS "${_res}")
    endforeach()
endfunction()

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
