# The `jvm` MLIR dialect, its emitter and their tests (plans/jvm-phase3-03-dialect-and-emitter.md;
# README.md in this directory).
#
#   EcoJvmOpsIncGen    TableGen: JvmDialect.td (dialect, types, enums, the SimpleInsn interface) and
#                      JvmOps.td (the ops, the instruction table) -> *.inc in this binary directory.
#   EcoJvmDialect      static library: the dialect, its types and ops, the verifiers. Links MLIR core
#                      and EcoJvmClassFile (descriptor parser, CodeBuilder's Op enum); NOT EcoDialect.
#   EcoJvmEmitter      static library: stack-form jvm.class -> class file (JvmEmitter.h).
#   EcoJvmTransforms   static library: jvm -> jvm passes (jvm-stackify, JvmStackify.h).
#   jvm-dialect-tool   test driver: parse, verify, print, emit classes or a jar, check the instruction
#                      table against CodeBuilder, scale benchmark (jvm-dialect-tool.cpp).
#   jvm-dialect-test   runs test/jvm/dialect/ (run-jvm-dialect-tests.js): round trips, verifier
#                      negatives, emitted classes on the pinned JDK under -Xverify:all, javap checks,
#                      determinism, the scale test, and eco-jvmc on jvm-dialect input.
#
# Nothing here is in ALL. Added from ../CMakeLists.txt (ECO_JVM_BACKEND), after EcoJvmClassFile.

set(TABLEGEN_OUTPUT "")
set(LLVM_TARGET_DEFINITIONS JvmDialect.td)
mlir_tablegen(JvmDialect.h.inc -gen-dialect-decls)
mlir_tablegen(JvmDialect.cpp.inc -gen-dialect-defs)
mlir_tablegen(JvmTypes.h.inc -gen-typedef-decls)
mlir_tablegen(JvmTypes.cpp.inc -gen-typedef-defs)
mlir_tablegen(JvmEnums.h.inc -gen-enum-decls)
mlir_tablegen(JvmEnums.cpp.inc -gen-enum-defs)
mlir_tablegen(JvmInterfaces.h.inc -gen-op-interface-decls)
mlir_tablegen(JvmInterfaces.cpp.inc -gen-op-interface-defs)
set(LLVM_TARGET_DEFINITIONS JvmOps.td)
mlir_tablegen(JvmOps.h.inc -gen-op-decls)
mlir_tablegen(JvmOps.cpp.inc -gen-op-defs)
add_public_tablegen_target(EcoJvmOpsIncGen)
set(_eco_jvm_dialect_inc ${TABLEGEN_OUTPUT})

add_library(EcoJvmDialect STATIC EXCLUDE_FROM_ALL
    JvmDialect.cpp
    JvmOps.cpp
)
target_include_directories(EcoJvmDialect PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(EcoJvmDialect PUBLIC
    EcoJvmClassFile
    MLIRIR MLIRSupport MLIRControlFlowInterfaces MLIRSideEffectInterfaces MLIRBytecodeOpInterface
    LLVMSupport
)
target_compile_features(EcoJvmDialect PUBLIC cxx_std_20)
target_compile_options(EcoJvmDialect PRIVATE -Wno-ambiguous-reversed-operator)
add_dependencies(EcoJvmDialect EcoJvmOpsIncGen)
set_source_files_properties(JvmDialect.cpp JvmOps.cpp JvmEmitter.cpp jvm-dialect-tool.cpp
    PROPERTIES OBJECT_DEPENDS "${_eco_jvm_dialect_inc}")

add_library(EcoJvmEmitter STATIC EXCLUDE_FROM_ALL
    JvmEmitter.cpp
)
target_link_libraries(EcoJvmEmitter PUBLIC EcoJvmDialect EcoJvmClassFile)
target_compile_options(EcoJvmEmitter PRIVATE -Wno-ambiguous-reversed-operator)
add_dependencies(EcoJvmEmitter EcoJvmOpsIncGen)

# jvm -> jvm passes: jvm-peephole (JvmPeephole.h), jvm-stackify (JvmStackify.h).
add_library(EcoJvmTransforms STATIC EXCLUDE_FROM_ALL
    JvmPeephole.cpp
    JvmStackify.cpp
)
target_link_libraries(EcoJvmTransforms PUBLIC EcoJvmDialect MLIRPass)
target_compile_options(EcoJvmTransforms PRIVATE -Wno-ambiguous-reversed-operator)
add_dependencies(EcoJvmTransforms EcoJvmOpsIncGen)
set_source_files_properties(JvmStackify.cpp JvmPeephole.cpp PROPERTIES OBJECT_DEPENDS "${_eco_jvm_dialect_inc}")

add_llvm_executable(jvm-dialect-tool
    jvm-dialect-tool.cpp
    PARTIAL_SOURCES_INTENDED
)
set_target_properties(jvm-dialect-tool PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_link_libraries(jvm-dialect-tool PRIVATE EcoJvmEmitter EcoJvmTransforms EcoJvmDialect MLIRParser MLIRPass LLVMSupport)
target_compile_features(jvm-dialect-tool PRIVATE cxx_std_20)
target_compile_options(jvm-dialect-tool PRIVATE -Wno-ambiguous-reversed-operator)
add_dependencies(jvm-dialect-tool EcoJvmOpsIncGen)

find_program(NODE_EXECUTABLE node REQUIRED)
add_custom_target(jvm-dialect-test
    COMMAND ${NODE_EXECUTABLE} "${CMAKE_SOURCE_DIR}/test/jvm/dialect/run-jvm-dialect-tests.js"
        --tool $<TARGET_FILE:jvm-dialect-tool>
        --java "${ECO_JAVA}"
        --javap "${ECO_JAVAP}"
        --out "${CMAKE_CURRENT_BINARY_DIR}/dialect-test"
        --eco-jvmc $<TARGET_FILE:eco-jvmc>
    USES_TERMINAL
    COMMENT "jvm dialect fixtures (test/jvm/dialect)"
)
add_dependencies(jvm-dialect-test jvm-dialect-tool eco-jvmc jvm-jdk)
