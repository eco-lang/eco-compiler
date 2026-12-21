# The eco MLIR dialect: Ops.td and the Eco*Ops.td files it includes, EcoDialect and EcoOps.
# Shared by both backends: the native passes and drivers (..) and the JVM lowering (../jvm).
# Added from ../CMakeLists.txt after MLIR is found and its TableGen/AddMLIR modules are included,
# so this directory inherits the same compile flags and definitions as before the move.
#
# The generated files are placed in the build directory under
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/

# Set the output directory for generated TableGen files. The relative
# subdirectory is what `mlir_tablegen()` accepts — it always prepends
# `${CMAKE_CURRENT_BINARY_DIR}` to its argument, so passing an absolute
# path produces a malformed `<binary_dir>/<absolute_path>` output target
# in the ninja graph (consumers ask for `<binary_dir>/include/eco/...`,
# can't find a rule, and `make full` fails after `clean`). The absolute
# variant below is used elsewhere (OBJECT_DEPENDS, ADDITIONAL_HEADER_DIRS).
set(MLIR_TABLEGEN_OUTPUT_SUBDIR include/eco)
set(MLIR_TABLEGEN_OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/${MLIR_TABLEGEN_OUTPUT_SUBDIR})
file(MAKE_DIRECTORY ${MLIR_TABLEGEN_OUTPUT_DIR})

# Include the directory containing our .td files
set(MLIR_TABLEGEN_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# For the parent directory (runtime/src/codegen) and its other subdirectories (jvm/): the include
# root of the generated headers ("eco/EcoOps.h.inc") and the generated files, for OBJECT_DEPENDS.
set(ECO_DIALECT_INC_DIR ${CMAKE_CURRENT_BINARY_DIR}/include PARENT_SCOPE)

#------------------------------------------------------------------------------
# Generate Op declarations and definitions from Ops.td
#------------------------------------------------------------------------------

set(LLVM_TARGET_DEFINITIONS Ops.td)

# Generate Op class declarations (header file)
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoOps.h.inc -gen-op-decls)

# Generate Op class definitions (implementation file)
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoOps.cpp.inc -gen-op-defs)

# Generate dialect declarations
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoDialect.h.inc -gen-dialect-decls)

# Generate dialect definitions
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoDialect.cpp.inc -gen-dialect-defs)

# Generate type declarations
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoTypes.h.inc -gen-typedef-decls)

# Generate type definitions
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoTypes.cpp.inc -gen-typedef-defs)

# Generate enum attribute declarations
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoEnums.h.inc -gen-enum-decls)

# Generate enum attribute definitions
mlir_tablegen(${MLIR_TABLEGEN_OUTPUT_SUBDIR}/EcoEnums.cpp.inc -gen-enum-defs)

# Create a target that depends on all generated files
add_public_tablegen_target(EcoOpsIncGen)

# Concrete list of generated tablegen outputs that the dialect/passes #include.
# Used as explicit OBJECT_DEPENDS so ninja rebuilds the .o files whenever the
# generated headers change, even if a stale depfile from a previous configure
# cycle would otherwise hide the dep.
set(ECO_TABLEGEN_OUTPUTS
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoOps.h.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoOps.cpp.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoDialect.h.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoDialect.cpp.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoTypes.h.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoTypes.cpp.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoEnums.h.inc
    ${MLIR_TABLEGEN_OUTPUT_DIR}/EcoEnums.cpp.inc
)

set_source_files_properties(
    EcoDialect.cpp EcoOps.cpp EcoTypeKeys.cpp
    PROPERTIES OBJECT_DEPENDS "${ECO_TABLEGEN_OUTPUTS}"
)
set(ECO_TABLEGEN_OUTPUTS "${ECO_TABLEGEN_OUTPUTS}" PARENT_SCOPE)

#------------------------------------------------------------------------------
# Create a library target for the dialect
#------------------------------------------------------------------------------

# MLIR component libs for EcoDialect.
set(ECO_ECODIALECT_MLIR_LIBS
    MLIRIR MLIRSupport MLIRControlFlowInterfaces MLIRSideEffectInterfaces)

add_mlir_dialect_library(EcoDialect
    EcoDialect.cpp
    EcoOps.cpp
    # eco::densifyTypeIds (CGEN_099): here, not in EcoPasses, because the JVM lowering links only the dialect.
    EcoTypeKeys.cpp

    PARTIAL_SOURCES_INTENDED

    ADDITIONAL_HEADER_DIRS
    ${CMAKE_CURRENT_BINARY_DIR}/include/eco

    DEPENDS
    EcoOpsIncGen

    LINK_LIBS PUBLIC
    ${ECO_ECODIALECT_MLIR_LIBS}
)

# LLVM/MLIR headers require C++17 features
target_compile_features(obj.EcoDialect PRIVATE cxx_std_17)
# Suppress C++20 ambiguous operator warning from MLIR headers
target_compile_options(obj.EcoDialect PRIVATE -Wno-ambiguous-reversed-operator)
# Consumers that link EcoDialect (the native passes and drivers, the JVM lowering, the compiler's
# eco binaries, the tests) include "dialect/EcoDialect.h" from runtime/src/codegen, or
# "EcoDialect.h" from here, and the generated "eco/*.inc" from the TableGen output root.
target_include_directories(EcoDialect PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
)

#------------------------------------------------------------------------------
# Usage instructions
#------------------------------------------------------------------------------
#
# After building, the following files will be generated:
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoOps.h.inc
#     - Op class declarations (include in your EcoOps.h)
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoOps.cpp.inc
#     - Op class definitions (include in your EcoOps.cpp)
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoDialect.h.inc
#     - Dialect declarations (include in your EcoDialect.h)
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoDialect.cpp.inc
#     - Dialect definitions (include in your EcoDialect.cpp)
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoTypes.h.inc
#     - Type declarations (included by EcoDialect.h)
#
#   ${CMAKE_CURRENT_BINARY_DIR}/include/eco/EcoTypes.cpp.inc
#     - Type definitions (included by EcoDialect.cpp)
#
# To use in your C++ code:
#
#   // EcoDialect.h
#   #include "mlir/IR/Dialect.h"
#   #include "eco/EcoDialect.h.inc"
#   #define GET_TYPEDEF_CLASSES
#   #include "eco/EcoTypes.h.inc"
#
#   // EcoOps.h
#   #include "mlir/IR/OpDefinition.h"
#   #define GET_OP_CLASSES
#   #include "eco/EcoOps.h.inc"
#
#   // EcoDialect.cpp
#   #include "eco/EcoDialect.cpp.inc"
#   void EcoDialect::initialize() {
#     addTypes<
#     #define GET_TYPEDEF_LIST
#     #include "eco/EcoTypes.cpp.inc"
#     >();
#     addOperations<
#     #define GET_OP_LIST
#     #include "eco/EcoOps.cpp.inc"
#     >();
#   }
#
#   // EcoOps.cpp
#   #define GET_OP_CLASSES
#   #include "eco/EcoOps.cpp.inc"
#
#   // EcoDialect.cpp (type definitions, before initialize())
#   #define GET_TYPEDEF_CLASSES
#   #include "eco/EcoTypes.cpp.inc"
#
