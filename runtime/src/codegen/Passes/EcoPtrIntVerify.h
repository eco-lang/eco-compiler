//===- EcoPtrIntVerify.h - Eco's statepoint-rewriting pipeline -----------===//
//
// LLVM's statepoint rewriter (RewriteStatepointsForGC, RS4GC) is what lets the
// collector find and update the heap pointers held by generated code, and it
// cannot be run on Eco's LLVM IR as it stands. This component owns the one
// sequence of passes that prepares the IR for RS4GC, runs it, and cleans up
// after it.
//
// RS4GC tracks values of type `ptr addrspace(1)`. A call that may collect
// becomes a *statepoint*, and a tracked pointer that is used after it is
// replaced there by a *relocated* one, the pointer as the collection left it,
// or computed again from a relocated one. Three facts shape the sequence:
//
// - RS4GC does not relocate a pointer inside a first-class aggregate, which is
//   an LLVM struct or array value held in a register. The sequence therefore
//   splits such aggregates into their fields first, as far as it can. One that
//   it cannot split and that is live across a statepoint is left with a stale
//   pointer, and an LLVM built without assertions gives no error. The code that
//   makes the IR has to avoid that; the `eco-to-llvm` pass rejects such
//   aggregates at function and block boundaries, but not everywhere.
// - Some casts of heap pointers are written as calls to barrier functions, so
//   that LLVM cannot fold them before RS4GC. `EcoSlotCastBarriers.h` names the
//   barriers and explains them. They are only declared, so once RS4GC has run
//   each call must become the cast it stands for.
// - RS4GC can leave relocations that nothing uses, and LLVM's instruction
//   selection at -O0 may not accept them. Dead-code elimination removes them.
//
// In validation builds (`ECO_LOWERING_VALIDATION`) the sequence ends with a
// verifier over the conversions between `ptr addrspace(1)` and integers that
// remain.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PTR_INT_VERIFY_H
#define ECO_PTR_INT_VERIFY_H

#include "llvm/IR/PassManager.h"

namespace eco {

#ifdef ECO_LOWERING_VALIDATION

/// A function pass that checks, after RS4GC, each `ptrtoint` instruction from
/// and each `inttoptr` instruction to `ptr addrspace(1)`.
///
/// What it guards against is an integer copy of a heap pointer that is live
/// across a collection, which nothing would update. It tests only the shape of
/// each conversion and accepts nearly every shape, so passing it shows little.
/// It changes nothing, and stops the process with `llvm::report_fatal_error` at
/// the first conversion it rejects.
///
/// A `ptrtoint` is accepted if each of its uses is one of these:
/// - a store of it;
/// - a call instruction that directly calls an intrinsic (a statepoint is one),
///   a function whose name starts with `eco_`, or a function with the
///   `gc-leaf-function` attribute, which marks one that never collects;
/// - an `lshr`, `and`, `icmp`, `select`, `trunc`, `zext`, `or` or `xor` in the
///   same block;
/// - an `inttoptr` or a phi, in any block.
///
/// An `inttoptr` is accepted if its operand is one of these:
/// - an embedded constant word: False, True, Empty, the constant of a
///   constructor without arguments, or an Empty with an index in it (a spare
///   word);
/// - a load or a `ptrtoint`;
/// - a phi or `select` that chooses only among values of the kinds above;
/// - the result of a call or invoke, or an `extractvalue`.
struct EcoPtrIntVerifyPass : public llvm::RequiredPassInfoMixin<EcoPtrIntVerifyPass> {
    /// Checks the conversions in `F`, and does nothing for a declaration.
    llvm::PreservedAnalyses run(llvm::Function &F,
                                llvm::FunctionAnalysisManager &FAM);
};

#endif // ECO_LOWERING_VALIDATION

/// Appends to `MPM` the passes that run RS4GC on a module, in this order:
/// - mem2reg and SROA, which turn stack slots into registers where they can;
/// - a fold of each `extractvalue` whose field can be traced through
///   `insertvalue` instructions;
/// - a scan for aggregates that still hold a `ptr addrspace(1)`, which does
///   nothing unless the environment variable `ECO_FCA_SCAN` is set, to any value;
/// - RS4GC;
/// - the replacement of the barrier calls by plain casts;
/// - dead-code elimination;
/// - `EcoPtrIntVerifyPass`, in validation builds only.
///
/// The module must hold no aggregate with a `ptr addrspace(1)` in it that is
/// live across a call that may collect and that the fold cannot remove. Such a
/// pointer goes stale, and in an LLVM built without assertions only the scan,
/// if it is on, reports the aggregate.
///
/// Adding `RewriteStatepointsForGC` on its own instead would leave the barrier
/// calls in place and the aggregates unsplit.
///
/// Running the passes stops the process with `llvm::report_fatal_error` if a
/// barrier has a use that is not a direct call instruction, if the scan is on
/// and finds an aggregate, or if the verifier rejects a conversion.
void addEcoGCPipeline(llvm::ModulePassManager &MPM);

} // namespace eco

#endif // ECO_PTR_INT_VERIFY_H
