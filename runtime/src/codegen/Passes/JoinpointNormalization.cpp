//===- JoinpointNormalization.cpp - Classify joinpoints for SCF lowering --===//
//
// An `eco.joinpoint` can express a loop, but it does not have to: it can also be code that is jumped to only from the
// joinpoint's continuation. This pass labels some of the joinpoints that are loops, meant for a later pass that turns
// such joinpoints into structured loops. That pass also needs the label `scf_case_loop`, which this one never gives
// in a verified module, as `hasSimpleCaseDispatch` explains. Despite the pass's name, attributes are all it changes.
//
// A joinpoint is a local label with a numeric id and two regions. The continuation runs when control reaches the
// joinpoint. The body runs when an `eco.jump` names the id, and the arguments of its entry block receive the jump's
// operands. A loop is a joinpoint whose body jumps to its own id; the jump in the continuation starts it.
//
// `createJoinpointNormalizationPass` in Passes.h says which labels there are and what a joinpoint needs for each. The
// functions below are the separate conditions. They look only at where ops stand, so an op counts whether or not
// control can reach it.
//
// A jump inside a joinpoint is matched to it by the id alone. The pass therefore depends on a rule that it does not
// check: no joinpoint has the same id as one nested in it.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Dominance.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

using namespace mlir;
using namespace ::eco;

namespace {

/// Returns whether an `eco.jump` anywhere in `op`'s body, at any depth of nesting, names `op`'s own id.
bool isLoopingJoinpoint(JoinpointOp op) {
    auto jpId = op.getId();
    bool hasLoopingJump = false;

    op.getBody().walk([&](JumpOp jump) {
        if (jump.getTarget() == jpId) {
            hasLoopingJump = true;
            return WalkResult::interrupt();
        }
        return WalkResult::advance();
    });

    return hasLoopingJump;
}

/// Returns whether `op`'s body contains exactly one `eco.return`, at any depth of nesting.
///
/// The returns of joinpoints nested in the body are counted too. Those in `op`'s own continuation are not.
bool isSingleExitJoinpoint(JoinpointOp op) {
    int returnCount = 0;

    op.getBody().walk([&](ReturnOp ret) {
        returnCount++;
        if (returnCount > 1)
            return WalkResult::interrupt();
        return WalkResult::advance();
    });

    return returnCount == 1;
}

/// Returns whether `op`'s continuation is normalized, which means that the first op of its entry block is an `eco.jump`
/// to `op`'s id. An empty continuation, or one whose entry block is empty, is not.
bool hasNormalizedContinuation(JoinpointOp op) {
    Region &cont = op.getContinuation();

    if (cont.empty())
        return false;

    Block &entryBlock = cont.front();
    if (entryBlock.empty())
        return false;

    Operation *firstOp = &entryBlock.front();
    if (auto jump = dyn_cast<JumpOp>(firstOp)) {
        return jump.getTarget() == op.getId();
    }

    return false;
}

/// Returns whether `op`'s body is a simple case dispatch: its entry block holds an `eco.case` with at least one
/// alternative that ends in `eco.return` and at least one that ends in an `eco.jump` to `op`'s id.
///
/// Only the first `eco.case` directly in the entry block is examined, and only the first block of each alternative. Ops
/// may stand before the case, and other alternatives may end in any other way, such as a jump to another joinpoint.
///
/// The verifier of `eco.case` requires each alternative that is not empty to end in `eco.yield`, so the result is false
/// for every joinpoint of a module that passes verification.
bool hasSimpleCaseDispatch(JoinpointOp op) {
    Region &body = op.getBody();

    if (body.empty())
        return false;

    Block &entryBlock = body.front();
    if (entryBlock.empty())
        return false;

    CaseOp topLevelCase = nullptr;
    for (Operation &bodyOp : entryBlock) {
        if (auto caseOp = dyn_cast<CaseOp>(&bodyOp)) {
            topLevelCase = caseOp;
            break;
        }
        if (bodyOp.hasTrait<OpTrait::IsTerminator>())
            break;
    }

    if (!topLevelCase)
        return false;

    bool hasExitBranch = false;
    bool hasLoopBranch = false;
    auto jpId = op.getId();

    for (Region &alt : topLevelCase.getAlternatives()) {
        if (alt.empty())
            continue;

        Block &altBlock = alt.front();
        if (altBlock.empty())
            continue;

        Operation *term = altBlock.getTerminator();
        if (isa<ReturnOp>(term)) {
            hasExitBranch = true;
        } else if (auto jump = dyn_cast<JumpOp>(term)) {
            if (jump.getTarget() == jpId) {
                hasLoopBranch = true;
            }
        }
    }

    return hasExitBranch && hasLoopBranch;
}

/// The module pass that `createJoinpointNormalizationPass` returns.
struct JoinpointNormalizationPass
    : public PassWrapper<JoinpointNormalizationPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(JoinpointNormalizationPass)

    StringRef getArgument() const override { return "eco-joinpoint-normalization"; }

    StringRef getDescription() const override {
        return "Classify joinpoints for SCF lowering eligibility";
    }

    /// Labels the joinpoints of the whole module, nested ones included. A label that is already there stays, even on a
    /// joinpoint that does not qualify for it.
    void runOnOperation() override {
        ModuleOp module = getOperation();
        auto *ctx = module.getContext();

        module.walk([&](JoinpointOp op) {
            bool looping = isLoopingJoinpoint(op);
            bool singleExit = isSingleExitJoinpoint(op);
            bool normalizedCont = hasNormalizedContinuation(op);
            bool simpleCaseDispatch = hasSimpleCaseDispatch(op);

            // A simple case dispatch may contain more than one return.
            bool isCandidate = looping && normalizedCont &&
                               (simpleCaseDispatch || singleExit);

            if (isCandidate) {
                op->setAttr("scf_candidate", UnitAttr::get(ctx));

                if (simpleCaseDispatch) {
                    op->setAttr("scf_case_loop", UnitAttr::get(ctx));
                }
            }
        });
    }
};

} // namespace

std::unique_ptr<Pass> eco::createJoinpointNormalizationPass() {
    return std::make_unique<JoinpointNormalizationPass>();
}
