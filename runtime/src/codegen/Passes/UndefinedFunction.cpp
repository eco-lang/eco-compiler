// Stops the lowering, with an error at the call, when a direct `eco.call` names a function that the module neither
// defines nor declares. The code that generates the MLIR must declare each function it calls and does not define,
// kernel functions included, and a pass that runs before this one and adds a call must leave its callee declared too.
//
// MLIR's verifier, through `CallOp::verifySymbolUses`, also rejects a callee that names no symbol, and compares the
// signatures, which this pass does not. But it runs only when the module is verified, and in an ordinary build
// `runEcoToLLVMPipeline` and `eco-boot` do not verify after each pass. There, this pass catches a call that an
// earlier pass has left undeclared, if no verification before it has. In any case it also reports a callee that names
// a symbol of another kind than `func.func`, which the verifier accepts.
//
// Only a `func.func` directly in the module body counts, with or without a body of its own. A `func.func` inside a
// nested op does not count, and neither does an `llvm.func`, so the pass has to run while functions are still
// `func.func`s. Calls are looked for at every depth.
//
// An `eco.call` without a `callee` attribute is an indirect call through a closure and is skipped. No other op that
// names a function is looked at, such as those that create closures.

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

using namespace mlir;
using namespace ::eco;

namespace {

/// The module pass that `eco::createUndefinedFunctionPass` returns.
struct UndefinedFunctionPass
    : public PassWrapper<UndefinedFunctionPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(UndefinedFunctionPass)

    StringRef getArgument() const override { return "eco-undefined-function"; }

    StringRef getDescription() const override {
        return "Validate all called functions are defined or declared (CGEN_011)";
    }

    /// Emits one error for each missing callee name, at the first call to it in the module, and fails the pass if there
    /// was any. Later calls to the same name are not reported. The module is not changed.
    void runOnOperation() override {
        ModuleOp module = getOperation();

        llvm::DenseSet<StringAttr> definedFunctions;
        for (auto funcOp : module.getBody()->getOps<func::FuncOp>())
            definedFunctions.insert(funcOp.getSymNameAttr());

        // A missing callee, with the location of the first call to it.
        struct UndefinedCall {
            StringAttr name;
            Location loc;
        };
        llvm::SmallVector<UndefinedCall, 4> undefinedCalls;
        llvm::DenseSet<StringAttr> reportedFunctions;

        module.walk([&](CallOp callOp) {
            auto calleeAttr = callOp.getCalleeAttr();
            if (!calleeAttr)
                return;

            StringAttr calleeName = calleeAttr.getAttr();
            if (!definedFunctions.contains(calleeName)) {
                if (reportedFunctions.insert(calleeName).second)
                    undefinedCalls.push_back({calleeName, callOp.getLoc()});
            }
        });

        if (!undefinedCalls.empty()) {
            for (const auto &call : undefinedCalls) {
                emitError(call.loc) << "undefined function: " << call.name.getValue()
                    << " (CGEN_011 violation: MLIR codegen must generate all "
                    << "function declarations before this pass)";
            }
            signalPassFailure();
        }
    }
};

} // namespace

std::unique_ptr<Pass> eco::createUndefinedFunctionPass() {
    return std::make_unique<UndefinedFunctionPass>();
}
