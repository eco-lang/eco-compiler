cmake_minimum_required(VERSION 3.16)
project(elm-kernel LANGUAGES CXX)

# The kernels' Java implementation (jvm/src, package folders inside) joins eco-runtime.jar
# (runtime/jvm/CMakeLists.txt, cmake/EcoJvm.cmake). It stays out of src/, the Elm package's source
# directory, so a copy of the package carries no Java.
if(ECO_JVM_BACKEND)
    eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)
endif()

# The C++ kernels belong to the native backend (ECO_NATIVE_BACKEND, the root CMakeLists.txt).
if(NOT ECO_NATIVE_BACKEND)
    return()
endif()

# Elm Kernel C++ Implementation
# Provides kernel functions with C-linkage exports for LLVM JIT

# Runtime include directory (for allocator headers)
set(RUNTIME_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/src)

# Vendor include directory (for SRELL)
set(VENDOR_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor)

# libcurl + OpenSSL are hard dependencies of the HTTP module.
# Under ECO_STATIC the vendored libcurl_static target is created by the
# top-level CMakeLists.txt before this subdirectory is added, so we just mark
# CURL as found (mirrors eco-kernel/CMakeLists.txt); otherwise require the
# system package.
if(ECO_STATIC OR WIN32)
    set(CURL_FOUND TRUE)
else()
    find_package(CURL REQUIRED)
endif()
# OpenSSL is eliminated on Windows — see plans/build-on-windows.md
# (Dependency stack); ElmKernel_Http uses schannel via the vendored curl.
if(NOT WIN32)
    find_package(OpenSSL REQUIRED)
endif()

#------------------------------------------------------------------------------
# Per-module static libraries
#------------------------------------------------------------------------------

# Basics module
add_library(ElmKernel_Basics STATIC
    src/core/Basics.cpp
    src/core/BasicsExports.cpp
)
target_include_directories(ElmKernel_Basics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Basics PUBLIC cxx_std_20)

# Bitwise module
add_library(ElmKernel_Bitwise STATIC
    src/core/Bitwise.cpp
    src/core/BitwiseExports.cpp
)
target_include_directories(ElmKernel_Bitwise PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Bitwise PUBLIC cxx_std_20)

# Char module
add_library(ElmKernel_Char STATIC
    src/core/Char.cpp
    src/core/CharExports.cpp
)
target_include_directories(ElmKernel_Char PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Char PUBLIC cxx_std_20)

# String module
add_library(ElmKernel_String STATIC
    src/core/String.cpp
    src/core/StringExports.cpp
)
target_include_directories(ElmKernel_String PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_String PUBLIC cxx_std_20)

# List module
add_library(ElmKernel_List STATIC
    src/core/List.cpp
    src/core/ListExports.cpp
)
target_include_directories(ElmKernel_List PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_List PUBLIC cxx_std_20)

# Utils module
add_library(ElmKernel_Utils STATIC
    src/core/Utils.cpp
    src/core/UtilsExports.cpp
)
target_include_directories(ElmKernel_Utils PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Utils PUBLIC cxx_std_20)

# JsArray module
add_library(ElmKernel_JsArray STATIC
    src/core/JsArray.cpp
    src/core/JsArrayExports.cpp
)
target_include_directories(ElmKernel_JsArray PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_JsArray PUBLIC cxx_std_20)

# Debug module
add_library(ElmKernel_Debug STATIC
    src/core/DebugExports.cpp
)
target_include_directories(ElmKernel_Debug PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Debug PUBLIC cxx_std_20)

