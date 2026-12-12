//===- JvmLowering.h - eco dialect module -> JVM classes --------------------===//
//
// The module level of the JVM lowering (plans/jvm-backend-05-lowering.md):
//
//   1. Check the module's top-level ops (func.func, eco.global CAF slots, one
//      eco.type_table) and build the symbol map (JvmSymbols.h).
//   2. Lower every defined function into its class (JvmFunction.h), with the
//      CAF fields and closure generic entries beside it; kernel closure
//      entries go to <pkg>K.
//   3. Write the main class: its static initialiser registers the serialised
//      type table (type-table-format.md), and main(String[]) hands a handle to
//      the MLIR @main to eco.runtime.EcoMain.run.
//
// The result is a list of (internal name, class bytes) in a deterministic
// order; the driver (eco-jvmc.cpp) puts them in a jar.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMLOWERING_H
#define ECO_JVM_JVMLOWERING_H

#include "ClassFile.h"
#include "JvmSymbols.h"

#include "mlir/IR/BuiltinOps.h"

#include <string>
#include <utility>
#include <vector>

namespace eco::jvm {

/**
 * Options of the lowering.
 */
struct JvmLowerOptions {
    std::string main_class = "eco/program/Main"; // Internal name of the class with main(String[]).
    PartitionOptions partition;                  // Class partitioning (package, budgets).
};

/**
 * Size of one generated method, for reports.
 */
struct MethodSize {
    std::string function; // MLIR symbol.
    std::string method;   // Class.method.
    u32 code_length = 0;  // Bytes of bytecode.
};

/**
 * The lowered program.
 */
struct JvmProgram {
    std::vector<std::pair<std::string, std::vector<u8>>> classes; // Internal name -> class file.
    std::string symbol_map;                                       // symbolMapText of the final map.
    std::vector<std::string> warnings;                            // Non-fatal findings.
    std::vector<MethodSize> methods;                              // Every function's method size.
};

// Lowers `module`. On failure returns false with one message per error in `errors` (each names
// the op and function where known).
bool lowerModule(mlir::ModuleOp module, const JvmLowerOptions &opts, JvmProgram &out,
                 std::vector<std::string> &errors);

// The type-table payload of `type_table` (nullptr: an empty table), per
// design_docs/jvm-backend/type-table-format.md. Returns false with `err` on a malformed attribute.
bool typeTablePayload(mlir::Operation *type_table, std::string &out, std::string &err);

} // namespace eco::jvm

#endif // ECO_JVM_JVMLOWERING_H
