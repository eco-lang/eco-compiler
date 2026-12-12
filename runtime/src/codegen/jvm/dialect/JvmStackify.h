//===- JvmStackify.h - jvm-stackify: SSA form -> stack form -----------------===//
//
// The pass that takes a method from SSA form to stack form (README.md, "The
// two forms"; plans/jvm-phase3-05-conversion.md). It decides everything the
// emitter must not: which values travel on the operand stack, which are
// recomputed at each use, which go through a local and which local, and where
// the copies of block arguments go. Op order within a block is kept, except
// that rematerialised and sunk ops are emitted at their use:
//
//   * rematerialisation: a value defined by a ConstantLike or ldc op, or by
//     an op marked `jvm.remat` whose operands are themselves rematerialised or
//     parameters, gets no local; each use emits its defining ops again;
//   * sinking: a value defined by an op marked `jvm.sink` (the conversion marks
//     what may be evaluated later, at its only use: a projection used once in
//     its eco block) is emitted at that use, with its own operands;
//   * operand-stack scheduling: a value with exactly one use, by an op of the
//     same block, stays on the operand stack when, at that use, it is the top
//     of the stack in operand order (a simulation over the block; ops are not
//     reordered);
//   * phi elimination: each block argument gets a local; a jvm.goto pushes its
//     operands and stores them into the target's argument locals in reverse
//     order (a parallel copy: every source is read before any destination is
//     written, so cycles need no temporary);
//   * local allocation: the remaining values get locals of their own type,
//     shared between values whose live ranges (CFG liveness over the block
//     layout, as one interval each) do not overlap, lowest index first;
//   * layout: blocks keep their order; a goto to the next block becomes
//     jvm.fallthrough, and a conditional branch whose not-taken successor is
//     not the next block gets a block with a goto after it.
//
// Unused results are popped. Stack-form methods are left alone.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMSTACKIFY_H
#define ECO_JVM_DIALECT_JVMSTACKIFY_H

#include "JvmDialect.h"

#include "mlir/Pass/Pass.h"

#include <memory>

namespace eco::jvm::ir {

// Takes one SSA-form method to stack form. Precondition: the method verifies. Returns failure
// (with a diagnostic on the method) only for an input it cannot handle.
mlir::LogicalResult stackifyMethod(MethodOp method);

// `jvm-stackify`: every SSA-form method under the op it runs on: on a module in parallel (methods are
// isolated), on one jvm.class in order (the driver runs one task per class).
std::unique_ptr<mlir::Pass> createJvmStackifyPass();

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMSTACKIFY_H
