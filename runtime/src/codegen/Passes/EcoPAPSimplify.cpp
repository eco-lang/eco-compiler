//===- EcoPAPSimplify.cpp - PAP optimization pass -------------------------===//
//
// A closure that is built only to be applied straight away usually costs a heap allocation for nothing. This pass
// removes such closures from the `eco` dialect before it is lowered.
//
// `eco.papCreate` makes a closure from the function it names, the `arity` of that function, and the values the closure
// captures. A `func.func` takes the captures first and then the remaining parameters, which is what lets an
// application of the closure be written as an ordinary call. An `llvm.func` may take all its arguments in one array
// instead. The two patterns that make calls skip a function that `usesArgsArrayConvention` accepts.
//
// `eco.papExtend` applies a closure to further arguments, its newargs. It has two modes:
// - In typed mode it carries `remaining_arity`, the number of arguments the closure still needs. With exactly that many
//   newargs it is saturated: it calls the function. With fewer it only builds a new closure.
// - In generic mode it has no `remaining_arity`. Whether it calls the function is decided at run time from the closure,
//   so this pass must assume that it may.
//
// Five rewrite patterns use these facts:
// - `SaturatedPapToCallPattern` turns a create and the saturated extend that is its only use into a call.
// - `MultiUsePapElisionPattern` does the same for a create with several uses.
// - `FusePapExtendChainPattern` merges an extend of an extend into one extend.
// - `FuseCreateIntoExtendPattern` merges an unsaturated extend of a create into one create.
// - `DeadPapExtendPattern` erases an unused, unsaturated extend.
// Only `FusePapExtendChainPattern` rewrites generic extends.
//
// `eco.papCreate` is `Pure`, so the rewrite driver removes a create left without uses. `eco.papExtend` is not, because
// it may call code, so the patterns must erase the extends they leave unused.
//
// No pattern moves the captures of a create that has `self_capture_indices`. Such a closure captures itself: the
// operand in each listed position is a placeholder, and the closure's own reference takes its place when the closure is
// made. Anywhere else the placeholder would be passed on as a value.
//
// The two fusion patterns build a closure op that combines the values of both originals, so it could exceed a limit
// that each of them kept. They compute its `slot_kinds`, the numbers that say whether each value is an Int, a Float, a
// Char or boxed, from the operand types. They keep it within the closure size limits that `PapCreateOp::verify` and
// `PapExtendOp::verify` check, because the verifier does not always run after this pass.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

using namespace mlir;
using namespace eco;

namespace {

/// The largest arity a closure may have. It must equal `Elm::CLOSURE_MAX_ARITY`.
///
/// It bounds the newargs of a fused extend. A closure must have a parameter left to fill, so a fused create may have at
/// most one capture fewer.
constexpr size_t kClosureMaxArity = 2047;

/// Returns the `slot_kinds` entry for each of `vals`, from its type: 1 for `i64` (Int), 2 for `f64` (Float), 3 for
/// `i32` (Char), and 0 (boxed) for any other type.
static SmallVector<int8_t> slotKindsOf(ValueRange vals) {
    SmallVector<int8_t> kinds;
    kinds.reserve(vals.size());
    for (Value v : vals) {
        Type ty = v.getType();
        kinds.push_back(ty.isInteger(64) ? 1 : ty.isF64() ? 2 : eco::isEcoCharType(ty) ? 3 : 0);
    }
    return kinds;
}

/// Returns whether `funcOp` is an `llvm.func` with exactly one parameter, a pointer, that returns `i64` or a pointer.
///
/// The patterns that make direct calls take this shape to mean that the function receives all its arguments in one
/// array, so that it cannot be called with separate operands. A `func.func` never matches.
static bool usesArgsArrayConvention(Operation *funcOp) {
    if (auto llvmFunc = dyn_cast<LLVM::LLVMFuncOp>(funcOp)) {
        auto funcType = llvmFunc.getFunctionType();
        if (funcType.getNumParams() != 1)
            return false;
        if (!isa<LLVM::LLVMPointerType>(funcType.getParamType(0)))
            return false;
        auto retType = funcType.getReturnType();
        if (auto intTy = dyn_cast<IntegerType>(retType))
            return intTy.getWidth() == 64;
        return isa<LLVM::LLVMPointerType>(retType);
    }
    return false;
}

/// A rewrite of a create and the saturated typed extend that is its only use into a direct call.
///
///   %c = eco.papCreate @f(%captured...)
///   %r = eco.papExtend %c(%newargs...) { remaining_arity = K }   // K == |newargs|
/// becomes
///   %r = eco.call @f(%captured..., %newargs...)
///
/// The call has the extend's result type, which must be the function's. The pattern does not check that it is.
///
/// The pattern does not match a create with `self_capture_indices`, a function that `symTable` does not hold, or one
/// that `usesArgsArrayConvention` accepts.
struct SaturatedPapToCallPattern : public OpRewritePattern<PapExtendOp> {
    const mlir::SymbolTable &symTable; ///< The module's symbols. The table must outlive the pattern.
    /// Creates the pattern, which keeps a reference to `symTable`.
    SaturatedPapToCallPattern(MLIRContext *ctx, const mlir::SymbolTable &symTable)
        : OpRewritePattern(ctx), symTable(symTable) {}

