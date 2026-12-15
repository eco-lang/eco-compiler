//===- EcoToJvmModule.h - eco module -> jvm.class ops ------------------------===//
//
// The module level of the eco -> jvm conversion (JvmConversion.h):
//
//   1. Check the module's top-level ops (func.func, eco.global CAF slots, one
//      eco.type_table) and build the symbol map (JvmSymbols.h).
//   2. Plan the closure classes and every closure site's form over the whole
//      module (EcoToJvmClosures.h); convert every defined function into a
//      method of its class (EcoToJvmFunction.h), with the CAF fields beside
//      it; then the closure classes (<pkg>Fn, one class per closure key in
//      <pkg>fn/, typed PAP classes), the shape classes (EcoToJvmShapes.h, one
//      per narrow record/constructor layout, in key order); non-CAF globals go
//      to <pkg>G.
//   3. Write the main class: its static initialiser registers the shape
//      classes (Shapes.register) and the serialised type table
//      (type-table-format.md), and main(String[]) hands a handle to the MLIR
//      @main to eco.runtime.EcoMain.run.
//
// Classes, fields and methods are created through a ModuleBuilder
// (JvmSsaBuilder.h) in a deterministic order: program classes P0, P1, ... in
// symbol-map order, then Fn, the closure classes, the shape classes, G and Main. That order is class-file member order.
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
    // H6: every non-empty String literal is a static field of its class holding an EStr, set once in
    // the class initialiser (EStrs.lit). The literal initialiser code (bytes) above which it moves into $lits<j> helpers of at most this.
    size_t literal_split_bytes = 60000;
    // The template-outlining budget in bytecode bytes (JVM_CGEN_014; 0: off): a function whose method would
    // be over it with its list templates expanded inline gets them as private static helper methods of its
    // class, called from it. The default is HotSpot's HugeMethodLimit.
    unsigned arm_budget = 8000;
};

/**
 * What the conversion reports besides the classes.
 */
struct ConvertedProgram {
    std::string symbol_map;            // symbolMapText of the map (--emit-map).
    std::string closure_stats;         // The closure classes' and sites' counts (--method-stats).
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
