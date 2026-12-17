# The kernels of the eco/test package (Eco.Kernel.TestRunner, the eco-test worker:
# plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md), modelled on experimental-kernel/.
#
# Added from the root CMakeLists.txt together with the other kernel folders, before runtime/jvm (which compiles
# every registered Java root into eco-runtime.jar) and before compiler/ (whose `eco` link takes every kernel
# library that exists then). eco-test/CMakeLists.txt itself comes after the compiler, so it cannot define them.
#
#   EcoTest_<Module>   one static library per module of ECO_TEST_MODS (runtime/src/codegen/CMakeLists.txt), linked
#                      into every native consumer as EcoExperimental_<Module> is (AOT link line, eco-boot-native,
#                      the eco link, the test binaries, the bundle).
#   EcoTest            an INTERFACE library of them all.
#
# The Java kernel (eco-test/package/jvm/src, package eco.kernel.test) joins eco-runtime.jar.

set(ECO_TEST_PACKAGE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)

if(ECO_JVM_BACKEND)
    eco_jvm_add_sources(${ECO_TEST_PACKAGE_DIR}/jvm/src)
endif()

if(NOT ECO_NATIVE_BACKEND)
    return()
endif()

# eco_test_kernel_module(<Mod> <sources...>): the static library EcoTest_<Mod>. It uses eco/system's helper header
# (eco-system/Core/Core.hpp), the protocol headers of eco-test/src (ResultFrames.hpp, Slot.hpp) and JsonTape
# (elm-kernel/src/json, as "json/JsonTape.hpp").
function(eco_test_kernel_module mod)
    add_library(EcoTest_${mod} STATIC ${ARGN})
    target_include_directories(EcoTest_${mod} PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/system-kernel/src
        ${CMAKE_SOURCE_DIR}/runtime/src
        ${CMAKE_SOURCE_DIR}/eco-kernel/src)
    target_include_directories(EcoTest_${mod} PRIVATE
        ${CMAKE_SOURCE_DIR}/eco-test/src
        ${CMAKE_SOURCE_DIR}/elm-kernel/src)
    target_compile_features(EcoTest_${mod} PUBLIC cxx_std_20)
    target_link_libraries(EcoTest_${mod} PUBLIC EcoSystem_Core)
    if(ECO_ASSERTS_ON)
        target_compile_options(EcoTest_${mod} PRIVATE -UNDEBUG)
    endif()
endfunction()

eco_test_kernel_module(TestRunner
    TestRunner/TestRunnerCore.cpp
    TestRunner/TestRunnerExports.cpp)

foreach(mod ${ECO_TEST_MODS})
    if(NOT TARGET EcoTest_${mod})
        message(FATAL_ERROR "eco-test/package/cpp: ECO_TEST_MODS lists ${mod} but EcoTest_${mod} is not defined")
    endif()
endforeach()

add_library(EcoTest INTERFACE)
foreach(mod ${ECO_TEST_MODS})
    target_link_libraries(EcoTest INTERFACE EcoTest_${mod})
endforeach()