    LogicalResult matchAndRewrite(PapExtendOp extendOp,
                                  PatternRewriter &rewriter) const override {
        auto remainingArityAttr = extendOp.getRemainingArityAttr();
        if (!remainingArityAttr)
            return failure();

        auto newargs = extendOp.getNewargs();

        int64_t remainingArity = remainingArityAttr.getInt();
        if (static_cast<int64_t>(newargs.size()) != remainingArity)
            return failure();

        auto createOp = extendOp.getClosure().getDefiningOp<PapCreateOp>();
        if (!createOp)
            return failure();

        if (!extendOp.getClosure().hasOneUse())
            return failure();

        if (createOp->hasAttr("self_capture_indices"))
            return failure();

        FlatSymbolRefAttr calleeAttr = createOp.getFunctionAttr();

        auto targetFunc = symTable.lookup(calleeAttr.getValue());
        if (!targetFunc)
            return failure();

        if (usesArgsArrayConvention(targetFunc))
            return failure();

        SmallVector<Value> allOperands;
        allOperands.append(createOp.getCaptured().begin(),
                          createOp.getCaptured().end());
        allOperands.append(newargs.begin(), newargs.end());

        Type resultType = extendOp.getResult().getType();

        auto callOp = CallOp::create(rewriter,
            extendOp.getLoc(),
            TypeRange{resultType},
            allOperands,
            calleeAttr,
            nullptr,   // musttail
            nullptr);  // remaining_arity

        rewriter.replaceOp(extendOp, callOp.getResults());
        return success();
    }
};

/// A rewrite of a create with several uses, each of them as the closure of a saturated typed extend, into one direct
/// call per use.
///
/// Each extend becomes the call that `SaturatedPapToCallPattern` would make of it, and the create is erased. If there
/// is any other use, such as the closure being captured or passed as an argument, nothing is rewritten, because that
/// use needs the closure. As there, a create with `self_capture_indices`, a function that `symTable` does not hold, and
/// one that `usesArgsArrayConvention` accepts are left alone.
struct MultiUsePapElisionPattern : public OpRewritePattern<PapCreateOp> {
    const mlir::SymbolTable &symTable; ///< The module's symbols. The table must outlive the pattern.
    /// Creates the pattern, which keeps a reference to `symTable`.
    MultiUsePapElisionPattern(MLIRContext *ctx, const mlir::SymbolTable &symTable)
        : OpRewritePattern(ctx), symTable(symTable) {}

