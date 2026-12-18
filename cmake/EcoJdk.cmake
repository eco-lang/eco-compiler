# The pinned JDK of the JVM backend (plans/jvm-backend-01-toolchain.md): an Eclipse Temurin
# release, deps/versions.env JDK_FEATURE / JDK_VERSION / JDK_SHA256_<OS>_<ARCH>.
#
# Included (from cmake/EcoJvm.cmake), it fetches nothing. It defines
#
#   target jvm-jdk      makes the JDK present: downloads the host's Temurin archive into
#                       build/toolchain/cache/, checks its SHA-256 and unpacks it to
#                       build/toolchain/jdk/ (once per pin, keyed by a stamp file). Depend on it
#                       (add_dependencies) from every target that runs a JDK tool.
#   ECO_JAVA_HOME       the JDK's home (cache; build/toolchain/jdk, or .../Contents/Home on macOS)
#   ECO_JAVA, ECO_JAVAC, ECO_JAR, ECO_JAVAP
#                       its tools (cache FILEPATHs; they exist once jvm-jdk has been built)
#   ECO_JDK_DEPENDS     a file that exists once the JDK does, for the DEPENDS of a custom command
#                       in the same directory (target-level dependencies elsewhere: use jvm-jdk)
#
# so the ~140 MB download happens the first time a jvm-* target is built, never at configure
# time, and never for a build that does not build the JVM backend.
#
# -DECO_JDK_HOME=<dir> (or the environment variable ECO_JDK_HOME at first configure, which the
# eco-dev image sets) uses an installed JDK instead, but only when its `release` file says
# JDK_FEATURE; anything else is a configure error. A java on PATH is never used.
#
# Run as a script (cmake -P), this file is the fetch step itself; jvm-jdk invokes it that way.

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    # -------------------------------------------------------------------------------------------
    # Build-time fetch. Inputs (-D): URL SHA256 ARCHIVE DIR HOME_SUFFIX STAMP FEATURE RETRIES
    # TIMEOUT INACTIVITY_TIMEOUT. The retry/verify loop is eco_fetch's
    # (compiler/cmake/toolchain.cmake), which cannot be included here: including that file fetches
    # the Elm tools.
    # -------------------------------------------------------------------------------------------
    string(TOLOWER "${SHA256}" _want)
    set(_have FALSE)
    if(EXISTS "${ARCHIVE}")
        file(SHA256 "${ARCHIVE}" _got)
        if(_got STREQUAL _want)
            set(_have TRUE)
            message(STATUS "JDK: using the cached ${ARCHIVE}")
        endif()
    endif()
    if(NOT _have)
        foreach(_attempt RANGE 1 ${RETRIES})
            message(STATUS "JDK: fetching ${URL} (attempt ${_attempt}/${RETRIES})")
            file(DOWNLOAD "${URL}" "${ARCHIVE}"
                STATUS _status
                TIMEOUT ${TIMEOUT}
                INACTIVITY_TIMEOUT ${INACTIVITY_TIMEOUT})
            list(GET _status 0 _code)
            list(GET _status 1 _msg)
            if(_code EQUAL 0)
                file(SHA256 "${ARCHIVE}" _got)
                if(_got STREQUAL _want)
                    set(_have TRUE)
                    message(STATUS "JDK: SHA-256 verified")
                    break()
                endif()
                message(WARNING "JDK: SHA-256 mismatch (truncated download, or upstream changed)\n"
                    "  expected ${_want}\n  actual   ${_got}")
            else()
                message(WARNING "JDK: download failed (status ${_code}: ${_msg})")
            endif()
            file(REMOVE "${ARCHIVE}")
            if(_attempt LESS RETRIES)
                execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 3)
            endif()
        endforeach()
        if(NOT _have)
            message(FATAL_ERROR "JDK: could not fetch ${URL} after ${RETRIES} attempt(s). Re-run "
                "the build, raise -DECO_FETCH_RETRIES / -DECO_FETCH_TIMEOUT, or point "
                "-DECO_JDK_HOME at an installed Java ${FEATURE} JDK.")
        endif()
    endif()

    # The archive holds one directory (jdk-<version>/); it becomes DIR.
    file(REMOVE_RECURSE "${DIR}" "${DIR}.tmp")
    file(ARCHIVE_EXTRACT INPUT "${ARCHIVE}" DESTINATION "${DIR}.tmp")
    file(GLOB _top LIST_DIRECTORIES true "${DIR}.tmp/*")
    list(LENGTH _top _n)
    if(NOT _n EQUAL 1)
        message(FATAL_ERROR "JDK: expected one top-level directory in ${ARCHIVE}, found: ${_top}")
    endif()
    file(RENAME "${_top}" "${DIR}")
    file(REMOVE_RECURSE "${DIR}.tmp")

    file(STRINGS "${DIR}${HOME_SUFFIX}/release" _release REGEX "^JAVA_VERSION=")
    if(NOT _release MATCHES "^JAVA_VERSION=\"${FEATURE}([.+\"])")
        message(FATAL_ERROR "JDK: ${ARCHIVE} is not a Java ${FEATURE} JDK (${_release})")
    endif()
    file(TOUCH "${STAMP}")
    message(STATUS "JDK: Java ${FEATURE} ready in ${DIR}${HOME_SUFFIX}")
    return()
