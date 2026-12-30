//===- EcoCaseDispatch.h - when an eco.case lowers to scf.if ---------------===//
//
// The native and the JVM back ends must take the same alternative of an `eco.case`, even when the scrutinee matches
// none of its tags. This header holds the test that decides which of two dispatch rules a case with two alternatives
// follows, so that both back ends ask the same question.
//
// An `eco.case` chooses one of several alternatives, each a region with a tag. Its key is what is compared with the
// tags: the scrutinee's constructor tag, or the scrutinee itself if it is an Int, a Char or an `i1` Bool. A string
// case, whose `case_kind` is `str`, compares the scrutinee with string patterns instead and is outside both rules.
//
// Natively a case with two alternatives can be lowered in two ways. `CaseToScfIfPattern`, in EcoControlFlowToSCF.cpp,
// makes it an `scf.if` that takes the second alternative when the key equals the second tag, and the first alternative
// otherwise. When `CaseOpLowering`, in EcoToLLVMControlFlow.cpp, lowers a case that the pattern declined, it takes the
// first alternative when the key equals the first tag, and the second otherwise. With two different tags, the results
// differ exactly when the key equals neither.
//
// `caseLowersToScfIf` is the pattern's whole condition. The pattern calls it to decide whether to rewrite a case. The
// JVM lowering (jvm/EcoToJvmFunction.cpp) makes no `scf.if`, and calls it to learn which rule to reproduce. The other
// functions are the parts of that condition, and the other case patterns of EcoControlFlowToSCF.cpp use some of them.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PASSES_ECOCASEDISPATCH_H
#define ECO_PASSES_ECOCASEDISPATCH_H

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/IR/Region.h"

namespace eco {

/// Returns whether the entry block of every alternative of `op` ends in `eco.yield`. An alternative with no block, or
/// with an empty entry block, makes the answer false. An entry block that is not empty must end in a terminator. Blocks
/// after the entry block are not looked at.
///
/// The case patterns of EcoControlFlowToSCF.cpp require this, because they copy each alternative up to its `eco.yield`
/// and turn that into an `scf.yield`.
inline bool hasPureYieldAlternatives(CaseOp op) {
    for (mlir::Region &alt : op.getAlternatives()) {
        if (alt.empty())
            return false;

        mlir::Block &block = alt.front();
        if (block.empty())
            return false;

        mlir::Operation *term = block.getTerminator();
        if (!mlir::isa<YieldOp>(term))
            return false;
    }
    return true;
}

/// Returns whether `op` compares its scrutinee with string patterns, which is so when its `case_kind` is `str`.
inline bool isStringCase(CaseOp op) {
    auto caseKindAttr = op.getCaseKindAttr();
    if (!caseKindAttr)
        return false;
    return caseKindAttr.getValue() == "str";
}

/// Returns whether a string case is nested inside `op`, at any depth. `op` itself does not count.
///
/// `caseLowersToScfIf`, and the patterns in EcoControlFlowToSCF.cpp for a case with more than two alternatives that is
/// not a string case, decline a case that has a string case nested inside it.
///
/// Each call walks the operations nested in `op` until it finds a string case.
inline bool computeContainsNestedStringCase(CaseOp op) {
    auto result = op.walk([&](CaseOp nested) -> mlir::WalkResult {
        if (nested != op && isStringCase(nested))
            return mlir::WalkResult::interrupt();
        return mlir::WalkResult::advance();
    });
    return result.wasInterrupted();
}

/// Returns whether any result of `op` has an aggregate type, one that lists the fields of a value: a tuple, record,
/// custom, cons or closure-environment type.
///
/// The case patterns of EcoControlFlowToSCF.cpp decline such a case.
inline bool hasAggregateResults(CaseOp op) {
    for (mlir::Type t : op.getResultTypes())
        if (mlir::isa<eco::Tuple2Type, eco::Tuple3Type, eco::RecordType,
                eco::CustomType, eco::ConsType, eco::ClosureEnvType>(t))
            return true;
    return false;
}

/// Returns whether `CaseToScfIfPattern` accepts `op`, so that natively it becomes an `scf.if`: the second alternative
/// is then taken when the key equals the second tag, and the first otherwise.
///
/// The answer is true when all of these hold:
/// - no result has an aggregate type;
/// - there are exactly two alternatives, and the entry block of each ends in `eco.yield`;
/// - `op` is not a string case, and no string case is nested inside it;
/// - `op` is not inside an `eco.joinpoint`, in either of its regions.
///
/// It describes `op` where it stands now: moving `op` out of a joinpoint, for example, can change it.
///
/// `containsNestedStringCase` is called with `op`, at most once and only if every other condition holds. It stands in
/// for `computeContainsNestedStringCase`, and must not return false when a string case is nested inside `op`, because
/// `op` would then be accepted. If it returns true when none is, `op` is declined. It is a parameter so that a caller
/// that asks repeatedly can answer from a cache instead of walking `op` each time.
template <typename ContainsNestedStringCase>
bool caseLowersToScfIf(CaseOp op, ContainsNestedStringCase containsNestedStringCase) {
    if (hasAggregateResults(op))
        return false;
    if (op.getAlternatives().size() != 2)
        return false;
    if (isStringCase(op))
        return false;
    if (!hasPureYieldAlternatives(op))
        return false;
    if (op->getParentOfType<JoinpointOp>())
        return false;
    if (containsNestedStringCase(op))
        return false;
    return true;
}

} // namespace eco

#endif // ECO_PASSES_ECOCASEDISPATCH_H
