//===- RCElimination.cpp - Reject reference counting operations -----------===//
//
// The `eco` dialect defines reference-counting ops as placeholders. The native
// runtime manages memory with a tracing garbage collector instead, and the
// lowering to LLVM has no pattern for any of these ops. This pass is the check
// that none of them gets that far: it reports each one by name and fails.
// Despite the file's name and the pass's description string, it changes nothing
// in the IR.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/Transforms/DialectConversion.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

using namespace mlir;
using namespace ::eco;

namespace {

/// The module pass that `eco::createRCEliminationPass` creates.
struct RCEliminationPass
    : public PassWrapper<RCEliminationPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(RCEliminationPass)

    StringRef getArgument() const override { return "eco-rc-elimination"; }

    StringRef getDescription() const override {
        return "Remove reference counting placeholder operations";
    }

    void runOnOperation() override {
        ModuleOp module = getOperation();
        bool hasErrors = false;

        // The first test does not change the result. It lets an op of any other
        // kind, the common case, return before the chain below.
        module.walk([&](Operation *op) {
            if (!isa<IncrefOp, DecrefOp, DecrefShallowOp, FreeOp, ResetOp,
                     ResetRefOp>(op))
                return;
            if (isa<IncrefOp>(op)) {
                op->emitError("eco.incref is not supported in tracing GC mode");
                hasErrors = true;
            } else if (isa<DecrefOp>(op)) {
                op->emitError("eco.decref is not supported in tracing GC mode");
                hasErrors = true;
            } else if (isa<DecrefShallowOp>(op)) {
                op->emitError("eco.decref_shallow is not supported in tracing GC mode");
                hasErrors = true;
            } else if (isa<FreeOp>(op)) {
                op->emitError("eco.free is not supported in tracing GC mode");
                hasErrors = true;
            } else if (isa<ResetOp>(op)) {
                op->emitError("eco.reset is not supported in tracing GC mode");
                hasErrors = true;
            } else if (isa<ResetRefOp>(op)) {
                op->emitError("eco.reset_ref is not supported in tracing GC mode");
                hasErrors = true;
            }
        });

        if (hasErrors)
            signalPassFailure();
    }
};

} // namespace

std::unique_ptr<Pass> eco::createRCEliminationPass() {
    return std::make_unique<RCEliminationPass>();
}
