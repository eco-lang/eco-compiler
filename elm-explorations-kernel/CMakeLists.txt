cmake_minimum_required(VERSION 3.16)
project(elm-explorations LANGUAGES C CXX)

# The kernels' Java implementation (jvm/src/eco/kernel/explorations/<jpkg>/) joins eco-runtime.jar
# (runtime/jvm/CMakeLists.txt, cmake/EcoJvm.cmake). runtime/src/codegen/jvm/JvmSymbols.cpp binds
# Elm_Kernel_<Module>_* of an explorations module to eco.kernel.explorations.<jpkg>.<Module>, through
# a kernelBindingRules() row per package placed before the Elm_Kernel_ catch-all.
if(ECO_JVM_BACKEND)
    eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)
    # The markdown kernel's parser (eco.kernel.explorations.markdown.Markdown): commonmark-java 0.33.0,
    # vendored with a local patch (vendor/commonmark-java/README.md), compiled without eco's lint.
    eco_jvm_add_vendor_sources(${CMAKE_CURRENT_SOURCE_DIR}/vendor/commonmark-java/src
        RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/vendor/commonmark-java/resources)
endif()

# The C++ kernels belong to the native backend (ECO_NATIVE_BACKEND, the root CMakeLists.txt).
if(NOT ECO_NATIVE_BACKEND)
    return()
endif()

# elm-explorations C++ implementation: the kernels of the elm-explorations packages
# (linear-algebra, webgl, test, markdown, benchmark; plans/eco-0.3.0-elm-explorations.md), modelled
# on experimental-kernel/. This folder is not an Elm package: the Elm sources and the JS kernels come
# from the package registry, so only the archives ship.
#
# One static library per kernel module, named ElmExplorations_<Module>. The module list is
# ECO_EXPLORATIONS_KERNEL_MODS in runtime/src/codegen/CMakeLists.txt, which also feeds the AOT link
# line (EcoBootConfig.h), the eco-boot-native dependencies, the bundle install rules, the `eco` link
# and the JIT test hosts (whole-archived by eco_test_link_eco_system in test/CMakeLists.txt), as
# ECO_EXPERIMENTAL_MODS does for eco/experimental. README.md holds the kernel-wiring checklist.
#
# The symbols are Elm_Kernel_<Module>_<name>, the prefix of the Elm kernels, so a module name must
# never equal an ECO_ELM_KERNEL_MODS name (test/scripts/check-kernel-homes.sh).

set(RUNTIME_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/src)
set(ELM_KERNEL_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../elm-kernel/src)

# elm_explorations_module(<Mod> <sources...>)
#
# A module links PRIVATE only the ElmKernel_<X> archives whose symbols it calls, after this call:
#     target_link_libraries(ElmExplorations_<Mod> PRIVATE ElmKernel_Scheduler)
# never PUBLIC ElmKernel (the INTERFACE library of every Elm kernel archive): the test hosts
# whole-archive these targets, and a public INTERFACE dependency would drag every Elm kernel archive
# into the link a second time, around the whole-archive bracket. The test hosts and every install
# already link the Elm archives.
function(elm_explorations_module mod)
    add_library(ElmExplorations_${mod} STATIC ${ARGN})
    # elm-kernel/src for ExportHelpers.hpp, KernelExports.h, virtual-dom/VirtualDomLayout.hpp and
    # NotSupportedNatively.hpp; runtime/src/platform for the Task binding (TaskBinding.hpp).
    target_include_directories(ElmExplorations_${mod} PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${ELM_KERNEL_INCLUDE_DIR}
        ${RUNTIME_INCLUDE_DIR}
        ${RUNTIME_INCLUDE_DIR}/platform)
    target_compile_features(ElmExplorations_${mod} PUBLIC cxx_std_20)
    if(ECO_ASSERTS_ON)
        target_compile_options(ElmExplorations_${mod} PRIVATE -UNDEBUG)
    endif()
endfunction()

#------------------------------------------------------------------------------
# Per-module static libraries
#------------------------------------------------------------------------------

# Each kernel sub-plan adds its elm_explorations_module() calls here, in package order:
# linear-algebra, webgl, test, markdown, benchmark.