endif()

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/EcoVersions.cmake")

foreach(_key JDK_FEATURE JDK_VERSION)
    if(NOT DEFINED ECO_PIN_${_key} OR ECO_PIN_${_key} STREQUAL "")
        message(FATAL_ERROR "deps/versions.env does not set ${_key} (the JVM backend's JDK)")
    endif()
endforeach()

set(ECO_JDK_HOME "$ENV{ECO_JDK_HOME}" CACHE PATH
    "An installed Java ${ECO_PIN_JDK_FEATURE} JDK to use instead of fetching the pinned Temurin one (empty: fetch)")

# The jdk's home, its tool names, and the file custom commands depend on, per source of the JDK.
if(NOT ECO_JDK_HOME STREQUAL "")
    # An installed JDK: checked now, since nothing is fetched. macOS bundles keep the home in
    # Contents/Home; accept the bundle directory too.
    set(_home "${ECO_JDK_HOME}")
    if(NOT EXISTS "${_home}/release" AND EXISTS "${_home}/Contents/Home/release")
        set(_home "${_home}/Contents/Home")
    endif()
    if(NOT EXISTS "${_home}/release")
        message(FATAL_ERROR "ECO_JDK_HOME=${ECO_JDK_HOME} is not a JDK (no release file)")
    endif()
    file(STRINGS "${_home}/release" _release REGEX "^JAVA_VERSION=")
    if(NOT _release MATCHES "^JAVA_VERSION=\"${ECO_PIN_JDK_FEATURE}([.+\"])")
        message(FATAL_ERROR "ECO_JDK_HOME=${ECO_JDK_HOME} is not a Java ${ECO_PIN_JDK_FEATURE} JDK "
            "(${_release}); the JVM backend needs deps/versions.env JDK_FEATURE=${ECO_PIN_JDK_FEATURE}. "
            "Clear ECO_JDK_HOME to fetch the pinned Temurin ${ECO_PIN_JDK_VERSION}.")
    endif()
    if(NOT EXISTS "${_home}/bin/javac${CMAKE_EXECUTABLE_SUFFIX}")
        message(FATAL_ERROR "ECO_JDK_HOME=${ECO_JDK_HOME} has no bin/javac: a JRE, not a JDK")
    endif()
    set(ECO_JDK_DEPENDS "${_home}/release")
    add_custom_target(jvm-jdk)
    message(STATUS "JVM backend: installed JDK ${_home} (${_release})")
