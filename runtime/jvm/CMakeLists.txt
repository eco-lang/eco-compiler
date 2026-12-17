# The JVM backend's runtime jar (plans/jvm-source-layout-and-build.md): the Java runtime
# (src/, packages eco.runtime.*) and every kernel's Java implementation (<kernel folder>/jvm/src,
# registered by the kernel folders' CMakeLists.txt with eco_jvm_add_sources, cmake/EcoJvm.cmake),
# compiled into one jar.
#
#   jvm-runtime       every source root -> build/jvm/classes -> build/jvm/eco-runtime.jar
#   jvm-kernel-twins  the same, for tools that want build/jvm/kernel-twins.tsv
#
# Nothing here is in ALL: only building one of these targets compiles Java (or fetches the JDK).
# Added from the root CMakeLists.txt under ECO_JVM_BACKEND, after the kernel folders.

eco_jvm_add_sources("${CMAKE_CURRENT_SOURCE_DIR}/src")

set(_out "${ECO_JVM_OUT}")

# The jar is STORED (--no-compress): `eco make --output=x.jar` and `eco-jvmc --bundle-runtime` copy
# its entries verbatim into a program jar, and their reader handles stored entries only (E10,
# runtime/src/codegen/jvm/JarWriter.h readStoredJar).
# Every source is recompiled into a fresh classes/ directory, so a deleted source leaves no stale
# class in the jar. With no sources yet, javac is skipped and the jar holds only a manifest.
#
# Vendored third-party sources (eco_jvm_add_vendor_sources, cmake/EcoJvm.cmake) compile first, with
# ECO_JVM_VENDOR_JAVAC_FLAGS (no lint), into the same classes/ directory, and their resource roots are
# copied in; eco's roots then compile with classes/ on the class path. THIRD_PARTY_NOTICES.md (the
# repository root) goes in as META-INF/THIRD_PARTY_NOTICES.md, and so into every program jar made
# with --bundle-runtime (EcoJvmDriver copies every entry but the manifest).
get_property(_vendor_roots GLOBAL PROPERTY ECO_JVM_VENDOR_SOURCE_ROOTS)
get_property(_vendor_res_roots GLOBAL PROPERTY ECO_JVM_VENDOR_RESOURCE_ROOTS)
set(_vendor_globs)
foreach(_root IN LISTS _vendor_roots)
    list(APPEND _vendor_globs "${_root}/*.java")
endforeach()
set(_vendor_srcs)
if(_vendor_globs)
    file(GLOB_RECURSE _vendor_srcs CONFIGURE_DEPENDS ${_vendor_globs})
    list(SORT _vendor_srcs)
endif()
eco_jvm_argfile("${_out}/eco-runtime-vendor.sources" ${_vendor_srcs})
set(_vendor_javac)
if(_vendor_srcs)
    set(_vendor_javac
        COMMAND "${ECO_JAVAC}" ${ECO_JVM_VENDOR_JAVAC_FLAGS} -d "${_out}/classes"
            "@${_out}/eco-runtime-vendor.sources")
endif()
set(_vendor_res_copy)
set(_vendor_res_files)
foreach(_res IN LISTS _vendor_res_roots)
    file(GLOB_RECURSE _res_files CONFIGURE_DEPENDS "${_res}/*")
    list(APPEND _vendor_res_files ${_res_files})
    list(APPEND _vendor_res_copy COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_res}" "${_out}/classes")
endforeach()
set(_notices "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md")
if(NOT EXISTS "${_notices}")
    message(FATAL_ERROR "runtime/jvm: ${_notices} is missing (it goes into eco-runtime.jar's META-INF/)")
endif()
set(_notices_copy
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/classes/META-INF"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_notices}" "${_out}/classes/META-INF/THIRD_PARTY_NOTICES.md")

get_property(_roots GLOBAL PROPERTY ECO_JVM_SOURCE_ROOTS)
set(_globs)
foreach(_root IN LISTS _roots)
    list(APPEND _globs "${_root}/*.java")
endforeach()
file(GLOB_RECURSE _runtime_srcs CONFIGURE_DEPENDS ${_globs})
list(SORT _runtime_srcs)
eco_jvm_argfile("${_out}/eco-runtime.sources" ${_runtime_srcs})
if(_runtime_srcs)
    set(_runtime_javac
        COMMAND "${ECO_JAVAC}" ${ECO_JVM_JAVAC_FLAGS} -cp "${_out}/classes" -d "${_out}/classes"
            "@${_out}/eco-runtime.sources")
else()
    set(_runtime_javac)
endif()
# The kernel twin table (design_docs/jvm-backend/closures-and-calls.md §14.4) travels inside the jar as the
# resource META-INF/eco/kernel-twins.tsv: generated from the compiled kernels (a first jar of the
# classes, read by tools/KernelTwins.java), then the jar is made again with it, so every
# host that bundles or runs this runtime (eco-jvmc --bundle-runtime, the E2E runner) lowers with the
# twins this runtime has. A copy goes to build/jvm/kernel-twins.tsv. Entry timestamps are fixed
# (--date), so the same classes give the same jar.
set(_twins_tool "${CMAKE_CURRENT_SOURCE_DIR}/tools/KernelTwins.java")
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
list(JOIN _roots ", " _roots_text)
if(_vendor_roots)
    list(JOIN _vendor_roots ", " _vendor_text)
    string(APPEND _roots_text "; vendored: ${_vendor_text}")
endif()
add_custom_command(
    OUTPUT "${ECO_JVM_RUNTIME_JAR}"
    BYPRODUCTS "${_twins_tsv}"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_out}/classes"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}/classes"
    ${_vendor_javac}
    ${_vendor_res_copy}
    ${_runtime_javac}
    ${_notices_copy}
    ${_runtime_twins}
    COMMAND "${ECO_JAR}" --create --no-compress ${_jar_date} --file "${ECO_JVM_RUNTIME_JAR}" -C "${_out}/classes" .
    DEPENDS ${_runtime_srcs} "${_out}/eco-runtime.sources" ${_vendor_srcs} "${_out}/eco-runtime-vendor.sources"
        ${_vendor_res_files} "${_notices}" ${_runtime_twins_deps} ${ECO_JDK_DEPENDS}
    COMMENT "Building eco-runtime.jar (${_roots_text})"
    VERBATIM)
add_custom_target(jvm-runtime DEPENDS "${ECO_JVM_RUNTIME_JAR}")
# The table alone (build/jvm/kernel-twins.tsv), for tools that want the file: made with the jar.
add_custom_target(jvm-kernel-twins DEPENDS "${ECO_JVM_RUNTIME_JAR}")
add_dependencies(jvm-runtime jvm-jdk)
