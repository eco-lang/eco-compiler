//===- EcoGCLivenessAudit.cpp - Post-EcoGCPrepare purity audit pass -------===//
//
// EcoGCPrepare is meant to strip the attribute `eco.cse_safe` from every `eco.call`. A call that carries it reports
// no memory effects, so an attribute left behind would let a later pass merge or erase the call with no sign that
// anything was wrong. In a build with `ECO_LOWERING_VALIDATION`, this pass reports such an attribute as an error; in
// other builds it does nothing. When it runs directly after EcoGCPrepare, no pass between them can have added the
// attribute, so an error means that EcoGCPrepare did not strip it.
//
//===----------------------------------------------------------------------===//

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

using namespace mlir;

namespace {

/// The pass that `createEcoGCLivenessAuditPass` creates. It changes no IR.
struct EcoGCLivenessAuditPass
    : public PassWrapper<EcoGCLivenessAuditPass, OperationPass<func::FuncOp>> {

    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoGCLivenessAuditPass)

    StringRef getArgument() const override { return "eco-gc-liveness-audit"; }
    StringRef getDescription() const override {
        return "Verify that EcoGCPrepare stripped every eco.cse_safe "
               "purity attr (debug-only)";
    }

    /// With `ECO_LOWERING_VALIDATION`, reports an error at each offending call in the function, those in nested regions
    /// included, before it fails.
    void runOnOperation() override {
#ifndef ECO_LOWERING_VALIDATION
        return;
#else
        auto func = getOperation();
        if (func.isExternal()) return;

        bool hadError = false;

        func.walk([&](eco::CallOp call) {
            if (call->hasAttr(eco::kCseSafeAttrName)) {
                call->emitError("[gc-purity] 'eco.cse_safe' survived "
                                "EcoGCPrepare — a purity consumer is "
                                "mis-ordered in the pipeline");
                hadError = true;
            }
        });

        if (hadError) signalPassFailure();
#endif
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pass Creation
//===----------------------------------------------------------------------===//

std::unique_ptr<Pass> eco::createEcoGCLivenessAuditPass() {
    return std::make_unique<EcoGCLivenessAuditPass>();
}
