//===- CheckEcoClosureCaptures.cpp - Verify closure capture integrity -----===//
//
// A closure that `eco.papCreate` or `eco.papCreateGroup` makes from a `func.func` passes its captured values as that
// function's first arguments when it is applied. If their types do not match the function's leading parameters, the
// function can work on wrong values when the program runs. This pass finds the mismatch in the MLIR, where the
// closure and the function can still be compared. `Passes.h` says what it checks and when it runs.
//
// The pass looks at two of the ops that make closures. `eco.papCreate` makes one, and its captured values are its
// operands. The function it names is the closure's evaluator. A `func.func` takes the captures as separate typed
// parameters, followed by the remaining arguments; for a closure with captures the compiler names it with the suffix
// `$cap`. An `llvm.func` may take one array of arguments instead, and the pass checks only a `func.func`.
// `eco.papCreateGroup` makes several closures, called siblings, that may capture one another. The siblings do not
// exist before the op runs, so a capture of one is listed in the op's `cross_edges` attribute and not among its
// operands. This pass compares operands, so it does not see those captures. The ops `eco.make.closure` and
// `eco.allocate_closure` are not checked, because the function they name must take one array of arguments, so its
// parameters do not correspond to the captures.
//
// The check for values used from outside a function looks for the likely sign of a capture that the compiler forgot:
// the body of a lambda refers directly to a value of the function around it. Lambdas are recognised by `_lambda_` in
// their name. MLIR's verifier also rejects such a use, because `func.func` is isolated from above; the error here
// names the lambda and suggests the cause, but it is seen only if the verifier has not already refused the module.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include <string>

using namespace mlir;
using namespace eco;

namespace {

/// The module pass that `createCheckEcoClosureCapturesPass` returns.
struct CheckEcoClosureCapturesPass
    : public PassWrapper<CheckEcoClosureCapturesPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(CheckEcoClosureCapturesPass)

    StringRef getArgument() const override {
        return "eco-check-closure-captures";
    }

    StringRef getDescription() const override {
        return "Verify closure capture integrity: papCreate consistency and "
               "no cross-function SSA references (CGEN_CLOSURE_003)";
    }

    /// Returns whether captures of types `capturedTypes`, `numCaptured` in number, fit the leading parameters of the
    /// function that `funcSym` names in `module`.
    ///
    /// They fit when the function has at least `numCaptured` parameters and each captured type equals the type of the
    /// parameter at the same position. If they do not, the first misfit found is emitted as an error on `op`, which
    /// must not be null; `context` says in the message what kind of closure it is. If `module` has no `func.func` of
    /// that name, nothing is checked and the result is true.
    ///
    /// `capturedTypes` must have no more than `numCaptured` elements. The two are not compared, and with a longer list
    /// the function could read past the end of the parameters.
    static bool checkCalleeShape(
            Operation *op,
            ModuleOp module,
            StringRef context,
            FlatSymbolRefAttr funcSym,
            int64_t numCaptured,
            ArrayRef<Type> capturedTypes) {
        auto funcOp = module.lookupSymbol<func::FuncOp>(funcSym.getValue());
        if (!funcOp)
            return true;

        auto funcType = funcOp.getFunctionType();
        auto paramTypes = funcType.getInputs();

        if (static_cast<int64_t>(paramTypes.size()) < numCaptured) {
            op->emitError()
                << "CGEN_CLOSURE_003: " << context << " num_captured ("
                << numCaptured << ") exceeds target function '"
                << funcSym.getValue() << "' parameter count ("
                << paramTypes.size() << ")";
            return false;
        }

        for (size_t i = 0; i < capturedTypes.size(); ++i) {
            Type actualTy = capturedTypes[i];
            Type expectedTy = paramTypes[i];
            if (actualTy != expectedTy) {
                op->emitError()
                    << "CGEN_CLOSURE_003: " << context << " captured operand " << i
                    << " has type " << actualTy
                    << " but target function '" << funcSym.getValue()
                    << "' expects " << expectedTy << " at parameter " << i;
                return false;
            }
        }
        return true;
    }

    /// Goes on after a violation and fails the pass at the end, so that one run reports each closure that fails, once,
    /// and each use of an outside value in a lambda.
    void runOnOperation() override {
#ifndef ECO_LOWERING_VALIDATION
        return;
#else
        ModuleOp module = getOperation();
        bool hasErrors = false;

        module.walk([&](PapCreateOp createOp) {
            auto funcSym = createOp.getFunctionAttr();

            auto captured = createOp.getCaptured();
            SmallVector<Type> capturedTypes;
            capturedTypes.reserve(captured.size());
            for (Value v : captured) capturedTypes.push_back(v.getType());

            if (!checkCalleeShape(createOp, module, "eco.papCreate", funcSym,
                                  createOp.getNumCaptured(), capturedTypes))
                hasErrors = true;
        });

        // The operands are the siblings' captures one sibling after another, `capture_counts[i]` for sibling `i`.
        // `cursor` is where the current sibling's operands start.
        module.walk([&](PapCreateGroupOp groupOp) {
            auto functions = groupOp.getFunctions();
            auto fastEvals = groupOp.getFastEvaluators();
            auto captureCounts = groupOp.getCaptureCounts();
            ValueRange operands = groupOp.getOperands();
            size_t cursor = 0;
            for (unsigned i = 0; i < functions.size(); ++i) {
                auto funcSym = cast<FlatSymbolRefAttr>(fastEvals[i]);
                int64_t cc = cast<IntegerAttr>(captureCounts[i]).getInt();
                SmallVector<Type> capturedTypes;
                capturedTypes.reserve(cc);
                for (int64_t j = 0; j < cc; ++j)
                    capturedTypes.push_back(operands[cursor + j].getType());
                // The parameters for captures of other siblings come after these `cc`. The op's verifier checks that
                // the two kinds add up to `num_captured`.
                if (!checkCalleeShape(groupOp, module,
                                      "eco.papCreateGroup sibling",
                                      funcSym, cc, capturedTypes))
                    hasErrors = true;
                cursor += cc;
            }
        });

        module.walk([&](func::FuncOp funcOp) {
            StringRef funcName = funcOp.getSymName();
            if (!funcName.contains("_lambda_"))
                return;

            funcOp.walk([&](Operation *op) {
                for (Value operand : op->getOperands()) {
                    if (auto blockArg = dyn_cast<BlockArgument>(operand)) {
                        Operation *parentOp = blockArg.getOwner()->getParentOp();
                        if (!funcOp->isAncestor(parentOp) &&
                            parentOp != funcOp.getOperation()) {
                            op->emitError()
                                << "CGEN_CLOSURE_003: lambda '" << funcName
                                << "' uses block argument from outside function"
                                << " — likely a missing closure capture";
                            hasErrors = true;
                        }
                        continue;
                    }

                    Operation *defOp = operand.getDefiningOp();
                    if (defOp &&
                        !funcOp->isAncestor(defOp) &&
                        defOp != funcOp.getOperation()) {
                        auto outerFunc =
                            defOp->getParentOfType<func::FuncOp>();
                        StringRef outerName =
                            outerFunc ? outerFunc.getSymName() : "<unknown>";
                        op->emitError()
                            << "CGEN_CLOSURE_003: lambda '" << funcName
                            << "' uses value defined in '" << outerName
                            << "' — likely a missing closure capture";
                        hasErrors = true;
                    }
                }
            });
        });

        if (hasErrors)
            signalPassFailure();
#endif
    }
};

} // namespace

std::unique_ptr<Pass> eco::createCheckEcoClosureCapturesPass() {
    return std::make_unique<CheckEcoClosureCapturesPass>();
}
