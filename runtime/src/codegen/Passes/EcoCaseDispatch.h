//===- EcoCaseDispatch.h - when an eco.case lowers to scf.if ---------------===//
//
// The applicability rule of EcoControlFlowToSCF.cpp's CaseToScfIfPattern and
// the helpers it uses, shared with the JVM lowering (jvm/EcoToJvmFunction.cpp),
// which must reproduce the native dispatch of a two-way case that this rule
// selects: region 1 when the key equals tags[1], else region 0 (JVM_CGEN_008;
// plans/jvm-phase3-05-conversion.md). Every other case takes the first region
// whose tag matches, else the last; the two differ only for a key matching
// neither tag, so the JVM must know which rule applies. Extracted verbatim
// from EcoControlFlowToSCF.cpp.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PASSES_ECOCASEDISPATCH_H
#define ECO_PASSES_ECOCASEDISPATCH_H

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/IR/Region.h"

namespace eco {

// Returns whether every alternative of `op` is non-empty and ends in `eco.yield`, which every case pattern requires.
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

// Returns whether `op` has `case_kind` `str`.
inline bool isStringCase(CaseOp op) {
    auto caseKindAttr = op.getCaseKindAttr();
    if (!caseKindAttr)
        return false;
    return caseKindAttr.getValue() == "str";
}

// Returns whether any case nested at any depth inside `op`, other than `op` itself, is a `str` case.
//
// EcoToLLVM treats an `eco.case` inside an `scf.if`, `scf.index_switch` or `scf.while` as legal and does not lower
// it, so lowering `op` to SCF would
// leave such a nested string case to `CaseStringToScfIfChainPattern` alone.
inline bool computeContainsNestedStringCase(CaseOp op) {
    auto result = op.walk([&](CaseOp nested) -> mlir::WalkResult {
        if (nested != op && isStringCase(nested))
            return mlir::WalkResult::interrupt();
        return mlir::WalkResult::advance();
    });
    return result.wasInterrupted();
}

// Returns whether any result of `op` has a value-aggregate type: a tuple, record, custom, cons or closure-environment
// type.
//
// Every case pattern declines such a case, which is left for EcoToLLVM's `eco.case` lowering, whose result types
// admit aggregates.
inline bool hasAggregateResults(CaseOp op) {
    for (mlir::Type t : op.getResultTypes())
        if (mlir::isa<eco::Tuple2Type, eco::Tuple3Type, eco::RecordType,
                eco::CustomType, eco::ConsType, eco::ClosureEnvType>(t))
            return true;
    return false;
}

// Returns whether CaseToScfIfPattern lowers `op` to an `scf.if`: no aggregate result, exactly two alternatives, not a
// string case, every alternative ending in `eco.yield`, no `eco.joinpoint` ancestor, and no string case nested
// inside (`containsNestedStringCase(op)`: the pass answers from its memo, the JVM lowering by walking).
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
