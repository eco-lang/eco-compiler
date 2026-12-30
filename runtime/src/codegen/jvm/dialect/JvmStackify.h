//===- JvmStackify.h - jvm-stackify: SSA form -> stack form -----------------===//
//
// The JVM has no named values. An instruction takes its operands from the
// operand stack, and what must be kept for longer goes into a numbered local
// variable. This component rewrites a `jvm.method` from SSA form, where operands
// are ordinary MLIR values, to stack form, where the use of the stack and the
// locals is explicit. JvmDialect.h introduces the two forms.
//
// Nearly all of the work is deciding where each value lives. There are three
// possibilities.
//
// Nowhere: the value is computed where it is used. A value is *rematerialised*
// if its op is emitted again at each use. That is done for constants (the
// `const` and `ldc` ops and `jvm.aconst_null`) and for ops marked `jvm.remat`
// whose operands are all parameters or rematerialised themselves. An op is
// *sunk* if it is moved to its only use, which may be in another block. That is
// done for ops marked `jvm.sink` that have one use, and for a `jvm.new` whose
// constructor call is in the same block, unless the op is rematerialised. The two
// attributes are promises by the code that sets them that computing the op later,
// or more than once, gives the same result. They are not checked here, and they
// do not appear in the output.
//
// On the operand stack: the value is *stacked*. The stack must be empty between
// blocks, so every use of a stacked value is in the block that computes it. At
// the use, the op's stacked operands must be the top of the stack, in operand
// order. A value with several uses can be stacked only if each use but the last
// takes it as first operand. It is then duplicated for each of those. An operand
// that belongs below a stacked one is pushed early, if its value exists by then.
// A constant that is not marked `jvm.remat` and has one use may also be stacked,
// and then stays where it is.
//
// In a local: this is for the other values. The parameters are the first
// locals, in order, and keep them. In a constructor, local 0 is `this` both
// before and after the call that initialises it. A block argument that is read
// gets a local too. Apart from the parameters and the initialised `this`, two
// values share a local only if they have the same type and their lifetimes do not
// overlap. A lifetime is taken to be one interval over the blocks in their order,
// so it may be longer than the value needs.
//
// Ops otherwise keep their order. A result that nothing uses is popped, except
// that an unused rematerialised op is not emitted at all, and that a constructor
// call on `this` leaves no result to pop.
//
// Blocks keep their order too. A `jvm.goto` pushes the values for those block
// arguments of its target that are read, and then stores them into the arguments'
// locals in reverse order. Every source is thus read before any destination is
// written, so even a swap needs no temporary. A jump to the next block becomes
// `jvm.fallthrough`. If the not-taken successor of a conditional branch is not
// the next block, a block that jumps to it is inserted after the branch.
//
// Some methods are converted to one that does not satisfy the verifier. This
// happens if a `jvm.goto` passes a stacked value to a block argument that nothing
// reads: the goto skips that operand, so the value is never popped. It also
// happens if a constructor call on `this` has a stacked argument: `this` is then
// pushed twice.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMSTACKIFY_H
#define ECO_JVM_DIALECT_JVMSTACKIFY_H

#include "JvmDialect.h"

#include "mlir/Pass/Pass.h"

#include <memory>

namespace eco::jvm::ir {

/// Rewrites the body of `method` from SSA form to stack form and sets its `locals` table. A method that has no body or
/// is already in stack form is left as it is, which counts as success.
///
/// `method` must not be null and must satisfy the verifier, which is not run here. A conversion destroys the blocks and
/// ops of the old body. Fails, with an error reported on the method, if the method cannot be converted, such as when a
/// `jvm.new` that is not marked `jvm.sink` has its constructor call in another block. The body is then unchanged.
///
/// Success does not mean that the new body satisfies the verifier, which is not run on it here. It does not if a
/// `jvm.goto` passes a stacked value to a block argument that nothing reads, or if a constructor call on `this` has a
/// stacked argument. Neither case is handled, and neither is reported as an error.
///
/// Of the IR, only `method` is changed. Different methods may be converted on different threads at the same time if the
/// MLIR context has multithreading enabled.
mlir::LogicalResult stackifyMethod(MethodOp method);

/// Creates the pass `jvm-stackify`, which applies `stackifyMethod` to the SSA-form methods in the op it runs on.
///
/// On a module, methods are converted in parallel if the MLIR context has multithreading enabled. On any other op, such
/// as a `jvm.class`, they are converted one after another on the calling thread. The pass fails if `stackifyMethod`
/// fails for a method, and may then leave some methods in stack form and others in SSA form.
std::unique_ptr<mlir::Pass> createJvmStackifyPass();

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMSTACKIFY_H