    LogicalResult matchAndRewrite(PapCreateOp createOp,
                                  PatternRewriter &rewriter) const override {
        Value pap = createOp.getResult();

        if (pap.use_empty() || pap.hasOneUse())
            return failure();

        if (createOp->hasAttr("self_capture_indices"))
            return failure();

        FlatSymbolRefAttr calleeAttr = createOp.getFunctionAttr();

        auto targetFunc = symTable.lookup(calleeAttr.getValue());
        if (!targetFunc)
            return failure();
        if (usesArgsArrayConvention(targetFunc))
            return failure();

        // Every use is checked before anything is rewritten. No extend is added twice: a second use by the same op
        // would be one of its newargs, and that fails the operand number test.
        SmallVector<PapExtendOp> extends;
        for (OpOperand &use : pap.getUses()) {
            auto ext = dyn_cast<PapExtendOp>(use.getOwner());
            if (!ext)
                return failure();
            if (use.getOperandNumber() != 0)
                return failure();  // Passed as an argument.
            auto remainingArityAttr = ext.getRemainingArityAttr();
            if (!remainingArityAttr)
                return failure();
            if (static_cast<int64_t>(ext.getNewargs().size()) != remainingArityAttr.getInt())
                return failure();
            extends.push_back(ext);
        }

        for (PapExtendOp ext : extends) {
            auto newargs = ext.getNewargs();

            SmallVector<Value> allOperands;
            allOperands.append(createOp.getCaptured().begin(),
                               createOp.getCaptured().end());
            allOperands.append(newargs.begin(), newargs.end());

            Type resultType = ext.getResult().getType();

            rewriter.setInsertionPoint(ext);
            auto callOp = CallOp::create(rewriter,
                ext.getLoc(),
                TypeRange{resultType},
                allOperands,
                calleeAttr,
                nullptr,   // musttail
                nullptr);  // remaining_arity
            rewriter.replaceOp(ext, callOp.getResults());
        }

        rewriter.eraseOp(createOp);
        return success();
    }
};

/// A rewrite of two extends, the second applying the closure that the first returns and being its only use, into one
/// extend with both sets of newargs.
///
///   %c1 = eco.papExtend %c0(%a...)
///   %c2 = eco.papExtend %c1(%b...)
/// becomes
///   %c2 = eco.papExtend %c0(%a..., %b...)
///
/// When both extends are typed, so is the fused one. It has the `remaining_arity`, `_fast_evaluator` and `_call_kind`
/// of the first.
///
/// When either is generic, the fused extend is generic. It has the `_result_kind` of the second and the `_call_kind`
/// `segmentation_unknown`. A generic application with more arguments than the closure needs calls the function with
/// those it needs and applies the result to the rest.
///
/// A generic first extend may call the function. Fusion moves that call to where the second extend stood, and the
/// pattern does not check what lies between the two. The call can therefore move past other ops, calls included. If the
/// second extend is in a branch or a loop body that the first is outside, the call may not be made, or may be repeated.
///
/// The fused extend also takes `_gencall_reason`, the number under which the statistics that `ECO_GENCALL_COUNTERS`
/// turns on count a generic extend: that of the second extend, else that of the first, else 10 if it is generic. Apart
/// from `_stage_hint`, described next, no other attribute is kept.
///
/// `_stage_hint = h` on an extend says that its closure is expected to take h arguments in its first stage. Native
/// code has a fast path for a generic extend whose newargs are exactly those the closure still needs. If the first
/// extend has a hint and the fused one would have more than h newargs, it could not take that path if the hint is
/// right, where the first extend might, so the two are not fused. A generic fused extend keeps the hint, so that a
/// further fusion respects it too.
///
/// The pattern does not match if the first extend is typed and has at least `remaining_arity` newargs, or if the two
/// have more than `kClosureMaxArity` newargs in all.
struct FusePapExtendChainPattern : public OpRewritePattern<PapExtendOp> {
    using OpRewritePattern::OpRewritePattern;

