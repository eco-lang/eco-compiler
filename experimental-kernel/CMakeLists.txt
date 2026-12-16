cmake_minimum_required(VERSION 3.16)
project(eco-experimental LANGUAGES CXX)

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

# Eco Experimental C++ implementation: the kernels of the eco/experimental Elm package
# (plans/eco-experimental-package.md), modelled on system-kernel/. One static library per kernel
# module, named EcoExperimental_<Module>. The module list is ECO_EXPERIMENTAL_MODS in
# runtime/src/codegen/CMakeLists.txt, which also feeds the AOT link line (EcoBootConfig.h), the
# eco-boot-native dependencies and the bundle install rules, as ECO_SYSTEM_MODS does for eco/system.
#
# The kernels use eco/system's helper header (eco-system/Core/Core.hpp), so every module links
# EcoSystem_Core and sees system-kernel/src, as an eco/system module does.

set(RUNTIME_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/src)
set(ECO_KERNEL_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../eco-kernel/src)
set(ECO_SYSTEM_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../system-kernel/src)

# eco_experimental_module(<Mod> <sources...>)
function(eco_experimental_module mod)
    add_library(EcoExperimental_${mod} STATIC ${ARGN})
    target_include_directories(EcoExperimental_${mod} PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${ECO_SYSTEM_INCLUDE_DIR}
        ${RUNTIME_INCLUDE_DIR}
        ${ECO_KERNEL_INCLUDE_DIR})
    target_compile_features(EcoExperimental_${mod} PUBLIC cxx_std_20)
    target_link_libraries(EcoExperimental_${mod} PUBLIC EcoSystem_Core)
    if(ECO_ASSERTS_ON)
        target_compile_options(EcoExperimental_${mod} PRIVATE -UNDEBUG)
    endif()
endfunction()

#------------------------------------------------------------------------------
# Per-module static libraries
#------------------------------------------------------------------------------

# Dynamic's kernels (plans/dynamic.md), over the runtime's Dynamic object and type-graph readers.
eco_experimental_module(Dynamic
    src/eco-experimental/Dynamic/DynamicExports.cpp)
# Json.Auto's kernels (plans/json-value-native-representation.md), over the runtime's Json.Auto mapping;
# elm/json's interpreter (ElmKernel_Json) runs the decoder node.
eco_experimental_module(JsonAuto
    src/eco-experimental/JsonAuto/JsonAutoExports.cpp)

# Every module listed in ECO_EXPERIMENTAL_MODS must have a target here.
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    if(NOT TARGET EcoExperimental_${mod})
        message(FATAL_ERROR "eco-experimental: ECO_EXPERIMENTAL_MODS lists ${mod} but EcoExperimental_${mod} is not defined")
    endif()
endforeach()

#------------------------------------------------------------------------------
# Combined convenience library
#------------------------------------------------------------------------------

add_library(EcoExperimental INTERFACE)
foreach(mod ${ECO_EXPERIMENTAL_MODS})
    target_link_libraries(EcoExperimental INTERFACE EcoExperimental_${mod})
endforeach()
