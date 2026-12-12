//===- EcoToJvmModule.h - eco module -> jvm.class ops ------------------------===//
//
// The module level of the eco -> jvm conversion (JvmConversion.h):
//
//   1. Check the module's top-level ops (func.func, eco.global CAF slots, one
//      eco.type_table) and build the symbol map (JvmSymbols.h).
//   2. Convert every defined function into a method of its class
//      (EcoToJvmFunction.h), with the CAF fields and closure generic entries
//      beside it; then the shape classes (EcoToJvmShapes.h, one per narrow
//      record/constructor layout, in key order); kernel closure entries go to
//      <pkg>K, non-CAF globals to <pkg>G.
//   3. Write the main class: its static initialiser registers the shape
//      classes (Shapes.register) and the serialised type table
//      (type-table-format.md), and main(String[]) hands a handle to the MLIR
//      @main to eco.runtime.EcoMain.run.
//
// Classes, fields and methods are created through a ModuleBuilder
// (JvmSsaBuilder.h) in a deterministic order: program classes P0, P1, ... in
// symbol-map order, then the shape classes, K, G and Main. That order is class-file member order.
// (The planned separate `jvm-assemble-classes` pass is not needed: this module
// driver creates the classes.)
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMMODULE_H
#define ECO_JVM_ECOTOJVMMODULE_H

#include "ClassFile.h"
#include "JvmSsaBuilder.h"
#include "JvmSymbols.h"

#include "mlir/IR/BuiltinOps.h"

#include <string>
#include <utility>
#include <vector>

namespace eco::jvm {

/**
 * Options of the conversion.
 */
struct ConvertOptions {
    std::string main_class = "eco/program/Main"; // Internal name of the class with main(String[]).
    PartitionOptions partition;                  // Class partitioning (package, budgets).
};

/**
 * What the conversion reports besides the classes.
 */
struct ConvertedProgram {
    std::string symbol_map;            // symbolMapText of the map (--emit-map).
    std::vector<std::string> warnings; // Non-fatal findings.
};

// Converts `module`, creating its classes through `builder`. On failure returns false with one
// message per error in `errors` (each names the op and function where known).
bool convertModule(mlir::ModuleOp module, const ConvertOptions &opts, ModuleBuilder &builder, ConvertedProgram &out,
                   std::vector<std::string> &errors);

// The type-table payload of `type_table` (nullptr: an empty table), per
// design_docs/jvm-backend/type-table-format.md. Returns false with `err` on a malformed attribute.
bool typeTablePayload(mlir::Operation *type_table, std::string &out, std::string &err);

} // namespace eco::jvm

#endif // ECO_JVM_ECOTOJVMMODULE_H