    LogicalResult matchAndRewrite(PapExtendOp extendOp,
                                  PatternRewriter &rewriter) const override {
        auto prevExtend = extendOp.getClosure().getDefiningOp<PapExtendOp>();
        if (!prevExtend)
            return failure();

        if (!extendOp.getClosure().hasOneUse())
            return failure();

        auto prevNewargs = prevExtend.getNewargs();
        auto curNewargs = extendOp.getNewargs();

        auto stageHint = prevExtend->getAttrOfType<IntegerAttr>("_stage_hint");
        if (stageHint && static_cast<int64_t>(prevNewargs.size() + curNewargs.size()) > stageHint.getInt())
            return failure();

        auto prevRemainingAttr = prevExtend.getRemainingArityAttr();
        auto curRemainingAttr = extendOp.getRemainingArityAttr();
        bool bothTyped = static_cast<bool>(prevRemainingAttr) && static_cast<bool>(curRemainingAttr);

        // A typed first extend that is saturated calls the function, so it is not fused. A generic one may call it too,
        // but that is not known here, and it is fused all the same.
        if (prevRemainingAttr) {
            int64_t prevRemaining = prevRemainingAttr.getInt();
            if (static_cast<int64_t>(prevNewargs.size()) >= prevRemaining)
                return failure();
        }

        SmallVector<Value> fusedNewargs;
        fusedNewargs.append(prevNewargs.begin(), prevNewargs.end());
        fusedNewargs.append(curNewargs.begin(), curNewargs.end());

        if (fusedNewargs.size() > kClosureMaxArity)
            return failure();

        SmallVector<int8_t> fusedKinds = slotKindsOf(fusedNewargs);

        Type resultType = extendOp.getResult().getType();

        auto fusedOp = PapExtendOp::create(rewriter,
            extendOp.getLoc(),
            resultType,
            prevExtend.getClosure(),
            fusedNewargs,
            bothTyped ? prevRemainingAttr : IntegerAttr(),
            rewriter.getDenseI8ArrayAttr(fusedKinds),
            bothTyped ? prevExtend.get_fastEvaluatorAttr() : FlatSymbolRefAttr(),
            bothTyped ? prevExtend.get_callKindAttr()
                      : rewriter.getStringAttr("segmentation_unknown"));

        if (!bothTyped) {
            if (auto resultKindAttr = extendOp->getAttr("_result_kind")) {
                fusedOp->setAttr("_result_kind", resultKindAttr);
            }
        }
        if (auto reasonAttr = extendOp->getAttr("_gencall_reason"))
            fusedOp->setAttr("_gencall_reason", reasonAttr);
        else if (auto prevReason = prevExtend->getAttr("_gencall_reason"))
            fusedOp->setAttr("_gencall_reason", prevReason);
        else if (!bothTyped)
            fusedOp->setAttr("_gencall_reason", rewriter.getI64IntegerAttr(10));
        if (stageHint && !bothTyped)
            fusedOp->setAttr("_stage_hint", stageHint);

        rewriter.replaceOp(extendOp, fusedOp.getResult());
        // The first extend is now unused. `DeadPapExtendPattern` would not erase a generic one, and a call that it
        // makes could then be made twice. While it stays, either kind also counts as a second use of a create that it
        // extends, which stops the patterns that need a single use.
        rewriter.eraseOp(prevExtend);
        return success();
    }
};

/// A rewrite of a create and the unsaturated typed extend that is its only use into one create that captures the
/// newargs too.
///
///   %c = eco.papCreate @f(%caps...) { arity = A, num_captured = C }
///   %r = eco.papExtend %c(%args...) { remaining_arity = R }   // 0 < |args| < R
/// becomes
///   %r = eco.papCreate @f(%caps..., %args...) { arity = A, num_captured = C + |args| }
///
/// The result is the same closure, because an unsaturated extend adds its newargs to the closure's captures. The new
/// create stands where the extend stood. It keeps the attributes of the old one except `num_captured` and `slot_kinds`.
///
/// The pattern does not match a create with `self_capture_indices`, an extend whose result is not `!eco.value`, or a
/// pair whose captures would reach `arity` or exceed `kClosureMaxArity - 1`.
struct FuseCreateIntoExtendPattern : public OpRewritePattern<PapExtendOp> {
    using OpRewritePattern::OpRewritePattern;

