# Reads deps/versions.env, the one file eco's pinned versions are written in, into ECO_PIN_<KEY>
# variables (ECO_PIN_LLVM_COMMIT, ECO_PIN_MAX_VERSION, ECO_PIN_UV_VERSION, ...), and makes CMake
# reconfigure when it, or MAX's lock, changes. See scripts/deps.sh and plans/llvm-24-upgrade.md §1.
# The JDK pins (ECO_PIN_JDK_FEATURE, ECO_PIN_JDK_VERSION, ECO_PIN_JDK_SHA256_<OS>_<ARCH>) are not
# required here: only the JVM backend reads them, and cmake/EcoJdk.cmake checks them itself.
# Guarded per directory, not globally: the ECO_PIN_ variables are directory-scoped, so every
# directory that includes this file (runtime/src/codegen via EcoLlvmPin.cmake, jvm/ via
# EcoJdk.cmake, ...) must read the file itself; a GLOBAL guard would leave all but the first
# without them.
include_guard(DIRECTORY)

set(_eco_versions_file "${CMAKE_SOURCE_DIR}/deps/versions.env")
if(NOT EXISTS "${_eco_versions_file}")
    message(FATAL_ERROR "deps/versions.env is missing: eco's pinned versions live there")
endif()
file(STRINGS "${_eco_versions_file}" _eco_version_lines REGEX "^[A-Z][A-Z0-9_]*=")
foreach(_line IN LISTS _eco_version_lines)
    string(REGEX MATCH "^([A-Z][A-Z0-9_]*)=(.*)$" _ "${_line}")
    string(STRIP "${CMAKE_MATCH_2}" _value)
    set(ECO_PIN_${CMAKE_MATCH_1} "${_value}")
endforeach()
foreach(_key LLVM_COMMIT LLVM_FOLLOWS MAX_VERSION UV_VERSION PYTHON_VERSION)
    if(NOT DEFINED ECO_PIN_${_key} OR ECO_PIN_${_key} STREQUAL "")
        message(FATAL_ERROR "deps/versions.env does not set ${_key}")
    endif()
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_eco_versions_file}" "${CMAKE_SOURCE_DIR}/deps/max/uv.lock")
