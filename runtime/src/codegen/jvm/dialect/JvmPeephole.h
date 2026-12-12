//===- JvmPeephole.h - jvm-peephole: local simplifications on SSA form ------===//
//
// `jvm-peephole` (plans/jvm-phase3-06-switch-over.md item 3), per SSA-form
// method, in parallel; run before jvm-stackify:
//
//   * box/unbox cancellation: Rt.unboxInt(Rt.boxInt(x)) is x (also Float,
//     Char, Bool), so a value boxed for a seam and unboxed again does not
//     allocate;
//   * redundant checkcast: a checkcast to the operand's own type, or to
//     java/lang/Object, is its operand;
//   * dead pure ops: an op without uses that cannot throw or touch memory (ODS
//     Pure), an unused Rt.box* call (an allocation nobody sees) and an unused
//     unbox of its matching box (which cannot throw) go.
//
// Each rewrite keeps every use typed as before or more precisely (a narrower
// reference stays assignable where the wider one was accepted).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMPEEPHOLE_H
#define ECO_JVM_DIALECT_JVMPEEPHOLE_H

#include "JvmDialect.h"

#include "mlir/Pass/Pass.h"

#include <memory>

namespace eco::jvm::ir {

/**
 * What one run of the peepholes did, for reports and tests.
 */
struct PeepholeCounts {
    unsigned box_unbox = 0;  // Unbox-of-box pairs cancelled.
    unsigned checkcasts = 0; // Redundant checkcasts removed.
    unsigned dead = 0;       // Dead ops erased.
};

// Simplifies one SSA-form method (a stack-form or abstract method is left alone).
PeepholeCounts peepholeMethod(MethodOp method);

// `jvm-peephole`: every SSA-form method under the op it runs on: on a module in parallel (methods are
// isolated), on one jvm.class in order (the driver runs one task per class).
std::unique_ptr<mlir::Pass> createJvmPeepholePass();

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMPEEPHOLE_H
