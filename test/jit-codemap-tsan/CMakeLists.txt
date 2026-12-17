# The JIT code map under ThreadSanitizer (plans/eco-run-jit-15-tooling-and-release.md, review
# round 2026-12-17): runtime/src/jit/JitCodeMap.cpp, which is LLVM-free, and a driver, nothing
# else. A STANDALONE project built with g++ (the clang here has no TSan runtime), as
# test/jit-scheduler-tsan. The main build's target `jit-codemap-tsan` (test/CMakeLists.txt,
# EXCLUDE_FROM_ALL) configures and builds it into build/test/jit-codemap-tsan/:
#
#   cmake --build build --target jit-codemap-tsan
#   build/test/jit-codemap-tsan/jit-codemap-tsan
#
# Pass: "ok", exit 0, no "WARNING: ThreadSanitizer".
cmake_minimum_required(VERSION 3.20)
project(jit_codemap_tsan CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)
set(ECO_JIT ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/src/jit)
add_executable(jit-codemap-tsan codemap_race.cpp ${ECO_JIT}/JitCodeMap.cpp)
target_include_directories(jit-codemap-tsan PRIVATE ${ECO_JIT})
target_compile_options(jit-codemap-tsan PRIVATE -fsanitize=thread -O1 -g -UNDEBUG)
target_link_options(jit-codemap-tsan PRIVATE -fsanitize=thread)
target_link_libraries(jit-codemap-tsan PRIVATE Threads::Threads)