else()
    # The pinned Temurin archive for this host.
    # Row: Adoptium os, architecture, archive extension, deps/versions.env JDK_SHA256_<key>.
    # A musl host (Alpine, e.g. docker/jvm-build.Dockerfile's builder) cannot run the glibc
    # Temurin build: it takes Temurin's alpine-linux build of the same release. The JDK runs on
    # the build host, so the test is the host's C library, not ECO_STATIC_MUSL.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"
       AND EXISTS "/lib/ld-musl-x86_64.so.1")
        set(_row alpine-linux x64 tar.gz ALPINE_X64)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
        set(_row linux x64 tar.gz LINUX_X64)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(_row linux aarch64 tar.gz LINUX_AARCH64)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
        set(_row mac aarch64 tar.gz MAC_AARCH64)
    elseif(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64)$")
        set(_row windows x64 zip WINDOWS_X64)
    else()
        set(_row "" "" "" "")
    endif()
    list(GET _row 0 _os)
    list(GET _row 1 _arch)
    list(GET _row 2 _ext)
    list(GET _row 3 _key)

    set(_dir "${CMAKE_BINARY_DIR}/toolchain/jdk")
    if(_os STREQUAL "mac")
        set(_home_suffix "/Contents/Home")
    else()
        set(_home_suffix "")
    endif()
    set(_home "${_dir}${_home_suffix}")

    if(_key STREQUAL "" OR NOT ECO_PIN_JDK_SHA256_${_key} MATCHES "^[0-9a-f]+$")
        # No pin for this host: configuring still works, building a jvm-* target says why not.
        set(_why "No pinned JDK for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}: add a JDK_SHA256_<OS>_<ARCH> key (scripts/deps.sh jdk) and a row in cmake/EcoJdk.cmake, or pass -DECO_JDK_HOME=<a Java ${ECO_PIN_JDK_FEATURE} JDK>")
        add_custom_target(jvm-jdk
            COMMAND "${CMAKE_COMMAND}" -E echo "${_why}"
            COMMAND "${CMAKE_COMMAND}" -E false
            VERBATIM)
        set(ECO_JDK_DEPENDS "")
        message(STATUS "JVM backend: ${_why}")
    else()
        set(_sha "${ECO_PIN_JDK_SHA256_${_key}}")
        string(REPLACE "+" "%2B" _tag "jdk-${ECO_PIN_JDK_VERSION}")
        string(REPLACE "+" "_" _file_version "${ECO_PIN_JDK_VERSION}")
        set(_file "OpenJDK${ECO_PIN_JDK_FEATURE}U-jdk_${_arch}_${_os}_hotspot_${_file_version}.${_ext}")
        set(_url "https://github.com/adoptium/temurin${ECO_PIN_JDK_FEATURE}-binaries/releases/download/${_tag}/${_file}")
        # Named by the pin, so moving the pin (version or hash) re-fetches.
        string(SUBSTRING "${_sha}" 0 12 _sha12)
        set(_stamp "${_dir}/.eco-jdk-${_file_version}-${_sha12}")
        foreach(_v RETRIES:3 TIMEOUT:600 INACTIVITY_TIMEOUT:60)
            string(REPLACE ":" ";" _v "${_v}")
            list(GET _v 0 _name)
            list(GET _v 1 _default)
            if(DEFINED ECO_FETCH_${_name})   # compiler/cmake/toolchain.cmake's tunables
                set(_${_name} "${ECO_FETCH_${_name}}")
            else()
                set(_${_name} "${_default}")
            endif()
        endforeach()
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/toolchain/cache")
        add_custom_command(
            OUTPUT "${_stamp}"
            COMMAND "${CMAKE_COMMAND}"
                "-DURL=${_url}" "-DSHA256=${_sha}"
                "-DARCHIVE=${CMAKE_BINARY_DIR}/toolchain/cache/${_file}"
                "-DDIR=${_dir}" "-DHOME_SUFFIX=${_home_suffix}" "-DSTAMP=${_stamp}"
                "-DFEATURE=${ECO_PIN_JDK_FEATURE}" "-DRETRIES=${_RETRIES}"
                "-DTIMEOUT=${_TIMEOUT}" "-DINACTIVITY_TIMEOUT=${_INACTIVITY_TIMEOUT}"
                -P "${CMAKE_CURRENT_LIST_FILE}"
            COMMENT "Fetching JDK ${ECO_PIN_JDK_VERSION} (Temurin, ${_os} ${_arch})"
            USES_TERMINAL
            VERBATIM)
        add_custom_target(jvm-jdk DEPENDS "${_stamp}")
        set(ECO_JDK_DEPENDS "${_stamp}")
        message(STATUS "JVM backend: JDK ${ECO_PIN_JDK_VERSION} in ${_home} (fetched by target jvm-jdk)")
    endif()
endif()

set(ECO_JAVA_HOME "${_home}" CACHE PATH "Home of the JVM backend's JDK (set by cmake/EcoJdk.cmake)" FORCE)
foreach(_tool JAVA:java JAVAC:javac JAR:jar JAVAP:javap)
    string(REPLACE ":" ";" _tool "${_tool}")
    list(GET _tool 0 _var)
    list(GET _tool 1 _exe)
    set(ECO_${_var} "${_home}/bin/${_exe}${CMAKE_EXECUTABLE_SUFFIX}" CACHE FILEPATH
        "The JVM backend's ${_exe} (set by cmake/EcoJdk.cmake; choose the JDK with ECO_JDK_HOME)" FORCE)
endforeach()