# Scheduler module
add_library(ElmKernel_Scheduler STATIC
    src/core/SchedulerExports.cpp
)
target_include_directories(ElmKernel_Scheduler PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
target_compile_features(ElmKernel_Scheduler PUBLIC cxx_std_20)

# Platform module
add_library(ElmKernel_Platform STATIC
    src/core/Platform.cpp
    src/core/PlatformExports.cpp
    src/core/TaskEffectManager.cpp
    src/random/RandomEffectManager.cpp
)
target_include_directories(ElmKernel_Platform PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
target_compile_features(ElmKernel_Platform PUBLIC cxx_std_20)

# Process module
add_library(ElmKernel_Process STATIC
    src/core/Process.cpp
    src/core/ProcessExports.cpp
)
target_include_directories(ElmKernel_Process PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
target_compile_features(ElmKernel_Process PUBLIC cxx_std_20)

# VirtualDom module
# plans/elm-html-native-kernel.md: the heap DOM model (VirtualDomExports), the
# 1.0.5 XSS filters, and the HTML writer that eco/system's Http.Dom and
# setBodyAsHtml call (writeHtml).
add_library(ElmKernel_VirtualDom STATIC
    src/virtual-dom/VirtualDomExports.cpp
    src/virtual-dom/XssFilters.cpp
    src/virtual-dom/HtmlWriter.cpp
)
target_include_directories(ElmKernel_VirtualDom PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_VirtualDom PUBLIC cxx_std_20)
target_link_libraries(ElmKernel_VirtualDom PUBLIC ElmKernel_Json)

# Json module
add_library(ElmKernel_Json STATIC
    src/json/JsonExports.cpp
    src/json/JsonRead.cpp
    src/json/JsonWrite.cpp
)
target_include_directories(ElmKernel_Json PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${VENDOR_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Json PUBLIC cxx_std_20)

# Browser module
add_library(ElmKernel_Browser STATIC
    src/browser/BrowserExports.cpp
)
target_include_directories(ElmKernel_Browser PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Browser PUBLIC cxx_std_20)

# Bytes module
add_library(ElmKernel_Bytes STATIC
    src/bytes/BytesExports.cpp
)
target_include_directories(ElmKernel_Bytes PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Bytes PUBLIC cxx_std_20)
# Bytes.Decode failure is a C++ throw caught in Elm_Kernel_Bytes_decode around
# a call to the extern "C" eco_apply_closure_typed. Under MSVC-model /EHsc
# ("extern C functions never throw") that try/catch may be optimised away, so
# use /EHs with /EHc- for this target (plans/bytes-decode-failure-unwind.md).
if(MSVC)
    target_compile_options(ElmKernel_Bytes PRIVATE /EHs /EHc-)
endif()

# File module
add_library(ElmKernel_File STATIC
    src/file/FileExports.cpp
)
target_include_directories(ElmKernel_File PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_File PUBLIC cxx_std_20)

# Http module
add_library(ElmKernel_Http STATIC
    src/http/HttpExports.cpp
    src/http/HttpEffectManager.cpp
)
target_include_directories(ElmKernel_Http PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
if(WIN32)
    # Windows: vendored libcurl (schannel TLS). OpenSSL is eliminated —
    # see plans/build-on-windows.md. ws2_32 / crypt32 / bcrypt / secur32
    # are pulled in by curl's schannel backend through its CMakeLists.
    target_link_libraries(ElmKernel_Http PRIVATE libcurl_static)
elseif(ECO_STATIC)
    # eco-kernel vendors libcurl from source under ECO_STATIC (Debian
    # ships libcurl.a but no .a counterparts for its transitive deps:
    # nghttp2/idn2/psl/gssapi_krb5/brotli/zstd/etc). The vendored target
    # is `libcurl_static`. Linking the system CURL::libcurl here would
    # pull /usr/lib/x86_64-linux-gnu/libcurl.a back into the eco link
    # line, dragging those unresolvable transitive deps with it.
    target_link_libraries(ElmKernel_Http PRIVATE libcurl_static OpenSSL::SSL OpenSSL::Crypto)
else()
    target_link_libraries(ElmKernel_Http PRIVATE CURL::libcurl OpenSSL::SSL OpenSSL::Crypto)
endif()
target_compile_features(ElmKernel_Http PUBLIC cxx_std_20)

# Parser module
add_library(ElmKernel_Parser STATIC
    src/parser/ParserExports.cpp
)
target_include_directories(ElmKernel_Parser PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Parser PUBLIC cxx_std_20)

# Regex module
add_library(ElmKernel_Regex STATIC
    src/regex/RegexExports.cpp
)
target_include_directories(ElmKernel_Regex PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${VENDOR_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Regex PUBLIC cxx_std_20)
# Regex.replace calls the replacer through the extern "C" eco_apply_closure, and
# an exception thrown out of it must propagate past the StackRootGuards that
# root the closure, subject and match. Under MSVC-model /EHsc ("extern C
# functions never throw") those guards' unwind cleanups may be dropped, so use
# /EHs with /EHc- as ElmKernel_Bytes does.
if(MSVC)
    target_compile_options(ElmKernel_Regex PRIVATE /EHs /EHc-)
endif()

# Time module
add_library(ElmKernel_Time STATIC
    src/time/Time.cpp
    src/time/TimeExports.cpp
    src/time/TimeEffectManager.cpp
)
target_include_directories(ElmKernel_Time PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
target_compile_features(ElmKernel_Time PUBLIC cxx_std_20)

# Url module
add_library(ElmKernel_Url STATIC
    src/url/UrlExports.cpp
)
target_include_directories(ElmKernel_Url PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
)
target_compile_features(ElmKernel_Url PUBLIC cxx_std_20)

# Effect Manager Registry
add_library(ElmKernel_EffectRegistry STATIC
    src/EffectManagerRegistry.cpp
)
target_include_directories(ElmKernel_EffectRegistry PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${RUNTIME_INCLUDE_DIR}
    ${RUNTIME_INCLUDE_DIR}/platform
)
target_compile_features(ElmKernel_EffectRegistry PUBLIC cxx_std_20)

#------------------------------------------------------------------------------
# Combined convenience library
#------------------------------------------------------------------------------

add_library(ElmKernel INTERFACE)
target_link_libraries(ElmKernel INTERFACE
    ElmKernel_Basics
    ElmKernel_Bitwise
    ElmKernel_Char
    ElmKernel_String
    ElmKernel_List
    ElmKernel_Utils
    ElmKernel_JsArray
    ElmKernel_Debug
    ElmKernel_Scheduler
    ElmKernel_Platform
    ElmKernel_Process
    ElmKernel_VirtualDom
    ElmKernel_Json
    ElmKernel_Browser
    ElmKernel_Bytes
    ElmKernel_File
    ElmKernel_Http
    ElmKernel_Parser
    ElmKernel_Regex
    ElmKernel_Time
    ElmKernel_Url
    ElmKernel_EffectRegistry
)

# Asserts on iff ECO_ASSERTS_ON (default ON for non-Release).
if(ECO_ASSERTS_ON)
    foreach(target
        ElmKernel_Basics ElmKernel_Bitwise ElmKernel_Char ElmKernel_String
        ElmKernel_List ElmKernel_Utils ElmKernel_JsArray ElmKernel_Debug
        ElmKernel_Scheduler ElmKernel_Platform ElmKernel_Process
        ElmKernel_VirtualDom ElmKernel_Json ElmKernel_Browser ElmKernel_Bytes
        ElmKernel_File ElmKernel_Http ElmKernel_Parser ElmKernel_Regex
        ElmKernel_Time ElmKernel_Url ElmKernel_EffectRegistry
    )
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endforeach()
endif()

# ECO_KERNEL_DEBUG: stderr tracing in the Elm HTTP effect manager. See
# src/KernelDebug.hpp for the ECO_KLOG macro.
if(ECO_KERNEL_DEBUG)
    target_compile_definitions(ElmKernel_Http PRIVATE ECO_KERNEL_DEBUG)
endif()

#------------------------------------------------------------------------------
# Unit tests for the time code (the time effect manager's GC rooting,
# test/elm-kernel-time/TimeKernelTest.cpp). The `test` binary does not
# link elm-kernel, so these run in their own binary, set up like
# eco-system-core-test (CoreCheck.hpp checks, ChildScenario.hpp children).
#   cmake --build <dir> --target elm-kernel-time-test
#   <dir>/elm-kernel/elm-kernel-time-test
#------------------------------------------------------------------------------

if(NOT WIN32 AND TARGET EcoRuntimeStatic)
    find_package(Threads REQUIRED)
    add_executable(elm-kernel-time-test EXCLUDE_FROM_ALL
        ${CMAKE_CURRENT_SOURCE_DIR}/../test/elm-kernel-time/ElmKernelTimeTest.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../test/elm-kernel-time/TimeKernelTest.cpp)
    target_compile_features(elm-kernel-time-test PRIVATE cxx_std_20)
    target_link_libraries(elm-kernel-time-test PRIVATE
        ElmKernel_Time ElmKernel_Platform ElmKernel_Scheduler ElmKernel_EffectRegistry
        EcoRuntimeStatic Threads::Threads)
    if(ECO_ASSERTS_ON)
        target_compile_options(elm-kernel-time-test PRIVATE -UNDEBUG)
    endif()
endif()
