//===- EcoControlFlowToSCF.cpp - Lower Eco control flow to SCF dialect ----===//
//
// Later passes such as EcoListTemplate and EcoListCursor work on structured control flow, `scf.while` loops and
// `scf.if` branches. The front end writes its loops as `scf.while` already, but most of its branches as `eco.case`.
// This pass rewrites `eco.case`, and one form of `eco.joinpoint`, into the scf dialect. It leaves in place the cases
// and joinpoints that no pattern takes.
//
// An `eco.case` chooses one of several alternatives, each a region with a tag, and yields that alternative's results.
// Its `case_kind` says what is compared with the tags: the scrutinee's constructor tag (`ctor`), the scrutinee itself
// if it is an Int (`int`) or a Char (`chr`), or a Bool held as an `i1` (`bool`, or `ctor` as well). A string case
// (`str`) compares the scrutinee with the literals in `string_patterns` instead. The last alternative is the default,
// taken when no earlier one matches, except in a case that `CaseToScfIfPattern` takes: there the first alternative is,
// as EcoCaseDispatch.h explains.
//
// An `eco.joinpoint` is a local label with a numeric id and two regions. Its continuation runs when control reaches the
// joinpoint, and its body runs when an `eco.jump` names the id.
//
// A case is rewritten by copying the ops of each alternative into a region of the new op, with the final `eco.yield`
// turned into an `scf.yield`. A case nested in an alternative is copied as it is, and the greedy driver then visits the
// copy. The patterns are:
//
// - `JoinpointToScfWhilePattern`: a joinpoint with the labels `scf_candidate` and `scf_case_loop`, which
//   JoinpointNormalization sets, becomes an `scf.while`. No joinpoint of a verified module has the form it needs.
// - `CaseStringToScfIfChainPattern`: a string case inside an `scf.if`, `scf.index_switch` or `scf.while` becomes a
//   chain of `scf.if`, with one equality test for each string pattern.
// - `CaseToScfIfPattern`: a case with two alternatives that is not a string case becomes one `scf.if`.
// - `CaseToScfIndexSwitchPattern`: a case with more than two alternatives becomes an `scf.index_switch`, unless it is a
//   string case, has an `i1` scrutinee, or is an `int` case with a tag outside [0, INT32_MAX].
// - `CaseToScfIfChainPattern`: an `int` case with more than two alternatives and a tag outside [0, INT32_MAX] becomes a
//   chain of `scf.if`.
//
// Every case pattern declines a case inside an `eco.joinpoint`, in either of its regions, and a case with a result of
// aggregate type, as `hasAggregateResults` defines it. The patterns for cases other than string cases also decline a
// case that contains a string case.
//
// What stays an `eco.case` or `eco.joinpoint` is left to EcoToLLVM. That pass cannot lower an `eco.case` that is
// inside an `scf.if`, `scf.index_switch` or `scf.while`: its conversion fails with an error. So
// `CaseStringToScfIfChainPattern` rewrites string cases inside those ops, and any other case that contains a string
// case is not turned into one of them. The failure can still happen when a case inside one of those ops is declined
// for another reason, such as an aggregate result or an enclosing joinpoint, or when `StringCaseMemo` gives an
// out-of-date answer.
//
// The greedy driver is run on the functions of the module in parallel, as `runOnOperation` describes.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/IR/Threading.h"
#include "mlir/Transforms/DialectConversion.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"

#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoCaseDispatch.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/Debug.h"

#include <cstdint>
#define DEBUG_TYPE "eco-cf-to-scf"

using namespace mlir;
using namespace ::eco;

namespace {

//===----------------------------------------------------------------------===//
// Helpers
//===----------------------------------------------------------------------===//

/// Returns the result types of `op`, which the scf op that replaces it takes as its own.
SmallVector<Type> getCaseResultTypes(CaseOp op) {
    return SmallVector<Type>(op.getResultTypes().begin(), op.getResultTypes().end());
}

/// Returns whether the scrutinee of `op` is an `i1`, a Bool that is not in a heap word.
bool hasI1Scrutinee(CaseOp op) {
    Type scrutineeType = op.getScrutinee().getType();
    if (auto intType = dyn_cast<IntegerType>(scrutineeType)) {
        return intType.getWidth() == 1;
    }
    return false;
}

/// Returns whether `op` has `case_kind` `int`.
bool isIntegerCase(CaseOp op) {
    auto caseKindAttr = op.getCaseKindAttr();
    if (!caseKindAttr)
        return false;
    return caseKindAttr.getValue() == "int";
}

/// Returns whether every tag of the `int` case `op`, the default's included, is in [0, INT32_MAX].
///
/// Of the `int` cases, only such a one can become an `scf.index_switch`. The limit keeps the switch correct even if it
/// is lowered to a switch on `i32`, where a larger tag would be cut: 5000000000 would match 705032704. Any other `int`
/// case with more than two alternatives is left to `CaseToScfIfChainPattern`, which compares in `i64`.
static bool intTagsFitI32Switch(CaseOp op) {
    for (int64_t tag : op.getTags())
        if (tag < 0 || tag > INT32_MAX)
            return false;
    return true;
}

/// Returns whether `op` has `case_kind` `chr`.
bool isCharCase(CaseOp op) {
    auto caseKindAttr = op.getCaseKindAttr();
    if (!caseKindAttr)
        return false;
    return caseKindAttr.getValue() == "chr";
}

/// A cache that remembers, for each case op, whether a string case is nested inside it.
///
/// The greedy driver can try the patterns on one op many times, and without the cache each try that gets as far as this
/// question would walk the ops nested in the op, up to the first string case. The driver is given the cache as its
/// listener, so an op's answer is forgotten when the op is erased, and a new op at the same address does not inherit
/// it.
///
/// An answer is not updated while the op lives. A cached false stays right, because no pattern puts a string case into
/// an op that had none. A cached true becomes wrong when the nested string cases are lowered, and the outer case is
/// then still declined. If the outer case is itself inside an `scf.if`, `scf.index_switch` or `scf.while`, EcoToLLVM
/// then fails on it, so a valid program does not compile. Whether that happens depends on which of the two cases the
/// driver visits first.
///
/// It has no lock. Each chunk of the pass has its own, used on one thread.
struct StringCaseMemo : public RewriterBase::Listener {
    DenseMap<Operation *, bool> cache;

