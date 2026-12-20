# The lazy JIT's scheduler under ThreadSanitizer (plans/eco-run-jit-05-lazy-engine.md, step 8):
# runtime/src/jit/EcoUnitScheduler.cpp, which is LLVM-free, and a driver, nothing else. A
# STANDALONE project built with g++ (the clang here has no TSan runtime), as test/gc-heap-tsan.
# The main build's target `jit-scheduler-tsan` (test/CMakeLists.txt, EXCLUDE_FROM_ALL)
# configures and builds it into build/test/jit-scheduler-tsan/:
#
#   cmake --build build --target jit-scheduler-tsan
#   build/test/jit-scheduler-tsan/jit-scheduler-tsan
#
# Pass: "ok", exit 0, no "WARNING: ThreadSanitizer".
cmake_minimum_required(VERSION 3.20)
project(jit_scheduler_tsan CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)
set(ECO_JIT ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/src/jit)
add_executable(jit-scheduler-tsan scheduler_race.cpp ${ECO_JIT}/EcoUnitScheduler.cpp
               ${ECO_JIT}/EcoLoadLatch.cpp)
target_include_directories(jit-scheduler-tsan PRIVATE ${ECO_JIT})
target_compile_options(jit-scheduler-tsan PRIVATE -fsanitize=thread -O1 -g -UNDEBUG)
target_link_options(jit-scheduler-tsan PRIVATE -fsanitize=thread)
target_link_libraries(jit-scheduler-tsan PRIVATE Threads::Threads)