# linear-algebra: MJS, the 86 kernels of Math.Vector2/3/4 and Math.Matrix4 over F64 tensors (HEAP_099,
# plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md). It includes eco/experimental's
# header-only eco-experimental/Tensor/TensorOps.hpp (ruling M7): an include path only, no library
# dependency. No FMA contraction (ruling M6): the source says `#pragma clang fp contract(off)`, and the
# flag below says it again for the whole target (clang-cl spells it /clang:-ffp-contract=off).
elm_explorations_module(MJS src/linear-algebra/MJSExports.cpp)
target_include_directories(ElmExplorations_MJS PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../experimental-kernel/src)
if(MSVC)
    target_compile_options(ElmExplorations_MJS PRIVATE /clang:-ffp-contract=off)
else()
    target_compile_options(ElmExplorations_MJS PRIVATE -ffp-contract=off)
endif()

# webgl: WebGL (shader, entity, toHtml, the enable kernels) and Texture (load, size), the kernels of
# elm-explorations/webgl (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2: nothing
# renders). WebGL builds its canvas through VirtualDom.node, Texture fails its Task through
# Scheduler.fail.
elm_explorations_module(WebGL src/webgl/WebGLExports.cpp)
target_link_libraries(ElmExplorations_WebGL PRIVATE ElmKernel_VirtualDom)
elm_explorations_module(Texture src/webgl/TextureExports.cpp)
target_link_libraries(ElmExplorations_Texture PRIVATE ElmKernel_Scheduler)

# test: Test (runThunk) and HtmlAsJson (Test.Html's view of an Html value), the kernels of
# elm-explorations/test (plans/eco-0.3.0-elm-explorations-05-test-kernels.md). HtmlAsJson builds
# Json.Values through elm/json's kernel (emptyObject, addField, wrap, map1), so it links ElmKernel_Json.
elm_explorations_module(Test src/test/TestExports.cpp)
elm_explorations_module(HtmlAsJson src/test/HtmlAsJsonExports.cpp)
target_link_libraries(ElmExplorations_HtmlAsJson PRIVATE ElmKernel_Json)

# markdown: Markdown (toHtml), the kernel of elm-explorations/markdown
# (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md). MarkdownTree.cpp parses with md4c 0.6.0,
# vendored with a local patch (vendor/md4c/README.md) and built here as the OBJECT library eco_md4c,
# whose objects go into the archive (as a *.c.o member, which check-kernel-c-symbols.sh exempts).
# Third-party C: warnings off, hidden visibility, and md4c's one global name that is not md_*,
# entity_lookup, renamed so it cannot clash with another library's symbol at link time (the PUBLIC
# definition renames the calls in MarkdownTree.cpp too). MarkdownExports.cpp builds the nodes through
# the VirtualDom kernel (ElmKernel_VirtualDom, already in every link).
add_library(eco_md4c OBJECT vendor/md4c/md4c.c vendor/md4c/entity.c)
target_include_directories(eco_md4c PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/vendor/md4c)
target_compile_definitions(eco_md4c PUBLIC entity_lookup=eco_md4c_entity_lookup)
set_target_properties(eco_md4c PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
if(MSVC)
    target_compile_options(eco_md4c PRIVATE /w)
else()
    target_compile_options(eco_md4c PRIVATE -w)
endif()
elm_explorations_module(Markdown src/markdown/MarkdownExports.cpp src/markdown/MarkdownTree.cpp)
# An OBJECT library linked directly adds its objects to the archive, and its include path and
# definition to the module's sources.
target_link_libraries(ElmExplorations_Markdown PRIVATE eco_md4c)

# benchmark: Benchmark (operation, sample), the kernel of elm-explorations/benchmark
# (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md). It calls only the runtime (the Task binding,
# the scheduler, closure application), no Elm kernel archive.
elm_explorations_module(Benchmark src/benchmark/BenchmarkExports.cpp)

# Every module listed in ECO_EXPLORATIONS_KERNEL_MODS must have a target here.
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    if(NOT TARGET ElmExplorations_${mod})
        message(FATAL_ERROR "elm-explorations: ECO_EXPLORATIONS_KERNEL_MODS lists ${mod} but ElmExplorations_${mod} is not defined")
    endif()
endforeach()

#------------------------------------------------------------------------------
# Combined convenience library
#------------------------------------------------------------------------------

add_library(ElmExplorations INTERFACE)
foreach(mod ${ECO_EXPLORATIONS_KERNEL_MODS})
    target_link_libraries(ElmExplorations INTERFACE ElmExplorations_${mod})
endforeach()