    /// Returns whether a string case is nested inside `op`, at any depth, as `computeContainsNestedStringCase` found it
    /// the first time `op` was asked about.
    bool contains(CaseOp op) {
        auto it = cache.find(op.getOperation());
        if (it != cache.end())
            return it->second;
        bool result = computeContainsNestedStringCase(op);
        cache[op.getOperation()] = result;
        return result;
    }

    /// Forgets the answer for `op`, which is about to be erased.
    void notifyOperationErased(Operation *op) override { cache.erase(op); }
};

//===----------------------------------------------------------------------===//
// Pattern: two-way eco.case -> scf.if
//===----------------------------------------------------------------------===//

/// A pattern that lowers an `eco.case` with exactly two alternatives to an `scf.if`. `caseLowersToScfIf` is its whole
/// condition.
///
/// The `scf.if` tests whether the scrutinee matches `tags[1]`, so the second alternative becomes the then region and
/// the first the else region:
///
///     %result = eco.case %scrutinee : !eco.value [tag0, tag1] -> (T0) {case_kind = "ctor"} {
///       ... eco.yield %v0 : T0
///     }, {
///       ... eco.yield %v1 : T0
///     }
///
/// becomes
///
///     %tag = eco.get_tag %scrutinee : !eco.value -> i32
///     %cond = arith.cmpi eq, %tag, %c_tag1 : i32
///     %result = scf.if %cond -> (T0) {
///       ... scf.yield %v1 : T0
///     } else {
///       ... scf.yield %v0 : T0
///     }
///
/// An `i1` scrutinee is the condition itself, inverted when `tags[1]` is not 1. The scrutinee of an `int` or `chr` case
/// is compared with `tags[1]` as an `i64` or `i32`, and is unboxed first if it is an `!eco.value`, which the verifier
/// of `eco.case` does not allow. Any other scrutinee is compared by its constructor tag.
///
/// String cases are declined because the constructor tag of a String says nothing about its contents.
struct CaseToScfIfPattern : public OpRewritePattern<CaseOp> {
    StringCaseMemo *stringCaseMemo; ///< Not owned and not null; must outlive the pattern.

    /// Creates the pattern with `benefit`. It asks `memo` whether a case contains a string case; `memo` must not be
    /// null, and must outlive the pattern.
    CaseToScfIfPattern(MLIRContext *ctx, StringCaseMemo *memo, PatternBenefit benefit)
        : OpRewritePattern(ctx, benefit), stringCaseMemo(memo) {}