    LogicalResult matchAndRewrite(PapExtendOp extendOp,
                                  PatternRewriter &rewriter) const override {
        auto remainingArityAttr = extendOp.getRemainingArityAttr();
        if (!remainingArityAttr)
            return failure();

        auto newargs = extendOp.getNewargs();

        if (newargs.empty())
            return failure();

        int64_t remaining = remainingArityAttr.getInt();
        if (static_cast<int64_t>(newargs.size()) >= remaining)
            return failure();

        auto createOp = extendOp.getClosure().getDefiningOp<PapCreateOp>();
        if (!createOp)
            return failure();
        if (!extendOp.getClosure().hasOneUse())
            return failure();
        if (createOp->hasAttr("self_capture_indices"))
            return failure();

        if (!isa<eco::ValueType>(extendOp.getResult().getType()))
            return failure();

        auto caps = createOp.getCaptured();

        int64_t fusedCaptured =
            static_cast<int64_t>(caps.size()) + static_cast<int64_t>(newargs.size());
        if (fusedCaptured >= static_cast<int64_t>(createOp.getArity()) ||
            fusedCaptured > static_cast<int64_t>(kClosureMaxArity) - 1)
            return failure();

        SmallVector<Value> allOperands;
        allOperands.append(caps.begin(), caps.end());
        allOperands.append(newargs.begin(), newargs.end());
        SmallVector<int8_t> fusedKinds = slotKindsOf(allOperands);

        rewriter.setInsertionPoint(extendOp);
        Operation *cloned = rewriter.clone(*createOp.getOperation());
        cloned->setOperands(allOperands);
        cloned->setAttr("num_captured", rewriter.getI64IntegerAttr(fusedCaptured));
        cloned->setAttr("slot_kinds", rewriter.getDenseI8ArrayAttr(fusedKinds));

        rewriter.replaceOp(extendOp, cloned->getResult(0));
        rewriter.eraseOp(createOp);
        return success();
    }
};

/// A rewrite that erases an unsaturated typed extend whose result is unused.
///
/// Such an extend does nothing but build a closure. Any other extend is kept, because it may call code.
struct DeadPapExtendPattern : public OpRewritePattern<PapExtendOp> {
    using OpRewritePattern::OpRewritePattern;

    LogicalResult matchAndRewrite(PapExtendOp extendOp,
                                  PatternRewriter &rewriter) const override {
        if (!extendOp.getResult().use_empty())
            return failure();

        auto remainingArityAttr = extendOp.getRemainingArityAttr();
        if (!remainingArityAttr)
            return failure();

        if (static_cast<int64_t>(extendOp.getNewargs().size()) >=
            remainingArityAttr.getInt())
            return failure();

        rewriter.eraseOp(extendOp);
        return success();
    }
};

/// The pass `eco-pap-simplify`, which applies the five patterns to a module with MLIR's greedy rewrite driver. It fails
/// if the driver reports that it did not converge.
struct EcoPAPSimplifyPass
    : public PassWrapper<EcoPAPSimplifyPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoPAPSimplifyPass)

    StringRef getArgument() const override { return "eco-pap-simplify"; }

    StringRef getDescription() const override {
        return "Optimize PAP patterns: saturated->call, chain fusion";
    }

    void runOnOperation() override {
        ModuleOp module = getOperation();
        MLIRContext *ctx = &getContext();

        // Shared by two patterns. It stays correct during the rewrite because no pattern adds or removes a symbol.
        mlir::SymbolTable symTable(module);

        RewritePatternSet patterns(ctx);
        patterns.add<SaturatedPapToCallPattern>(ctx, symTable);
        patterns.add<FusePapExtendChainPattern>(ctx);
        patterns.add<FuseCreateIntoExtendPattern>(ctx);
        patterns.add<MultiUsePapElisionPattern>(ctx, symTable);
        patterns.add<DeadPapExtendPattern>(ctx);
        FrozenRewritePatternSet frozen(std::move(patterns));

        // Every pattern matches a papExtend or a papCreate, so the driver starts from those alone, not from the whole
        // module. It may also visit the ops a rewrite creates, and those that use the results or supply the operands of
        // a rewritten op.
        SmallVector<Operation *> seeds;
        module.walk([&](PapExtendOp op) { seeds.push_back(op); });
        module.walk([&](PapCreateOp op) { seeds.push_back(op); });
        if (seeds.empty())
            return;

        if (failed(applyOpPatternsGreedily(seeds, frozen)))
            signalPassFailure();
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoPAPSimplifyPass() {
    return std::make_unique<EcoPAPSimplifyPass>();
}
