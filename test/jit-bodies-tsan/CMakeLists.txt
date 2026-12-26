# The bodies of functions that eco-run reads when they are needed, under ThreadSanitizer (CGEN_106, CGEN_120):
# runtime/src/codegen/Passes/EcoDeferredBodies.cpp, unchanged, and a driver. MLIR and LLVM are the main build's and are not
# instrumented; bodies_race.cpp says what is seen all the same. A STANDALONE project built with g++ (the clang here has no
# TSan runtime), as test/jit-tier-tsan. The main build's target `jit-bodies-tsan` (test/CMakeLists.txt, not in ALL)
# configures and builds it into build/test/jit-bodies-tsan/:
#
#   cmake --build build --target jit-bodies-tsan
#   build/test/jit-bodies-tsan/jit-bodies-tsan
#
# Pass: "ok" at the end, exit 0, no "WARNING: ThreadSanitizer". With the argument `broken` it must give such a warning.
cmake_minimum_required(VERSION 3.20)
project(jit_bodies_tsan C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)
find_package(MLIR REQUIRED CONFIG)
set(ECO_CODEGEN ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/src/codegen)
add_executable(jit-bodies-tsan bodies_race.cpp ${ECO_CODEGEN}/Passes/EcoDeferredBodies.cpp)
target_include_directories(jit-bodies-tsan PRIVATE ${ECO_CODEGEN})
target_include_directories(jit-bodies-tsan SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${MLIR_INCLUDE_DIRS})
target_compile_options(jit-bodies-tsan PRIVATE -fsanitize=thread -O1 -g -fno-rtti)
target_link_options(jit-bodies-tsan PRIVATE -fsanitize=thread)
target_link_libraries(jit-bodies-tsan PRIVATE MLIRLLVMDialect MLIRBytecodeReader MLIRBytecodeWriter MLIRParser Threads::Threads)