    LogicalResult matchAndRewrite(CaseOp op,
                                  PatternRewriter &rewriter) const override {
        LLVM_DEBUG(llvm::dbgs() << "CaseToScfIfPattern: trying to match eco.case at "
                                 << op.getLoc() << "\n");

        if (!caseLowersToScfIf(op, [&](CaseOp c) { return stringCaseMemo->contains(c); }))
            return failure();
        auto alts = op.getAlternatives();

        auto resultTypes = getCaseResultTypes(op);

        LLVM_DEBUG(llvm::dbgs() << "  -> MATCHED! Converting to scf.if\n");

        auto loc = op.getLoc();
        auto tags = op.getTags();

        Value cond;
        if (hasI1Scrutinee(op)) {
            // The verifier of `eco.case` allows only 0 and 1 as tags of an `i1` scrutinee.
            if (tags[1] == 1) {
                cond = op.getScrutinee();
            } else {
                auto trueConst = arith::ConstantOp::create(rewriter,
                    loc, rewriter.getI1Type(), rewriter.getIntegerAttr(rewriter.getI1Type(), 1));
                cond = arith::XOrIOp::create(rewriter, loc, op.getScrutinee(), trueConst);
            }
        } else if (isIntegerCase(op)) {
            auto i64Ty = rewriter.getI64Type();
            Value scrutinee = op.getScrutinee();
            Value intVal;
            if (scrutinee.getType() == i64Ty) {
                intVal = scrutinee;
            } else {
                intVal = UnboxOp::create(rewriter, loc, i64Ty, scrutinee);
            }

            auto tagConstant = arith::ConstantOp::create(rewriter,
                loc, rewriter.getI64IntegerAttr(tags[1]));
            cond = arith::CmpIOp::create(rewriter,
                loc, arith::CmpIPredicate::eq, intVal, tagConstant);
        } else if (isCharCase(op)) {
            auto charTy = eco::getEcoCharType(rewriter.getContext());
            Value scrutinee = op.getScrutinee();
            Value charVal;
            if (eco::isEcoCharType(scrutinee.getType())) {
                charVal = scrutinee;
            } else {
                charVal = UnboxOp::create(rewriter, loc, charTy, scrutinee);
            }

            // A tag is taken to be a code point, which fits in `i32`.
            auto tagConstant = arith::ConstantOp::create(rewriter,
                loc, rewriter.getIntegerAttr(charTy, tags[1]));
            cond = arith::CmpIOp::create(rewriter,
                loc, arith::CmpIPredicate::eq, charVal, tagConstant);
        } else {
            auto tag = GetTagOp::create(rewriter, loc, rewriter.getI32Type(),
                                                 op.getScrutinee());

            auto tagConstant = arith::ConstantOp::create(rewriter,
                loc, rewriter.getI32IntegerAttr(tags[1]));
            cond = arith::CmpIOp::create(rewriter,
                loc, arith::CmpIPredicate::eq, tag, tagConstant);
        }

        auto ifOp = scf::IfOp::create(rewriter, loc, resultTypes, cond,
                                               /*withElseRegion=*/true);

        {
            Region &thenRegion = ifOp.getThenRegion();
            Block *thenBlock = &thenRegion.front();

            // The builder may have added a default scf.yield; the alternative supplies its own.
            if (!thenBlock->empty()) {
                if (auto existingYield = dyn_cast<scf::YieldOp>(thenBlock->getTerminator())) {
                    rewriter.eraseOp(existingYield);
                }
            }

            rewriter.setInsertionPointToStart(thenBlock);

            IRMapping mapping;

            Region &alt1 = alts[1];
            Block &alt1Block = alt1.front();

            for (Operation &bodyOp : alt1Block.getOperations()) {
                if (auto yieldOp = dyn_cast<YieldOp>(&bodyOp)) {
                    SmallVector<Value> yieldOperands;
                    for (Value operand : yieldOp.getOperands())
                        yieldOperands.push_back(mapping.lookupOrDefault(operand));
                    scf::YieldOp::create(rewriter, loc, yieldOperands);
                    break;  // YieldOp is last
                }
                rewriter.clone(bodyOp, mapping);  // includes nested eco.case
            }
        }

        {
            Region &elseRegion = ifOp.getElseRegion();
            Block *elseBlock = &elseRegion.front();

            if (!elseBlock->empty()) {
                if (auto existingYield = dyn_cast<scf::YieldOp>(elseBlock->getTerminator())) {
                    rewriter.eraseOp(existingYield);
                }
            }

            rewriter.setInsertionPointToStart(elseBlock);

            IRMapping mapping;

            Region &alt0 = alts[0];
            Block &alt0Block = alt0.front();

            for (Operation &bodyOp : alt0Block.getOperations()) {
                if (auto yieldOp = dyn_cast<YieldOp>(&bodyOp)) {
                    SmallVector<Value> yieldOperands;
                    for (Value operand : yieldOp.getOperands())
                        yieldOperands.push_back(mapping.lookupOrDefault(operand));
                    scf::YieldOp::create(rewriter, loc, yieldOperands);
                    break;  // YieldOp is last
                }
                rewriter.clone(bodyOp, mapping);  // includes nested eco.case
            }
        }

        rewriter.replaceOp(op, ifOp.getResults());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Pattern: multi-way eco.case -> scf.index_switch
//===----------------------------------------------------------------------===//

/// A pattern that lowers an `eco.case` with more than two alternatives to an `scf.index_switch`.
///
/// The switch's cases are the tags and alternatives before the last, and the last alternative is its default region.
/// The switch is on the Int or Char of an `int` or `chr` case, unboxed first if it is an `!eco.value`, and on the
/// constructor tag of any other case.
///
/// It declines string cases and `i1` scrutinees. It also declines `int` cases with a tag outside [0, INT32_MAX], and
/// `CaseToScfIfChainPattern` takes those. Lastly, it declines a case that contains a string case, is inside an
/// `eco.joinpoint`, has a result of aggregate type, or has an alternative that does not end in `eco.yield`.
struct CaseToScfIndexSwitchPattern : public OpRewritePattern<CaseOp> {
    StringCaseMemo *stringCaseMemo; ///< Not owned and not null; must outlive the pattern.

    /// Creates the pattern with `benefit`. It asks `memo` whether a case contains a string case; `memo` must not be
    /// null, and must outlive the pattern.
    CaseToScfIndexSwitchPattern(MLIRContext *ctx, StringCaseMemo *memo, PatternBenefit benefit)
        : OpRewritePattern(ctx, benefit), stringCaseMemo(memo) {}

    LogicalResult matchAndRewrite(CaseOp op,
                                  PatternRewriter &rewriter) const override {
        if (hasAggregateResults(op))
            return failure();
        auto alts = op.getAlternatives();

        if (alts.size() <= 2)
            return failure();

        if (!hasPureYieldAlternatives(op))
            return failure();

        if (hasI1Scrutinee(op))
            return failure();

        if (isStringCase(op))
            return failure();

        if (isIntegerCase(op) && !intTagsFitI32Switch(op))
            return failure();
        // The tags of a `chr` case are taken to be code points, which fit, and are not checked.

        if (op->getParentOfType<JoinpointOp>())
            return failure();

        if (stringCaseMemo->contains(op))
            return failure();

        auto resultTypes = getCaseResultTypes(op);

        auto loc = op.getLoc();
        auto tags = op.getTags();

        Value indexTag;
        Value scrutinee = op.getScrutinee();
        Type scrutineeType = scrutinee.getType();

        if (isCharCase(op)) {
            // A code point is unsigned, hence the zero-extending cast.
            auto charTy = eco::getEcoCharType(rewriter.getContext());
            Value charVal;
            if (eco::isEcoCharType(scrutineeType)) {
                charVal = scrutinee;
            } else {
                charVal = UnboxOp::create(rewriter, loc, charTy, scrutinee);
            }
            indexTag = arith::IndexCastUIOp::create(rewriter,
                loc, rewriter.getIndexType(), charVal);
        } else if (isIntegerCase(op)) {
            auto i64Ty = rewriter.getI64Type();
            Value intVal;
            if (scrutineeType == i64Ty) {
                intVal = scrutinee;
            } else {
                intVal = UnboxOp::create(rewriter, loc, i64Ty, scrutinee);
            }
            // A scrutinee outside [0, INT32_MAX] could match a case value if the
            // switch were lowered to a switch on `i32`: cut to 32 bits, both 2^32 +
            // 7 and -2^32 + 7 are 7. It is replaced by a sentinel that is no case
            // value, so it reaches the default region. The sentinel is the least
            // non-negative number that is not among the tags before the last. There
            // are tags.size() - 1 such tags, so the sentinel is at most tags.size()
            // - 1.
            int64_t sentinel = 0;
            {
                llvm::SmallDenseSet<int64_t> caseTags(tags.begin(),
                                                      tags.end() - 1);
                while (caseTags.contains(sentinel))
                    ++sentinel;
            }
            auto maxC = arith::ConstantOp::create(rewriter,
                loc, rewriter.getI64IntegerAttr(INT32_MAX));
            // The compare is unsigned, so a negative scrutinee is out of range too.
            auto inRange = arith::CmpIOp::create(rewriter,
                loc, arith::CmpIPredicate::ule, intVal, maxC);
            auto sentC = arith::ConstantOp::create(rewriter,
                loc, rewriter.getI64IntegerAttr(sentinel));
            Value clamped = arith::SelectOp::create(rewriter,
                loc, inRange, intVal, sentC);
            indexTag = arith::IndexCastOp::create(rewriter,
                loc, rewriter.getIndexType(), clamped);
        } else {
            auto tag = GetTagOp::create(rewriter, loc, rewriter.getI32Type(),
                                                 scrutinee);
            indexTag = arith::IndexCastOp::create(rewriter,
                loc, rewriter.getIndexType(), tag);
        }

        SmallVector<int64_t> caseValues;
        for (size_t i = 0; i < tags.size() - 1; ++i) {
            caseValues.push_back(tags[i]);
        }

        auto switchOp = scf::IndexSwitchOp::create(rewriter,
            loc, resultTypes, indexTag, caseValues, caseValues.size());

        for (size_t i = 0; i < alts.size() - 1; ++i) {
            Region &caseRegion = switchOp.getCaseRegions()[i];
            Block *caseBlock = &caseRegion.emplaceBlock();
            rewriter.setInsertionPointToStart(caseBlock);

            IRMapping mapping;
            Region &alt = alts[i];
            Block &altBlock = alt.front();

            for (Operation &bodyOp : altBlock.getOperations()) {
                if (auto yieldOp = dyn_cast<YieldOp>(&bodyOp)) {
                    SmallVector<Value> yieldOperands;
                    for (Value operand : yieldOp.getOperands())
                        yieldOperands.push_back(mapping.lookupOrDefault(operand));
                    scf::YieldOp::create(rewriter, loc, yieldOperands);
                    break;  // YieldOp is last
                }
                rewriter.clone(bodyOp, mapping);  // includes nested eco.case
            }
        }

        {
            Region &defaultRegion = switchOp.getDefaultRegion();
            Block *defaultBlock = &defaultRegion.emplaceBlock();
            rewriter.setInsertionPointToStart(defaultBlock);

            IRMapping mapping;
            Region &lastAlt = alts[alts.size() - 1];
            Block &lastAltBlock = lastAlt.front();

            for (Operation &bodyOp : lastAltBlock.getOperations()) {
                if (auto yieldOp = dyn_cast<YieldOp>(&bodyOp)) {
                    SmallVector<Value> yieldOperands;
                    for (Value operand : yieldOp.getOperands())
                        yieldOperands.push_back(mapping.lookupOrDefault(operand));
                    scf::YieldOp::create(rewriter, loc, yieldOperands);
                    break;  // YieldOp is last
                }
                rewriter.clone(bodyOp, mapping);  // includes nested eco.case
            }
        }

        rewriter.replaceOp(op, switchOp.getResults());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Pattern: eco.case -> nested scf.if chain (int cases with a tag outside [0, INT32_MAX])
//===----------------------------------------------------------------------===//

/// Copies the ops of `alt`'s entry block to the rewriter's insertion point, up to and including its first `eco.yield`,
/// which becomes an `scf.yield` of the same operands. `alt` must have a block.
///
/// Operands that `mapping` has an entry for are replaced; any other is used as it is. `mapping` receives the results of
/// the copied ops.
static void cloneAlternativeWithScfYield(Region &alt, PatternRewriter &rewriter,
                                         Location loc, IRMapping &mapping) {
    Block &altBlock = alt.front();
    for (Operation &bodyOp : altBlock.getOperations()) {
        if (auto yieldOp = dyn_cast<YieldOp>(&bodyOp)) {
            SmallVector<Value> yieldOperands;
            for (Value operand : yieldOp.getOperands())
                yieldOperands.push_back(mapping.lookupOrDefault(operand));
            scf::YieldOp::create(rewriter, loc, yieldOperands);
            break;  // YieldOp is last
        }
        Operation *cloned = rewriter.clone(bodyOp, mapping);
        for (auto [oldRes, newRes] : llvm::zip(bodyOp.getResults(), cloned->getResults()))
            mapping.map(oldRes, newRes);
    }
}

/// A pattern that lowers an `int` `eco.case` with more than two alternatives and at least one tag outside [0,
/// INT32_MAX] to a chain of `scf.if` that compares in `i64`.
///
/// Each alternative before the last becomes `if (value == tag) { alternative } else { next test }`, and the last, which
/// is the default, is the innermost else. These are the `int` cases that `CaseToScfIndexSwitchPattern` declines for
/// their tags.
///
/// It declines a case that contains a string case, is inside an `eco.joinpoint`, has a result of aggregate type, or has
/// an alternative that does not end in `eco.yield`.
struct CaseToScfIfChainPattern : public OpRewritePattern<CaseOp> {
    StringCaseMemo *stringCaseMemo; ///< Not owned and not null; must outlive the pattern.

    /// Creates the pattern with `benefit`. It asks `memo` whether a case contains a string case; `memo` must not be
    /// null, and must outlive the pattern.
    CaseToScfIfChainPattern(MLIRContext *ctx, StringCaseMemo *memo, PatternBenefit benefit)
        : OpRewritePattern(ctx, benefit), stringCaseMemo(memo) {}

    LogicalResult matchAndRewrite(CaseOp op,
                                  PatternRewriter &rewriter) const override {
        if (hasAggregateResults(op))
            return failure();
        auto alts = op.getAlternatives();

        if (alts.size() <= 2)
            return failure();

        if (!isIntegerCase(op))
            return failure();

        if (intTagsFitI32Switch(op))
            return failure();

        if (!hasPureYieldAlternatives(op))
            return failure();

        if (op->getParentOfType<JoinpointOp>())
            return failure();

        if (stringCaseMemo->contains(op))
            return failure();

        auto loc = op.getLoc();
        auto resultTypes = getCaseResultTypes(op);

        return lowerIntCaseToIfChain(op, rewriter, loc, resultTypes);
    }

private:
    /// Replaces `op` with the results of the `scf.if` chain that `buildIntIfChain` builds, and returns success. An
    /// `!eco.value` scrutinee is unboxed to `i64` first. `resultTypes` must be the result types of `op`.
    LogicalResult lowerIntCaseToIfChain(CaseOp op, PatternRewriter &rewriter,
                                        Location loc,
                                        SmallVector<Type> &resultTypes) const {
        auto alts = op.getAlternatives();
        auto tags = op.getTags();
        auto i64Ty = rewriter.getI64Type();

        Value scrutinee = op.getScrutinee();
        Value unboxed;
        if (scrutinee.getType() == i64Ty) {
            unboxed = scrutinee;
        } else {
            unboxed = UnboxOp::create(rewriter, loc, i64Ty, scrutinee);
        }

        size_t numAlts = alts.size();
        ValueRange results = buildIntIfChain(rewriter, loc, unboxed, tags, alts,
                                             resultTypes, 0, numAlts);

        rewriter.replaceOp(op, results);
        return success();
    }

    /// Builds, at the insertion point, the `scf.if` that tests `unboxed` against `tags[altIdx]`, and returns its
    /// results, which are valid as long as that `scf.if` exists.
    ///
    /// `altIdx` must be less than `numAlts - 1`, where `numAlts` is the size of `alts`. The else region holds the tests
    /// of the alternatives after `altIdx`, or, when only the last alternative is left, that alternative. The insertion
    /// point is left inside the new `scf.if`.
    ValueRange buildIntIfChain(PatternRewriter &rewriter, Location loc,
                               Value unboxed, ArrayRef<int64_t> tags,
                               MutableArrayRef<Region> alts,
                               SmallVector<Type> &resultTypes,
                               size_t altIdx, size_t numAlts) const {
        auto tagConst = arith::ConstantOp::create(rewriter,
            loc, rewriter.getI64IntegerAttr(tags[altIdx]));
        auto cond = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::eq, unboxed, tagConst);

        auto ifOp = scf::IfOp::create(rewriter, loc, resultTypes, cond,
                                               /*withElseRegion=*/true);

        {
            Block *thenBlock = &ifOp.getThenRegion().front();
            if (!thenBlock->empty()) {
                if (auto existingYield = dyn_cast<scf::YieldOp>(thenBlock->getTerminator()))
                    rewriter.eraseOp(existingYield);
            }
            rewriter.setInsertionPointToStart(thenBlock);
            IRMapping mapping;
            cloneAlternativeWithScfYield(alts[altIdx], rewriter, loc, mapping);
        }

        {
            Block *elseBlock = &ifOp.getElseRegion().front();
            if (!elseBlock->empty()) {
                if (auto existingYield = dyn_cast<scf::YieldOp>(elseBlock->getTerminator()))
                    rewriter.eraseOp(existingYield);
            }
            rewriter.setInsertionPointToStart(elseBlock);
            if (altIdx + 2 == numAlts) {
                IRMapping mapping;
                cloneAlternativeWithScfYield(alts[altIdx + 1], rewriter, loc, mapping);
            } else {
                ValueRange inner = buildIntIfChain(rewriter, loc, unboxed, tags, alts,
                                                   resultTypes, altIdx + 1, numAlts);
                // The recursive call moved the insertion point into the inner scf.if; the yield belongs after it.
                rewriter.setInsertionPointToEnd(elseBlock);
                scf::YieldOp::create(rewriter, loc, inner);
            }
        }

        return ifOp.getResults();
    }
};

//===----------------------------------------------------------------------===//
// Pattern: eco.case with case_kind="str" -> nested scf.if chain
//===----------------------------------------------------------------------===//

/// Returns whether string cases are compared with `eco.value.eq` rather than with a call to `Elm_Kernel_Utils_equal`.
/// That is so unless the environment variable `ECO_VALUE_EQ_STRCASE` is exactly `0`. The variable is read once per
/// process.
///
/// EcoToLLVMControlFlow.cpp has an identical copy for the string cases it lowers. The two must change together, or the
/// two kinds of string case will be compared differently.
static bool valueEqStrCaseEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_VALUE_EQ_STRCASE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}


/// A pattern that lowers a string `eco.case` inside an `scf.if`, `scf.index_switch` or `scf.while`, at any depth, to a
/// chain of `scf.if`. EcoToLLVM lowers a string case that is not inside one of those ops.
///
/// Each alternative before the last becomes `if (scrutinee == pattern) { alternative } else { next test }`, where the
/// pattern is the matching entry of `string_patterns`, made into an `eco.string_literal`. The last alternative is the
/// innermost else. The equality is `eco.value.eq` or, when `valueEqStrCaseEnabled` is false, a call to
/// `Elm_Kernel_Utils_equal` whose result is unboxed to `i1`.
///
/// It declines a case that has fewer than two alternatives or no `string_patterns`, is inside an `eco.joinpoint`, has a
/// result of aggregate type, or has an alternative that does not end in `eco.yield`.
struct CaseStringToScfIfChainPattern : public OpRewritePattern<CaseOp> {
    using OpRewritePattern::OpRewritePattern;

    LogicalResult matchAndRewrite(CaseOp op,
                                  PatternRewriter &rewriter) const override {
        if (hasAggregateResults(op))
            return failure();
        if (!isStringCase(op))
            return failure();

        auto alts = op.getAlternatives();
        if (alts.size() < 2)
            return failure();

        if (!hasPureYieldAlternatives(op))
            return failure();

        if (op->getParentOfType<JoinpointOp>())
            return failure();

        if (!op->getParentOfType<scf::IfOp>() &&
            !op->getParentOfType<scf::IndexSwitchOp>() &&
            !op->getParentOfType<scf::WhileOp>())
            return failure();

        auto stringPatternsAttr = op.getStringPatternsAttr();
        if (!stringPatternsAttr)
            return failure();

        auto loc = op.getLoc();
        auto resultTypes = getCaseResultTypes(op);
        Value scrutinee = op.getScrutinee();

        if (!valueEqStrCaseEnabled()) {
            auto module = op->getParentOfType<ModuleOp>();
            ensureEqualDeclared(rewriter, module, loc);
        }

        auto ifOp = buildStringIfChain(rewriter, loc, scrutinee, alts,
                                        stringPatternsAttr, resultTypes,
                                        0, alts.size());

        rewriter.replaceOp(op, ifOp->getResults());
        return success();
    }

private:
    /// Declares `Elm_Kernel_Utils_equal` as a private `func.func` from two `!eco.value` to one, at the start of
    /// `module`, unless `module` already has a symbol of that name.
    ///
    /// `runOnOperation` has declared it before any pattern runs, so during the pass this only finds it. That matters
    /// because chunks run in parallel, and none may add an op to the module.
    void ensureEqualDeclared(PatternRewriter &rewriter,
                             ModuleOp module, Location loc) const {
        if (module.lookupSymbol("Elm_Kernel_Utils_equal"))
            return;
        auto savedInsertPoint = rewriter.saveInsertionPoint();
        rewriter.setInsertionPointToStart(module.getBody());
        auto ecoValueTy = eco::ValueType::get(rewriter.getContext());
        auto funcTy = rewriter.getFunctionType({ecoValueTy, ecoValueTy}, {ecoValueTy});
        auto funcOp = func::FuncOp::create(rewriter, loc, "Elm_Kernel_Utils_equal", funcTy);
        funcOp.setPrivate();
        rewriter.restoreInsertionPoint(savedInsertPoint);
    }

    /// Builds, at the insertion point, the chain of `scf.if` that tests `scrutinee` against `stringPatterns[altIdx]`
    /// and the patterns after it, and returns the outermost `scf.if`. The insertion point is left inside that `scf.if`.
    ///
    /// `altIdx` must be less than `numAlts - 1`, where `numAlts` is the size of `alts`. `stringPatterns` must hold a
    /// `StringAttr` for each alternative before the last, which the verifier of `eco.case` checks.
    scf::IfOp buildStringIfChain(PatternRewriter &rewriter, Location loc,
                             Value scrutinee, MutableArrayRef<Region> alts,
                             ArrayAttr stringPatterns,
                             SmallVector<Type> &resultTypes,
                             size_t altIdx, size_t numAlts) const {
        if (altIdx == numAlts - 1) {
            llvm_unreachable("base case should not be reached directly");
        }

        // The last test: its else region is the default alternative, not another test.
        if (altIdx == numAlts - 2) {
            auto patternStr = cast<StringAttr>(stringPatterns[altIdx]).getValue();
            auto strLitOp = StringLiteralOp::create(rewriter, loc,
                eco::ValueType::get(rewriter.getContext()), patternStr);
            auto ecoValueTy = eco::ValueType::get(rewriter.getContext());
            Value cond;
            if (valueEqStrCaseEnabled()) {
                cond = eco::ValueEqOp::create(rewriter,
                    loc, rewriter.getI1Type(), scrutinee, strLitOp);
            } else {
                auto callOp = func::CallOp::create(rewriter,
                    loc, "Elm_Kernel_Utils_equal",
                    TypeRange{ecoValueTy},
                    ValueRange{scrutinee, strLitOp});
                cond = UnboxOp::create(rewriter, loc, rewriter.getI1Type(),
                                                callOp.getResult(0));
            }

            auto ifOp = scf::IfOp::create(rewriter, loc, resultTypes, cond,
                                                    /*withElseRegion=*/true);
            {
                Block *thenBlock = &ifOp.getThenRegion().front();
                if (!thenBlock->empty())
                    if (auto y = dyn_cast<scf::YieldOp>(thenBlock->getTerminator()))
                        rewriter.eraseOp(y);
                rewriter.setInsertionPointToStart(thenBlock);
                IRMapping mapping;
                cloneAlternativeWithScfYield(alts[altIdx], rewriter, loc, mapping);
            }
            {
                Block *elseBlock = &ifOp.getElseRegion().front();
                if (!elseBlock->empty())
                    if (auto y = dyn_cast<scf::YieldOp>(elseBlock->getTerminator()))
                        rewriter.eraseOp(y);
                rewriter.setInsertionPointToStart(elseBlock);
                IRMapping mapping;
                cloneAlternativeWithScfYield(alts[numAlts - 1], rewriter, loc, mapping);
            }
            return ifOp;
        }

        auto patternStr = cast<StringAttr>(stringPatterns[altIdx]).getValue();
        auto strLitOp = StringLiteralOp::create(rewriter, loc,
            eco::ValueType::get(rewriter.getContext()), patternStr);

        auto ecoValueTy = eco::ValueType::get(rewriter.getContext());
        auto i1Ty = rewriter.getI1Type();
        Value cond;
        if (valueEqStrCaseEnabled()) {
            cond = eco::ValueEqOp::create(rewriter, loc, i1Ty, scrutinee, strLitOp);
        } else {
            auto callOp = func::CallOp::create(rewriter,
                loc, "Elm_Kernel_Utils_equal",
                TypeRange{ecoValueTy},
                ValueRange{scrutinee, strLitOp});
            cond = UnboxOp::create(rewriter, loc, i1Ty, callOp.getResult(0));
        }

        auto ifOp = scf::IfOp::create(rewriter, loc, resultTypes, cond,
                                                /*withElseRegion=*/true);

        {
            Block *thenBlock = &ifOp.getThenRegion().front();
            if (!thenBlock->empty())
                if (auto existingYield = dyn_cast<scf::YieldOp>(thenBlock->getTerminator()))
                    rewriter.eraseOp(existingYield);
            rewriter.setInsertionPointToStart(thenBlock);
            IRMapping mapping;
            cloneAlternativeWithScfYield(alts[altIdx], rewriter, loc, mapping);
        }

        {
            Block *elseBlock = &ifOp.getElseRegion().front();
            if (!elseBlock->empty()) {
                if (auto existingYield = dyn_cast<scf::YieldOp>(elseBlock->getTerminator()))
                    rewriter.eraseOp(existingYield);
            }
            rewriter.setInsertionPointToStart(elseBlock);
            auto innerIfOp = buildStringIfChain(rewriter, loc, scrutinee, alts,
                                                   stringPatterns, resultTypes,
                                                   altIdx + 1, numAlts);
            // The recursive call leaves the insertion point inside the inner scf.if.
            rewriter.setInsertionPointToEnd(elseBlock);
            scf::YieldOp::create(rewriter, loc, innerIfOp->getResults());
        }

        return ifOp;
    }
};

//===----------------------------------------------------------------------===//
// Pattern: labelled joinpoint -> scf.while
//===----------------------------------------------------------------------===//

/// Returns the first `eco.case` directly in the entry block of `op`'s body, or a null op if there is none.
static CaseOp findTopLevelCase(JoinpointOp op) {
    Region &body = op.getBody();
    if (body.empty())
        return nullptr;

    Block &entryBlock = body.front();
    for (Operation &bodyOp : entryBlock) {
        if (auto caseOp = dyn_cast<CaseOp>(&bodyOp))
            return caseOp;
    }
    return nullptr;
}

/// Returns the index of the exit alternative of `caseOp`, the index of its loop alternative and the exit alternative's
/// tag, in that order, or `(-1, -1, 0)` if either alternative is missing.
///
/// The exit alternative ends in `eco.return`, and the loop alternative in an `eco.jump` that names `jpId`. Where
/// several qualify, the last one is taken. Only the first block of each alternative is examined.
static std::tuple<int, int, int64_t> analyzeCaseAlternatives(CaseOp caseOp, int64_t jpId) {
    auto alts = caseOp.getAlternatives();
    auto tags = caseOp.getTags();

    int exitIdx = -1;
    int loopIdx = -1;

    for (size_t i = 0; i < alts.size(); ++i) {
        Region &alt = alts[i];
        if (alt.empty())
            continue;

        Block &block = alt.front();
        if (block.empty())
            continue;

        Operation *term = block.getTerminator();
        if (isa<ReturnOp>(term)) {
            exitIdx = i;
        } else if (auto jump = dyn_cast<JumpOp>(term)) {
            if (jump.getTarget() == static_cast<uint64_t>(jpId)) {
                loopIdx = i;
            }
        }
    }

    if (exitIdx >= 0 && loopIdx >= 0) {
        return {exitIdx, loopIdx, tags[exitIdx]};
    }
    return {-1, -1, 0};
}

/// Returns the first `eco.jump` directly in the entry block of `op`'s continuation that names `op`'s id, or a null op
/// if there is none. Its operands are the loop's initial values.
static JumpOp getInitialJump(JoinpointOp op) {
    Region &cont = op.getContinuation();
    if (cont.empty())
        return nullptr;

    Block &entryBlock = cont.front();
    for (Operation &contOp : entryBlock) {
        if (auto jump = dyn_cast<JumpOp>(&contOp)) {
            if (jump.getTarget() == op.getId())
                return jump;
        }
    }
    return nullptr;
}

/// A pattern that lowers an `eco.joinpoint` with the labels `scf_candidate` and `scf_case_loop` to an `scf.while`.
///
/// It needs a body whose first `eco.case` has an exit alternative, which ends in `eco.return`, and a loop alternative,
/// which ends in an `eco.jump` back to the joinpoint. The verifier of `eco.case` requires every alternative to end in
/// `eco.yield`, so the pattern matches no joinpoint of a verified module. The continuation must hold a jump to the
/// joinpoint, which gives the initial values, and a joinpoint without arguments is declined.
///
/// For example,
///
///     eco.joinpoint id(%val: !eco.value) {
///       eco.case %val [exit_tag, loop_tag] {
///         eco.return
///       }, {
///         %next = eco.project %val[1]
///         eco.jump id(%next : !eco.value)
///       }
///     } continuation {
///       eco.jump id(%initial : !eco.value)
///     }
///
/// becomes
///
///     %final = scf.while (%arg = %initial) : (!eco.value) -> !eco.value {
///       %tag = eco.get_tag %arg
///       %continue = arith.cmpi ne, %tag, %exit_tag
///       scf.condition(%continue) %arg : !eco.value
///     } do {
///     ^bb0(%arg : !eco.value):
///       %next = eco.project %arg[1]
///       scf.yield %next : !eco.value
///     }
///     // the exit alternative's ops, using %final
///
/// The loop goes on while the scrutinee's constructor tag differs from the exit tag, whatever the case's `case_kind`
/// is. The loop alternative becomes the loop's body, and its jump's operands the yield. The exit alternative's ops are
/// placed after the loop, with the joinpoint's arguments replaced by the loop's results.
///
/// Everything else in the joinpoint is dropped: the `eco.return` with its operands, any other alternative, and the
/// other ops of the body and the continuation. Nothing checks that they were not needed.
struct JoinpointToScfWhilePattern : public OpRewritePattern<JoinpointOp> {
    using OpRewritePattern::OpRewritePattern;

    LogicalResult matchAndRewrite(JoinpointOp op,
                                  PatternRewriter &rewriter) const override {
        if (!op->hasAttr("scf_candidate"))
            return failure();

        if (!op->hasAttr("scf_case_loop"))
            return failure();

        auto loc = op.getLoc();

        CaseOp topCase = findTopLevelCase(op);
        if (!topCase)
            return failure();

        auto [exitIdx, loopIdx, exitTag] = analyzeCaseAlternatives(topCase, op.getId());
        if (exitIdx < 0 || loopIdx < 0)
            return failure();

        JumpOp initialJump = getInitialJump(op);
        if (!initialJump)
            return failure();

        Block &bodyEntry = op.getBody().front();
        SmallVector<Type> loopStateTypes;
        SmallVector<Value> initialValues;

        for (BlockArgument arg : bodyEntry.getArguments()) {
            loopStateTypes.push_back(arg.getType());
        }
        for (Value arg : initialJump.getArgs()) {
            initialValues.push_back(arg);
        }

        if (loopStateTypes.empty())
            return failure();

        auto whileOp = scf::WhileOp::create(rewriter,
            loc, loopStateTypes, initialValues);

        // The before region: the exit test.
        {
            Block *beforeBlock = rewriter.createBlock(
                &whileOp.getBefore(), {}, loopStateTypes,
                SmallVector<Location>(loopStateTypes.size(), loc));

            rewriter.setInsertionPointToStart(beforeBlock);

            IRMapping condMapping;
            for (size_t i = 0; i < bodyEntry.getArguments().size(); ++i) {
                condMapping.map(bodyEntry.getArgument(i), beforeBlock->getArgument(i));
            }

            // A scrutinee that is not one of the joinpoint's arguments is used as it is.
            Value scrutinee = topCase.getScrutinee();
            Value mappedScrutinee = condMapping.lookupOrDefault(scrutinee);

            auto tag = GetTagOp::create(rewriter, loc, rewriter.getI32Type(), mappedScrutinee);

            auto exitTagConst = arith::ConstantOp::create(rewriter,
                loc, rewriter.getI32IntegerAttr(exitTag));
            auto continueLoop = arith::CmpIOp::create(rewriter,
                loc, arith::CmpIPredicate::ne, tag, exitTagConst);

            SmallVector<Value> condArgs;
            for (auto arg : beforeBlock->getArguments())
                condArgs.push_back(arg);

            scf::ConditionOp::create(rewriter, loc, continueLoop, condArgs);
        }

        // The after region: the loop alternative.
        {
            Block *afterBlock = rewriter.createBlock(
                &whileOp.getAfter(), {}, loopStateTypes,
                SmallVector<Location>(loopStateTypes.size(), loc));

            rewriter.setInsertionPointToStart(afterBlock);

            IRMapping bodyMapping;
            for (size_t i = 0; i < bodyEntry.getArguments().size(); ++i) {
                bodyMapping.map(bodyEntry.getArgument(i), afterBlock->getArgument(i));
            }

            Region &loopAlt = topCase.getAlternatives()[loopIdx];
            Block &loopBlock = loopAlt.front();

            for (Operation &bodyOp : loopBlock.without_terminator()) {
                rewriter.clone(bodyOp, bodyMapping);
            }

            auto loopJump = cast<JumpOp>(loopBlock.getTerminator());
            SmallVector<Value> yieldValues;
            for (Value arg : loopJump.getArgs()) {
                yieldValues.push_back(bodyMapping.lookupOrDefault(arg));
            }

            scf::YieldOp::create(rewriter, loc, yieldValues);
        }

        rewriter.setInsertionPointAfter(whileOp);

        IRMapping exitMapping;
        for (size_t i = 0; i < bodyEntry.getArguments().size(); ++i) {
            exitMapping.map(bodyEntry.getArgument(i), whileOp.getResult(i));
        }

        Region &exitAlt = topCase.getAlternatives()[exitIdx];
        Block &exitBlock = exitAlt.front();

        for (Operation &exitOp : exitBlock.without_terminator()) {
            rewriter.clone(exitOp, exitMapping);
        }

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Pass Definition
//===----------------------------------------------------------------------===//

/// The module pass that `createEcoControlFlowToSCFPass` returns.
struct EcoControlFlowToSCFPass
    : public PassWrapper<EcoControlFlowToSCFPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoControlFlowToSCFPass)

    StringRef getArgument() const override { return "eco-cf-to-scf"; }

    StringRef getDescription() const override {
        return "Lower eligible Eco control flow ops to SCF dialect";
    }

    /// Lowers the eligible case and joinpoint ops of the module.
    ///
    /// The greedy driver is run on each top-level op that has a non-empty region and is isolated from above, such as a
    /// function with a body. The ops are divided into chunks of consecutive ops, at most eight for each thread of the
    /// context, and the chunks run in parallel if the context is multithreaded. Each chunk has its own patterns and
    /// `StringCaseMemo`. If a top-level op that is not isolated from above holds an `eco.case` or `eco.joinpoint`, the
    /// driver is instead run once, on the whole module.
    ///
    /// Apart from having the `StringCaseMemo` as its listener, the driver has MLIR's default settings except that
    /// folding is off, so it also removes dead ops, merges equal constants and simplifies regions, in functions without
    /// a case too. Its result is ignored, and the pass never fails.
    ///
    /// When `valueEqStrCaseEnabled` is false and the module has a string case, `Elm_Kernel_Utils_equal` is declared at
    /// the start of the module first, if it is not there, even if no pattern then uses it. No op may be added to the
    /// module while the chunks run.
    void runOnOperation() override {
        ModuleOp module = getOperation();
        auto *ctx = module.getContext();

        if (!valueEqStrCaseEnabled() &&
            !module.lookupSymbol("Elm_Kernel_Utils_equal")) {
            std::optional<Location> firstLoc;
            module.walk([&](CaseOp op) {
                if (isStringCase(op)) {
                    firstLoc = op.getLoc();
                    return WalkResult::interrupt();
                }
                return WalkResult::advance();
            });
            if (firstLoc) {
                OpBuilder b = OpBuilder::atBlockBegin(module.getBody());
                auto ecoValueTy = eco::ValueType::get(ctx);
                auto funcTy =
                    b.getFunctionType({ecoValueTy, ecoValueTy}, {ecoValueTy});
                auto funcOp = func::FuncOp::create(b,
                    *firstLoc, "Elm_Kernel_Utils_equal", funcTy);
                funcOp.setPrivate();
            }
        }

        // The greedy driver needs a root that is isolated from above.
        SmallVector<Operation *> tops;
        bool needModuleFallback = false;
        for (Operation &op : *module.getBody()) {
            if (op.getNumRegions() == 0 ||
                llvm::none_of(op.getRegions(),
                              [](Region &r) { return !r.empty(); }))
                continue;
            if (op.hasTrait<OpTrait::IsIsolatedFromAbove>()) {
                tops.push_back(&op);
                continue;
            }
            op.walk([&](Operation *inner) {
                if (isa<CaseOp, JoinpointOp>(inner)) {
                    needModuleFallback = true;
                    return WalkResult::interrupt();
                }
                return WalkResult::advance();
            });
        }
        if (needModuleFallback)
            tops.assign(1, module.getOperation());
        if (tops.empty())
            return;

        const size_t nChunks = std::max<size_t>(
            1, std::min<size_t>(tops.size(), 8 * ctx->getNumThreads()));
        auto runChunk = [&](size_t c) {
            size_t lo = tops.size() * c / nChunks;
            size_t hi = tops.size() * (c + 1) / nChunks;

            // No two of these patterns accept the same op, so the benefits do not decide which one rewrites it.
            StringCaseMemo stringCaseMemo;
            RewritePatternSet patterns(ctx);
            patterns.add<JoinpointToScfWhilePattern>(ctx, /*benefit=*/10);
            patterns.add<CaseStringToScfIfChainPattern>(ctx, /*benefit=*/6);
            patterns.add<CaseToScfIfPattern>(ctx, &stringCaseMemo, /*benefit=*/5);
            patterns.add<CaseToScfIndexSwitchPattern>(ctx, &stringCaseMemo,
                                                      /*benefit=*/5);
            patterns.add<CaseToScfIfChainPattern>(ctx, &stringCaseMemo,
                                                  /*benefit=*/4);
            FrozenRewritePatternSet frozen(std::move(patterns));

            GreedyRewriteConfig config;
            config.enableFolding(false);
            config.setListener(&stringCaseMemo);
            for (size_t i = lo; i < hi; ++i) {
                (void)applyPatternsGreedily(tops[i], frozen, config);
            }
        };
        if (ctx->isMultithreadingEnabled()) {
            parallelFor(ctx, 0, nChunks, runChunk);
        } else {
            for (size_t c = 0; c < nChunks; ++c)
                runChunk(c);
        }
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoControlFlowToSCFPass() {
    return std::make_unique<EcoControlFlowToSCFPass>();
}
