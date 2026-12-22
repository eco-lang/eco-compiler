# Tier publication under ThreadSanitizer (plans/eco-run-tiering-03-concurrent-publication.md,
# Step 10, HEAP_105): the structures a link made while the mutator runs shares with it, and a
# driver. runtime/src/jit/CodeSlab.cpp (with LLVMSupport, which is not instrumented: that costs
# missed reports inside LLVM only), runtime/src/jit/EcoCoreSync.cpp, runtime/src/jit/EcoSlot.h and
# runtime/src/allocator/StackMap.cpp, and runtime/src/jit/EcoHotSampler.cpp for the sample ring and
# the address index of hot detection (plans/eco-run-tiering-05-hot-sampler.md, SYS_014), all
# unchanged. A STANDALONE project built with g++ (the
# clang here has no TSan runtime), as test/jit-codemap-tsan. The main build's target
# `jit-tier-tsan` (test/CMakeLists.txt, EXCLUDE_FROM_ALL) configures and builds it into
# build/test/jit-tier-tsan/, passing the LLVM the main build uses:
#
#   cmake --build build --target jit-tier-tsan
#   build/test/jit-tier-tsan/jit-tier-tsan
#
# Pass: "ok slots", "ok slab-pages", "ok coresync", "ok stackmap", "ok index", "ok ring", the
# count, either, swap, lazy and profile arms (runtime/src/jit/EcoUnitProfile.cpp, CGEN_112), "ok",
# exit 0, no
# "WARNING: ThreadSanitizer".
#
# What it cannot see: ThreadSanitizer instruments neither JIT-emitted code nor mprotect nor
# instruction fetch, and the slot operations are atomic. The hazards themselves (code running on
# a page a link re-protects; a slot read before the barrier) are covered by the forked-child cases
# JitTier/PackedLinkFaultsRunningCode, JitTier/FreshPagesKeepCodeRunning,
# JitTier/LinkFreshWhileRunning and JitTier/RedirectWhileRunning (test/jit/JitTierTest.cpp).
cmake_minimum_required(VERSION 3.20)
project(jit_tier_tsan CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)
find_package(LLVM REQUIRED CONFIG)
llvm_map_components_to_libnames(ECO_TSAN_LLVM_LIBS support)
set(ECO_JIT ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/src/jit)
set(ECO_ALLOCATOR ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/src/allocator)
add_executable(jit-tier-tsan tier_race.cpp ${ECO_JIT}/CodeSlab.cpp ${ECO_JIT}/EcoCoreSync.cpp
    ${ECO_JIT}/EcoHotSampler.cpp ${ECO_JIT}/EcoUnitCounters.cpp ${ECO_JIT}/EcoLoopSwapPage.cpp
    ${ECO_JIT}/EcoUnitProfile.cpp ${ECO_ALLOCATOR}/StackMap.cpp)
# ${ECO_JIT}/.. for EcoHotSampler.cpp's "platform/SignalReserve.hpp" (constants only).
target_include_directories(jit-tier-tsan PRIVATE ${ECO_JIT} ${ECO_ALLOCATOR} ${ECO_JIT}/..)
target_include_directories(jit-tier-tsan SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(jit-tier-tsan PRIVATE ECO_PUBLIC_UNWIND_LOCKED=1)
target_compile_options(jit-tier-tsan PRIVATE -fsanitize=thread -O1 -g -UNDEBUG -fno-rtti)
target_link_options(jit-tier-tsan PRIVATE -fsanitize=thread)
target_link_libraries(jit-tier-tsan PRIVATE ${ECO_TSAN_LLVM_LIBS} Threads::Threads)
