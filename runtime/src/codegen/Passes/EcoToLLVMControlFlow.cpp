//===- EcoToLLVMControlFlow.cpp - Control flow lowering patterns ----------===//
//
// The eco dialect expresses branching as structured operations with regions, and LLVM has only basic blocks and
// branches. This file holds the conversion patterns that flatten eco's control flow into `cf` blocks, those for the
// operations that read, test or change the tag or word of a boxed value, and the step that creates the globals a
// string case reads.
//
// The control-flow operations are these. `eco.case` picks one of its alternatives, each a region with a tag, and
// `eco.yield` ends an alternative with the case's results. `eco.joinpoint` is a local label with a numeric id and two
// regions: the continuation runs when control reaches the operation, and the body runs when an `eco.jump` names the
// id. `eco.return` ends a function, or leaves a joinpoint for the operations after it.
//
// The other operations are `eco.get_tag`, which reads a value's constructor tag, `eco.is_constant` and `eco.is_word`,
// which test for embedded constants, and `eco.word_tag`, `eco.tag_word` and `eco.untag`, which read, set and clear a
// constructor index kept in a value's word. A boxed value's word either refers to a heap object or is an embedded
// constant, and bit 2 tells the two apart (`allocator/Heap.hpp` owns the encoding).
//
// `EcoControlFlowToSCF` turns many cases into `scf` operations before this file's patterns run. Most of the file lowers
// the `eco.case`s that are left, in one of four ways, chosen by the `case_kind` attribute and the scrutinee's type:
//
// - An `int` or `chr` case switches on the number.
// - A `str` case is a chain of equality tests against the patterns, in order.
// - Any other case on an `i1` scrutinee switches on the Bool as 0 or 1.
// - Any other case switches on a constructor tag. For a heap object that is the 16-bit number at
//   `layout::CustomCtorOffset`, read without looking at what kind of object it is, so it is a constructor's index only
//   in a Custom, the heap object that holds a custom type's constructor and its fields. (`eco.get_tag` does look, and
//   gives 1 for a list cell.) For an embedded constant it is computed from the word: a null-cons word, which stands for
//   a constructor without fields, gives its constructor index, True and False give 1 and 0, and Empty gives
//   `value_enc::ConstantTag`.
//
// All four take the last alternative, whose own tag is ignored, when no earlier one matches. Each alternative becomes
// a block. The operations after the case move to a merge block, which takes the case's results as block arguments, and
// each `eco.yield` becomes a branch to it.
//
// A case inside an `scf.if`, `scf.index_switch` or `scf.while` cannot be lowered here. The conversion target treats
// the case itself as legal, and the conversion then fails on its `eco.yield`.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include <atomic>
#include <cstdint>

#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/IRMapping.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

/// Returns whether every byte of the string-case pattern `s` is below 0x80. Such a pattern's global holds bytes; any
/// other's holds UTF-16 code units.
static bool isAsciiCasePattern(llvm::StringRef s);

namespace {

/// Returns whether a string case compares with a call to `__eco_value_eq`, a marker that the LLVM-IR backend later
/// replaces with other code, rather than with a call to the `Elm_Kernel_Utils_equal` kernel function. That is so unless
/// the environment variable `ECO_VALUE_EQ_STRCASE` is exactly `0`. The variable is read once per process.
///
/// EcoControlFlowToSCF.cpp holds an identical copy for the string cases it lowers. The two must change together, or
/// string cases will compare in different ways depending on which file lowers them.
static bool valueEqStrCaseEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_VALUE_EQ_STRCASE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

//===----------------------------------------------------------------------===//
// eco.return -> func.return
//===----------------------------------------------------------------------===//

/// The pattern that turns `eco.return` into `func.return`.
///
/// An `eco.return` with more than one operand is taken to be in a function that returns its results through a slot the
/// caller provides: the enclosing `llvm.func`'s first argument, a pointer to a struct of the operands' types. Each
/// operand is stored into its field and the function returns nothing. It is an error if there is no enclosing
/// `llvm.func`.
struct ReturnOpLowering : public OpConversionPattern<ReturnOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ReturnOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        // The stores sit directly before the return, so no call (and so no
        // collection) can come between them: the slot is not a GC root and
        // must not hold a pointer across a collection.
        if (adaptor.getResults().size() > 1) {
            auto parent = op->getParentOfType<LLVM::LLVMFuncOp>();
            if (!parent)
                return op.emitError("multi-operand eco.return outside llvm.func");
            auto loc = op.getLoc();
            auto *ctx = rewriter.getContext();
            Value slot = parent.getArgument(0);
            SmallVector<Type> fieldTys(adaptor.getResults().getTypes().begin(),
                                       adaptor.getResults().getTypes().end());
            auto structTy = LLVM::LLVMStructType::getLiteral(ctx, fieldTys);
            auto ptrTy = LLVM::LLVMPointerType::get(ctx);
            for (auto [i, v] : llvm::enumerate(adaptor.getResults())) {
                Value gep = LLVM::GEPOp::create(rewriter,
                    loc, ptrTy, structTy, slot,
                    ArrayRef<LLVM::GEPArg>{0, static_cast<int32_t>(i)});
                LLVM::StoreOp::create(rewriter, loc, v, gep);
            }
            rewriter.replaceOpWithNewOp<func::ReturnOp>(op);
            return success();
        }
        rewriter.replaceOpWithNewOp<func::ReturnOp>(op, adaptor.getResults());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.get_tag -> Extract constructor tag from ADT value
//===----------------------------------------------------------------------===//

/// The pattern that turns `eco.get_tag` into a call that returns the value's constructor tag.
///
/// When `inlineDerefExtEnabled()` holds, the call is to the gc-leaf `__eco_get_tag_inline` marker, which the LLVM-IR
/// backend later replaces with inline code. Otherwise it is to the runtime's `eco_get_tag`, also gc-leaf.
struct GetTagOpLowering : public OpConversionPattern<GetTagOp> {
    /// The runtime function declarations. They must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    GetTagOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                     const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(GetTagOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value value = adaptor.getValue();

        if (!inlineDerefExtEnabled()) {
            auto getTagFunc = runtime.getOrCreateGetTag(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, getTagFunc, ValueRange{value});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        // A marker, not inline blocks: this op may be inside an scf region, which must stay a single block.
        auto markerFunc = runtime.getOrCreateGetTagInlineMarker(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, markerFunc, ValueRange{value});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The pattern that turns `eco.is_constant` into a test of bit 2 of the value's word, `(word & 4) != 0`. A heap pointer
/// has the bit clear and an embedded constant has it set.
struct IsConstantOpLowering : public OpConversionPattern<IsConstantOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IsConstantOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64Ty = rewriter.getI64Type();
        Value bits = valueToI64(rewriter, loc, adaptor.getValue());
        Value four = LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(4));
        Value zero = LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(0));
        Value masked = LLVM::AndOp::create(rewriter, loc, bits, four);
        Value isConst = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::ne, masked, zero);
        rewriter.replaceOp(op, isConst);
        return success();
    }
};

/// The pattern that turns `eco.word_tag` into `(ptrtoint v >> 43) & 1023`, the constructor index in bits 43 to 52 of
/// the value's word.
///
/// The integer made from the pointer is used only by the shift that follows it, in the same block. The collector does
/// not update such an integer, so it must not be live across a call.
struct WordTagOpLowering : public OpConversionPattern<WordTagOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(WordTagOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64Ty = rewriter.getI64Type();
        Value bits = valueToI64(rewriter, loc, adaptor.getValue());
        Value shift = LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(43));
        Value mask = LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(1023));
        Value idx = LLVM::AndOp::create(rewriter, loc, LLVM::LShrOp::create(rewriter, loc, bits, shift), mask);
        rewriter.replaceOp(op, idx);
        return success();
    }
};

/// The pattern that turns `eco.tag_word` into `getelementptr i8, ptr addrspace(1) v, i64 (index << 43)`, a pointer
/// derived from `v`. Index 0 gives `v` itself.
///
/// The index is added, not or-ed in, so bits 43 to 52 of `v` must be 0. Nothing here checks that.
struct TagWordOpLowering : public OpConversionPattern<TagWordOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(TagWordOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Value v = adaptor.getValue();
        if (op.getIndex() == 0) {
            rewriter.replaceOp(op, v);
            return success();
        }
        auto loc = op.getLoc();
        auto i64Ty = rewriter.getI64Type();
        Value off = LLVM::ConstantOp::create(rewriter, loc, i64Ty,
                                             rewriter.getI64IntegerAttr(op.getIndex() << 43));
        Value r = LLVM::GEPOp::create(rewriter, loc, v.getType(), rewriter.getI8Type(), v, ValueRange{off});
        rewriter.replaceOp(op, r);
        return success();
    }
};

/// The pattern that turns `eco.untag` into `llvm.ptrmask(v, ~(1023 << 43))`, which clears the constructor index in bits
/// 43 to 52 and keeps the result a pointer derived from `v`.
struct UntagOpLowering : public OpConversionPattern<UntagOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(UntagOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64Ty = rewriter.getI64Type();
        Value v = adaptor.getValue();
        Value mask = LLVM::ConstantOp::create(rewriter, loc, i64Ty,
                                              rewriter.getI64IntegerAttr(static_cast<int64_t>(~(0x3FFULL << 43))));
        Value r = LLVM::PtrMaskOp::create(rewriter, loc, v.getType(), v, mask);
        rewriter.replaceOp(op, r);
        return success();
    }
};

/// The pattern that turns `eco.is_word` into a comparison of the value's word with one embedded constant word,
/// `(index << 43) | 0b100 | constant`.
struct IsWordOpLowering : public OpConversionPattern<IsWordOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IsWordOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto i64Ty = rewriter.getI64Type();
        Value bits = valueToI64(rewriter, loc, adaptor.getValue());
        int64_t word = value_enc::encodeConstantWord(static_cast<uint64_t>(op.getConstant()),
                                                     static_cast<uint64_t>(op.getIndex()));
        Value expected = LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(word));
        Value isWord = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::eq, bits, expected);
        rewriter.replaceOp(op, isWord);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.case -> cf blocks
//===----------------------------------------------------------------------===//

/// The pattern that turns an `eco.case` into `cf` blocks, in the four ways the file comment describes. The `!eco.value`
/// scrutinee of a `ctor` case must be an embedded constant or refer to a Custom, and a word that refers to a Custom
/// must have no constructor index in bits 43 to 52.
struct CaseOpLowering : public OpConversionPattern<CaseOp> {
    /// The runtime function declarations and the record of string globals. They must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    CaseOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                   const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    /// Replaces the Int case (`isIntCase`) or Char case `op` with a `cf.switch` on the scrutinee's number, compared
    /// with the case's tags as 64 bits for Int and 32 bits for Char. The last alternative is the default.
    ///
    /// The verifier of `eco.case` accepts only an `i64` scrutinee for Int and an `i32` one for Char. Other scrutinees
    /// are handled all the same: the other integer width is truncated or zero-extended, and anything else is taken to
    /// be a boxed value, whose number is the word after the header. A boxed scrutinee must be a heap object, not an
    /// embedded constant.
    LogicalResult
    lowerIntegerOrCharCase(CaseOp op, OpAdaptor adaptor,
                           ConversionPatternRewriter &rewriter,
                           bool isIntCase) const {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto charTy = eco::getEcoCharType(ctx);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);
        auto i8Ty = IntegerType::get(ctx, 8);

        Block *currentBlock = op->getBlock();
        Region *parentRegion = currentBlock->getParent();
        Block *originalOpBlock = op->getBlock();

        Value scrutinee = adaptor.getScrutinee();
        Value unboxedValue;

        Type scrutineeType = scrutinee.getType();
        if (scrutineeType.isInteger(64)) {
            unboxedValue = scrutinee;
            if (!isIntCase) {
                unboxedValue = LLVM::TruncOp::create(rewriter, loc, charTy, unboxedValue);
            }
        } else if (eco::isEcoCharType(scrutineeType)) {
            unboxedValue = scrutinee;
            if (isIntCase) {
                unboxedValue = LLVM::ZExtOp::create(rewriter, loc, i64Ty, unboxedValue);
            }
        } else {
            // A boxed Int or Char is a heap object, never an embedded constant, so no constant test is needed. The
            // loaded word is a number, not a pointer, so it needs no slot-crossing barrier.
            if (inlineDerefExtEnabled()) {
                auto hptrTy = getHPtrLLVMType(*ctx);
                Value base = inlineResolvedBase(rewriter, loc, scrutinee, runtime);
                auto offset = LLVM::ConstantOp::create(rewriter, loc, i64Ty, layout::HeaderSize);
                auto valuePtr = LLVM::GEPOp::create(rewriter, loc, hptrTy, i8Ty, base, ValueRange{offset});
                unboxedValue = LLVM::LoadOp::create(rewriter, loc, i64Ty, valuePtr, layout::Alignment);
            } else {
                auto resolveFunc = runtime.getOrCreateResolveHPtr(rewriter);
                auto resolveCall = LLVM::CallOp::create(rewriter, loc, resolveFunc, ValueRange{scrutinee});
                Value ptr = resolveCall.getResult();
                auto offset = LLVM::ConstantOp::create(rewriter, loc, i64Ty, layout::HeaderSize);
                auto valuePtr = LLVM::GEPOp::create(rewriter, loc, ptrTy, i8Ty, ptr, ValueRange{offset});
                unboxedValue = LLVM::LoadOp::create(rewriter, loc, i64Ty, valuePtr);
            }

            // `ElmChar::value` is the low half of the loaded word; the high half is padding.
            if (!isIntCase) {
                unboxedValue = LLVM::TruncOp::create(rewriter, loc, charTy, unboxedValue);
            }
        }

        ArrayRef<int64_t> tags = op.getTags();
        auto alternatives = op.getAlternatives();

        Block *mergeBlock = rewriter.createBlock(parentRegion);
        mergeBlock->moveBefore(currentBlock->getNextNode());

        bool isValueProducing = op.getNumResults() > 0;
        SmallVector<Type> resultTypes;
        if (isValueProducing) {
            for (Type t : op.getResultTypes()) {
                Type converted = getTypeConverter()->convertType(t);
                resultTypes.push_back(converted);
                mergeBlock->addArgument(converted, loc);
            }
        }

        SmallVector<Block *> caseBlocks;
        for (size_t i = 0; i < alternatives.size(); ++i) {
            Block *caseBlock = rewriter.createBlock(parentRegion);
            caseBlock->moveBefore(mergeBlock);
            caseBlocks.push_back(caseBlock);
        }

        {
            auto opsToMove = llvm::make_early_inc_range(
                llvm::make_range(std::next(Block::iterator(op)), originalOpBlock->end()));
            for (Operation &opToMove : opsToMove) {
                opToMove.moveBefore(mergeBlock, mergeBlock->end());
            }
        }

        SmallVector<int64_t> caseValues;
        SmallVector<Block *> caseDests;
        for (size_t i = 0; i < alternatives.size() - 1; ++i) {
            caseValues.push_back(tags[i]);
            caseDests.push_back(caseBlocks[i]);
        }

        Block *defaultBlock = caseBlocks.back();

        rewriter.setInsertionPointToEnd(currentBlock);

        SmallVector<ValueRange> caseOperands(caseDests.size(), ValueRange{});

        unsigned bitWidth = isIntCase ? 64 : eco::kEcoCharBits;
        SmallVector<llvm::APInt> caseValuesAPInt;
        for (int64_t v : caseValues) {
            caseValuesAPInt.push_back(llvm::APInt(bitWidth, v));
        }

        cf::SwitchOp::create(rewriter,
            loc, unboxedValue, defaultBlock, ValueRange{},
            ArrayRef<llvm::APInt>(caseValuesAPInt),
            caseDests, caseOperands);

        Value originalScrutinee = op->getOperand(0);

        // A case is terminal when nothing follows it, or only an `eco.return`. In a terminal case without results the
        // alternatives keep their own `eco.return`s, which `ReturnOpLowering` converts. No verified module has such a
        // case.
        bool isTerminalCase = mergeBlock->empty();
        if (!isTerminalCase && mergeBlock->getOperations().size() == 1 &&
            isa<ReturnOp>(&mergeBlock->front())) {
            isTerminalCase = true;
        }

        for (size_t i = 0; i < alternatives.size(); ++i) {
            Region &altRegion = alternatives[i];
            Block *caseBlock = caseBlocks[i];

            if (altRegion.empty()) {
                rewriter.setInsertionPointToEnd(caseBlock);
                if (isTerminalCase) {
                    if (!mergeBlock->empty()) {
                        if (auto retOp = dyn_cast<ReturnOp>(&mergeBlock->front())) {
                            rewriter.clone(*retOp);
                        }
                    }
                } else {
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                }
                continue;
            }

            Block &entryBlock = altRegion.front();
            rewriter.inlineBlockBefore(&entryBlock, caseBlock, caseBlock->end());
        }

        for (Block *caseBlock : caseBlocks) {
            for (Operation &blockOp : *caseBlock) {
                blockOp.replaceUsesOfWith(originalScrutinee, scrutinee);
            }
        }

        if (!isTerminalCase || isValueProducing) {
            for (Block *caseBlock : caseBlocks) {
                if (caseBlock->empty())
                    continue;

                Operation *term = caseBlock->getTerminator();
                if (auto yieldOp = dyn_cast<YieldOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    SmallVector<Value> branchArgs;
                    for (Value v : yieldOp.getOperands()) {
                        Type converted = getTypeConverter()->convertType(v.getType());
                        if (converted != v.getType()) {
                            v = UnrealizedConversionCastOp::create(rewriter,
                                loc, converted, v).getResult(0);
                        }
                        branchArgs.push_back(v);
                    }
                    cf::BranchOp::create(rewriter, loc, mergeBlock, branchArgs);
                    rewriter.eraseOp(term);
                } else if (isa<ReturnOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                    rewriter.eraseOp(term);
                }
            }
        }

        if (isTerminalCase && !isValueProducing) {
            rewriter.eraseBlock(mergeBlock);
        }

        if (isValueProducing) {
            rewriter.replaceOp(op, mergeBlock->getArguments());
        } else {
            rewriter.eraseOp(op);
        }
        return success();
    }

    /// Replaces the String case `op` with a chain of equality tests: pattern i is compared with the scrutinee, and a
    /// match branches to alternative i. A scrutinee that matches no pattern takes the last alternative.
    ///
    /// The comparison is the `__eco_value_eq` marker or `Elm_Kernel_Utils_equal`, as `valueEqStrCaseEnabled` decides.
    /// The String for a non-empty pattern comes from a runtime call on the pattern's global, which it shares with
    /// literals of the same text (`stringGlobalName`). The empty pattern is the embedded Empty constant. It is an error
    /// if `op` has no `string_patterns`. `preMaterializeStringCases` must have created the globals, which is asserted.
    LogicalResult
    lowerStringCase(CaseOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        Block *currentBlock = op->getBlock();
        Region *parentRegion = currentBlock->getParent();
        Block *originalOpBlock = op->getBlock();

        Value scrutinee = adaptor.getScrutinee();
        auto alternatives = op.getAlternatives();

        auto stringPatternsAttr = op.getStringPatternsAttr();
        if (!stringPatternsAttr) {
            return op.emitOpError("string case missing string_patterns attribute");
        }

        Block *mergeBlock = rewriter.createBlock(parentRegion);
        mergeBlock->moveBefore(currentBlock->getNextNode());

        bool isValueProducing = op.getNumResults() > 0;
        SmallVector<Type> resultTypes;
        if (isValueProducing) {
            for (Type t : op.getResultTypes()) {
                Type converted = getTypeConverter()->convertType(t);
                resultTypes.push_back(converted);
                mergeBlock->addArgument(converted, loc);
            }
        }

        SmallVector<Block *> caseBlocks;
        for (size_t i = 0; i < alternatives.size(); ++i) {
            Block *caseBlock = rewriter.createBlock(parentRegion);
            caseBlock->moveBefore(mergeBlock);
            caseBlocks.push_back(caseBlock);
        }

        {
            auto opsToMove = llvm::make_early_inc_range(
                llvm::make_range(std::next(Block::iterator(op)), originalOpBlock->end()));
            for (Operation &opToMove : opsToMove) {
                opToMove.moveBefore(mergeBlock, mergeBlock->end());
            }
        }

        auto equalFunc = valueEqStrCaseEnabled()
                             ? runtime.getOrCreateValueEqMarker(rewriter)
                             : runtime.getOrCreateUtilsEqual(rewriter);

        rewriter.setInsertionPointToEnd(currentBlock);

        size_t numPatterns = stringPatternsAttr.size();

        for (size_t i = 0; i < numPatterns; ++i) {
            auto patternAttr = cast<StringAttr>(stringPatternsAttr[i]);
            StringRef pattern = patternAttr.getValue();

            Value patternValue;
            if (pattern.empty()) {
                // Made a `ptr addrspace(1)`, so that both operands of the comparison have the same type.
                int64_t emptyStringVal = value_enc::encodeConstant(value_enc::Empty);
                auto hptrTy = getHPtrLLVMType(*ctx);
                Value emptyI64 = LLVM::ConstantOp::create(rewriter, loc, i64Ty, emptyStringVal);
                patternValue = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, emptyI64);
            } else {
                // `runtime.stringGlobals` is only read here, because functions may be converted in parallel.
                std::string globalName = stringGlobalName(pattern);
                assert(runtime.stringGlobals.count(globalName) &&
                       "string-case global not pre-materialized");
                auto addrOf = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, globalName);

                if (isAsciiCasePattern(pattern)) {
                    auto allocFunc = runtime.getOrCreateAllocStringLiteralUtf8(rewriter);
                    auto lenVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                        static_cast<int32_t>(pattern.size()));
                    auto allocCall = LLVM::CallOp::create(rewriter, loc, allocFunc,
                        ValueRange{addrOf, lenVal});
                    patternValue = allocCall.getResult();
                } else {
                    std::vector<uint16_t> utf16 = utf8ToUtf16(pattern);
                    size_t length = utf16.size();
                    auto allocFunc = runtime.getOrCreateAllocStringLiteral(rewriter);
                    auto lengthVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                        static_cast<int32_t>(length));
                    auto allocCall = LLVM::CallOp::create(rewriter, loc, allocFunc,
                        ValueRange{addrOf, lengthVal});
                    patternValue = allocCall.getResult();
                }
            }

            // The marker returns an i1. `Elm_Kernel_Utils_equal` returns a boxed Bool, compared with the True word.
            auto cmpCall = LLVM::CallOp::create(rewriter, loc, equalFunc,
                ValueRange{scrutinee, patternValue});
            Value isEqual;
            if (valueEqStrCaseEnabled()) {
                isEqual = cmpCall.getResult();
            } else {
                Value boxedResult = cmpCall.getResult();
                auto hptrTy = getHPtrLLVMType(*ctx);
                Value trueI64 = LLVM::ConstantOp::create(rewriter,
                    loc, i64Ty, value_enc::encodeConstant(value_enc::True));
                Value trueConst =
                    LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, trueI64);
                isEqual = LLVM::ICmpOp::create(rewriter,
                    loc, LLVM::ICmpPredicate::eq, boxedResult, trueConst);
            }

            // `createBlock` moves the insertion point, so this block is remembered.
            Block *compareBlock = rewriter.getInsertionBlock();

            Block *elseBlock;
            if (i + 1 < numPatterns) {
                elseBlock = rewriter.createBlock(parentRegion);
                elseBlock->moveBefore(mergeBlock);
            } else {
                elseBlock = caseBlocks.back();
            }

            rewriter.setInsertionPointToEnd(compareBlock);
            cf::CondBranchOp::create(rewriter, loc, isEqual,
                caseBlocks[i], ValueRange{}, elseBlock, ValueRange{});

            if (i + 1 < numPatterns) {
                rewriter.setInsertionPointToEnd(elseBlock);
            }
        }

        if (numPatterns == 0) {
            cf::BranchOp::create(rewriter, loc, caseBlocks.back());
        }

        Value originalScrutinee = op->getOperand(0);

        // Terminal as in `lowerIntegerOrCharCase`.
        bool isTerminalCase = mergeBlock->empty();
        if (!isTerminalCase && mergeBlock->getOperations().size() == 1 &&
            isa<ReturnOp>(&mergeBlock->front())) {
            isTerminalCase = true;
        }

        for (size_t i = 0; i < alternatives.size(); ++i) {
            Region &altRegion = alternatives[i];
            Block *caseBlock = caseBlocks[i];

            if (altRegion.empty()) {
                rewriter.setInsertionPointToEnd(caseBlock);
                if (isTerminalCase) {
                    if (!mergeBlock->empty()) {
                        if (auto retOp = dyn_cast<ReturnOp>(&mergeBlock->front())) {
                            rewriter.clone(*retOp);
                        }
                    }
                } else {
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                }
                continue;
            }

            Block &entryBlock = altRegion.front();
            rewriter.inlineBlockBefore(&entryBlock, caseBlock, caseBlock->end());
        }

        for (Block *caseBlock : caseBlocks) {
            for (Operation &blockOp : *caseBlock) {
                blockOp.replaceUsesOfWith(originalScrutinee, scrutinee);
            }
        }

        if (!isTerminalCase || isValueProducing) {
            for (Block *caseBlock : caseBlocks) {
                if (caseBlock->empty())
                    continue;

                Operation *term = caseBlock->getTerminator();
                if (auto yieldOp = dyn_cast<YieldOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    SmallVector<Value> branchArgs;
                    for (Value v : yieldOp.getOperands()) {
                        Type converted = getTypeConverter()->convertType(v.getType());
                        if (converted != v.getType()) {
                            v = UnrealizedConversionCastOp::create(rewriter,
                                loc, converted, v).getResult(0);
                        }
                        branchArgs.push_back(v);
                    }
                    cf::BranchOp::create(rewriter, loc, mergeBlock, branchArgs);
                    rewriter.eraseOp(term);
                } else if (isa<ReturnOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                    rewriter.eraseOp(term);
                }
            }
        }

        if (isTerminalCase && !isValueProducing) {
            rewriter.eraseBlock(mergeBlock);
        }

        if (isValueProducing) {
            rewriter.replaceOp(op, mergeBlock->getArguments());
        } else {
            rewriter.eraseOp(op);
        }
        return success();
    }

    /// Sends Int, Char and String cases to their helpers, and lowers Bool and constructor cases itself.
    LogicalResult
    matchAndRewrite(CaseOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);
        auto i8Ty = IntegerType::get(ctx, 8);

        Block *currentBlock = op->getBlock();
        Region *parentRegion = currentBlock->getParent();

        Value scrutinee = adaptor.getScrutinee();

        auto scrutineeType = scrutinee.getType();
        bool isI1Scrutinee = scrutineeType.isInteger(1);

        auto caseKindAttr = op.getCaseKindAttr();
        bool isIntCase = caseKindAttr && caseKindAttr.getValue() == "int";
        bool isChrCase = caseKindAttr && caseKindAttr.getValue() == "chr";
        bool isStrCase = caseKindAttr && caseKindAttr.getValue() == "str";

        if (isIntCase || isChrCase) {
            return lowerIntegerOrCharCase(op, adaptor, rewriter, isIntCase);
        }

        if (isStrCase) {
            return lowerStringCase(op, adaptor, rewriter);
        }

        Value ctorTag;

        Value isConstant;
        Block *embConstBlock = nullptr;
        Block *embHeapBlock = nullptr;

        if (isI1Scrutinee) {
            ctorTag = LLVM::ZExtOp::create(rewriter, loc, i32Ty, scrutinee);
        } else {
            // The collector does not update the integer form of the scrutinee, so it is used only in this block. Every
            // shift and mask on it is done here, and the constant block uses only the masked results.
            Value scrutineeI64 = caseScrutineeToI64(rewriter, loc, scrutinee);

            auto ptrIndShift = LLVM::ConstantOp::create(rewriter, loc, i64Ty, value_enc::PtrIndBit);
            auto ptrIndShifted = LLVM::LShrOp::create(rewriter, loc, scrutineeI64, ptrIndShift);
            auto one64 = LLVM::ConstantOp::create(rewriter, loc, i64Ty, 1);
            auto ptrIndBit = LLVM::AndOp::create(rewriter, loc, ptrIndShifted, one64);
            auto maskF = LLVM::ConstantOp::create(rewriter, loc, i64Ty, value_enc::ConstFieldMask);
            auto constField = LLVM::AndOp::create(rewriter, loc, scrutineeI64, maskF);
            // The constructor index of a null-cons word.
            auto nullConsShiftC = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, value_enc::NullConsShift);
            auto nullConsShifted =
                LLVM::LShrOp::create(rewriter, loc, scrutineeI64, nullConsShiftC);
            auto nullConsMaxC = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, static_cast<int64_t>(value_enc::NullConsMax));
            auto nullConsIdx64 =
                LLVM::AndOp::create(rewriter, loc, nullConsShifted, nullConsMaxC);
            auto zero64 = LLVM::ConstantOp::create(rewriter, loc, i64Ty, 0);
            isConstant = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::ne,
                                                             ptrIndBit, zero64);

            embConstBlock = rewriter.createBlock(parentRegion);
            embHeapBlock = rewriter.createBlock(parentRegion);
            Block *tagMergeBlock = rewriter.createBlock(parentRegion);
            tagMergeBlock->addArgument(i32Ty, loc);

            // Embedded constant: the tag comes from the word alone. The scrutinee's Elm type is not known here.
            rewriter.setInsertionPointToStart(embConstBlock);
            auto trueConst = LLVM::ConstantOp::create(rewriter, loc, i64Ty, value_enc::True);
            auto falseConst = LLVM::ConstantOp::create(rewriter, loc, i64Ty, value_enc::False);
            auto isTrue = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::eq,
                                                        constField, trueConst);
            auto isFalse = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::eq,
                                                         constField, falseConst);
            auto isBool = LLVM::OrOp::create(rewriter, loc, isTrue, isFalse);
            auto boolTag64 = LLVM::ZExtOp::create(rewriter, loc, i64Ty, isTrue);
            auto constantTagC = LLVM::ConstantOp::create(rewriter, loc, i64Ty, value_enc::ConstantTag);
            auto nullConsConst = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, static_cast<int64_t>(value_enc::NullCons));
            auto isNullCons = LLVM::ICmpOp::create(rewriter,
                loc, LLVM::ICmpPredicate::eq, constField, nullConsConst);
            auto legacyTag64 = LLVM::SelectOp::create(rewriter, loc, isBool, boolTag64, constantTagC);
            auto constTag64 = LLVM::SelectOp::create(rewriter,
                loc, isNullCons, nullConsIdx64, legacyTag64);
            auto constTag = LLVM::TruncOp::create(rewriter, loc, i32Ty, constTag64);
            cf::BranchOp::create(rewriter, loc, tagMergeBlock, ValueRange{constTag});

            // Heap object: only heap pointers reach this block, as `inlineResolvedBase` requires.
            rewriter.setInsertionPointToStart(embHeapBlock);

            Value ptr;
            Type ctorGepTy;
            if (inlineDerefExtEnabled()) {
                ptr = inlineResolvedBase(rewriter, loc, scrutinee, runtime);
                ctorGepTy = getHPtrLLVMType(*ctx);
            } else {
                auto resolveFunc = runtime.getOrCreateResolveHPtr(rewriter);
                auto resolveCall = LLVM::CallOp::create(rewriter,
                    loc, resolveFunc, ValueRange{scrutinee});
                ptr = resolveCall.getResult();
                ctorGepTy = ptrTy;
            }

            auto offset8 = LLVM::ConstantOp::create(rewriter, loc, i64Ty, layout::CustomCtorOffset);
            auto ctorPtr = LLVM::GEPOp::create(rewriter, loc, ctorGepTy, i8Ty, ptr,
                                                        ValueRange{offset8});
            // The constructor index shares its word with the kinds of the fields, so a load wider than 16 bits would
            // mix them into the tag.
            auto ctorFieldTy = getU16StorageType(ctx);  // u16 ctor, not Char
            auto ctorU16 = LLVM::LoadOp::create(rewriter, loc, ctorFieldTy, ctorPtr);
            auto ctorFromHeap = LLVM::ZExtOp::create(rewriter, loc, i32Ty, ctorU16);
            cf::BranchOp::create(rewriter, loc, tagMergeBlock, ValueRange{ctorFromHeap});

            rewriter.setInsertionPointToStart(tagMergeBlock);
            ctorTag = tagMergeBlock->getArgument(0);
            currentBlock = tagMergeBlock;
        }

        Block *originalOpBlock = op->getBlock();

        Block *mergeBlock = rewriter.createBlock(parentRegion);
        mergeBlock->moveBefore(currentBlock->getNextNode());

        bool isValueProducing = op.getNumResults() > 0;
        SmallVector<Type> resultTypes;
        if (isValueProducing) {
            for (Type t : op.getResultTypes()) {
                Type converted = getTypeConverter()->convertType(t);
                resultTypes.push_back(converted);
                mergeBlock->addArgument(converted, loc);
            }
        }

        ArrayRef<int64_t> tags = op.getTags();
        auto alternatives = op.getAlternatives();

        SmallVector<int64_t> caseValues;
        SmallVector<Block *> caseBlocks;

        for (size_t i = 0; i < alternatives.size(); ++i) {
            Block *caseBlock = rewriter.createBlock(parentRegion);
            caseBlock->moveBefore(mergeBlock);
            caseValues.push_back(tags[i]);
            caseBlocks.push_back(caseBlock);
        }

        {
            auto opsToMove = llvm::make_early_inc_range(
                llvm::make_range(std::next(Block::iterator(op)), originalOpBlock->end()));
            for (Operation &opToMove : opsToMove) {
                opToMove.moveBefore(mergeBlock, mergeBlock->end());
            }
        }

        if (!isI1Scrutinee) {
            rewriter.setInsertionPointToEnd(originalOpBlock);
            cf::CondBranchOp::create(rewriter, loc, isConstant, embConstBlock, embHeapBlock);
        }

        rewriter.setInsertionPointToEnd(currentBlock);

        // The default is the last alternative, not the merge block, which may take arguments.
        Block *defaultBlock = caseBlocks.back();
        SmallVector<int32_t> switchCaseValues;
        SmallVector<Block *> switchCaseDests;
        for (size_t i = 0; i < caseBlocks.size() - 1; ++i) {
            switchCaseValues.push_back(static_cast<int32_t>(caseValues[i]));
            switchCaseDests.push_back(caseBlocks[i]);
        }

        SmallVector<ValueRange> caseOperands(switchCaseDests.size(), ValueRange{});

        cf::SwitchOp::create(rewriter,
            loc, ctorTag, defaultBlock, ValueRange{},
            ArrayRef<int32_t>(switchCaseValues),
            switchCaseDests, caseOperands);

        Value originalScrutinee = op->getOperand(0);

        // Terminal as in `lowerIntegerOrCharCase`.
        bool isTerminalCase = mergeBlock->empty();
        if (!isTerminalCase && mergeBlock->getOperations().size() == 1 &&
            isa<ReturnOp>(&mergeBlock->front())) {
            isTerminalCase = true;
        }

        for (size_t i = 0; i < alternatives.size(); ++i) {
            Region &altRegion = alternatives[i];
            Block *caseBlock = caseBlocks[i];

            if (altRegion.empty()) {
                rewriter.setInsertionPointToEnd(caseBlock);
                if (isTerminalCase) {
                    if (!mergeBlock->empty()) {
                        if (auto retOp = dyn_cast<ReturnOp>(&mergeBlock->front())) {
                            rewriter.clone(*retOp);
                        }
                    }
                } else {
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                }
                continue;
            }

            Block &entryBlock = altRegion.front();
            rewriter.inlineBlockBefore(&entryBlock, caseBlock, caseBlock->end());
        }

        // This loop and the next visit every block from the first alternative's up to the merge block, so they do not
        // depend on each alternative being one block.
        {
            bool inCaseRegion = false;
            for (Block &block : *parentRegion) {
                if (&block == caseBlocks.front())
                    inCaseRegion = true;
                if (&block == mergeBlock)
                    break;
                if (inCaseRegion) {
                    for (Operation &op : block) {
                        op.replaceUsesOfWith(originalScrutinee, scrutinee);
                    }
                }
            }
        }

        if (!isTerminalCase || isValueProducing) {
            bool inCaseRegion = false;
            for (Block &block : *parentRegion) {
                if (&block == caseBlocks.front())
                    inCaseRegion = true;
                if (&block == mergeBlock)
                    break;
                if (!inCaseRegion || block.empty())
                    continue;

                Operation *term = block.getTerminator();
                if (auto yieldOp = dyn_cast<YieldOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    SmallVector<Value> branchArgs;
                    for (Value v : yieldOp.getOperands()) {
                        Type converted = getTypeConverter()->convertType(v.getType());
                        if (converted != v.getType()) {
                            v = UnrealizedConversionCastOp::create(rewriter,
                                loc, converted, v).getResult(0);
                        }
                        branchArgs.push_back(v);
                    }
                    cf::BranchOp::create(rewriter, loc, mergeBlock, branchArgs);
                    rewriter.eraseOp(term);
                } else if (isa<ReturnOp>(term)) {
                    rewriter.setInsertionPoint(term);
                    cf::BranchOp::create(rewriter, loc, mergeBlock);
                    rewriter.eraseOp(term);
                }
            }
        }

        // An empty merge block still needs a terminator. No branch made here targets it: the switch's default is the
        // last alternative, and the alternatives of a terminal case without results do not branch to it.
        if (isTerminalCase && !isValueProducing && mergeBlock->empty()) {
            rewriter.setInsertionPointToEnd(mergeBlock);
            LLVM::UnreachableOp::create(rewriter, loc);
        }

        if (isValueProducing) {
            rewriter.replaceOp(op, mergeBlock->getArguments());
        } else {
            rewriter.eraseOp(op);
        }
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Joinpoint/Jump lowering with EcoCFContext
//===----------------------------------------------------------------------===//

/// Copies the operations of `sourceBlock` to the rewriter's insertion point, mapping values through `mapping`, which
/// gains the copies' results.
///
/// An `eco.return` becomes a branch to `exitBlock` and its operands are dropped. An `eco.jump` is copied for
/// `JumpOpLowering` to lower. An `eco.joinpoint` directly in the block is lowered at once by `lowerNestedJoinpoint`,
/// which records it in `cfCtx`. `targetBlock` and `isBodyRegion` are not used. `exitBlock` and `typeConverter` must not
/// be null.
static void lowerJoinpointRegion(
    Block &sourceBlock, Block *targetBlock, Block *exitBlock,
    IRMapping &mapping, ConversionPatternRewriter &rewriter,
    const TypeConverter *typeConverter, EcoCFContext &cfCtx, bool isBodyRegion);

/// Lowers `nestedJP`, met while copying an enclosing joinpoint's region, at the rewriter's insertion block.
///
/// That block branches to a new continuation block, and the body becomes a block that takes the body's arguments and is
/// recorded in `cfCtx`. An `eco.return` in either region branches to a new exit block, where the insertion point is
/// left, so that the operations after `nestedJP` are copied there. Values from the enclosing region are taken through
/// `mapping`, which is not changed. `outerExitBlock` is not used, and `typeConverter` must not be null. As in
/// `JoinpointOpLowering`, only the first block of each region is copied, and the continuation must not be empty.
static void lowerNestedJoinpoint(
    JoinpointOp nestedJP, Block *outerExitBlock,
    IRMapping &mapping, ConversionPatternRewriter &rewriter,
    const TypeConverter *typeConverter, EcoCFContext &cfCtx) {

    auto loc = nestedJP.getLoc();
    int64_t jpId = nestedJP.getId();
    Operation *parentFunc = nestedJP->getParentOfType<func::FuncOp>();

    Block *insertBlock = rewriter.getInsertionBlock();
    Region *parentRegion = insertBlock->getParent();

    Block *nestedExitBlock = rewriter.createBlock(parentRegion);
    Block *jpBlock = rewriter.createBlock(parentRegion);
    jpBlock->moveBefore(nestedExitBlock);

    Region &bodyRegion = nestedJP.getBody();
    Block &bodyEntry = bodyRegion.front();
    for (BlockArgument arg : bodyEntry.getArguments()) {
        Type convertedType = typeConverter->convertType(arg.getType());
        jpBlock->addArgument(convertedType, loc);
    }

    cfCtx.joinpointBlocks[{parentFunc, jpId}] = jpBlock;

    Block *contBlock = rewriter.createBlock(parentRegion);
    contBlock->moveBefore(jpBlock);

    rewriter.setInsertionPointToEnd(insertBlock);
    cf::BranchOp::create(rewriter, loc, contBlock);

    IRMapping bodyMapping(mapping);
    for (auto [oldArg, newArg] : llvm::zip(bodyEntry.getArguments(),
                                            jpBlock->getArguments())) {
        bodyMapping.map(oldArg, newArg);
    }

    rewriter.setInsertionPointToEnd(jpBlock);
    lowerJoinpointRegion(bodyEntry, jpBlock, nestedExitBlock, bodyMapping,
                         rewriter, typeConverter, cfCtx, /*isBodyRegion=*/true);

    rewriter.setInsertionPointToEnd(contBlock);
    Region &contRegion = nestedJP.getContinuation();
    if (!contRegion.empty()) {
        Block &contEntry = contRegion.front();
        IRMapping contMapping(mapping);
        lowerJoinpointRegion(contEntry, contBlock, nestedExitBlock, contMapping,
                             rewriter, typeConverter, cfCtx, /*isBodyRegion=*/false);
    }

    rewriter.setInsertionPointToEnd(nestedExitBlock);
}

static void lowerJoinpointRegion(
    Block &sourceBlock, Block *targetBlock, Block *exitBlock,
    IRMapping &mapping, ConversionPatternRewriter &rewriter,
    const TypeConverter *typeConverter, EcoCFContext &cfCtx, bool isBodyRegion) {

    auto loc = sourceBlock.getParentOp()->getLoc();

    for (Operation &innerOp : llvm::make_early_inc_range(sourceBlock)) {
        if (isa<ReturnOp>(&innerOp)) {
            cf::BranchOp::create(rewriter, loc, exitBlock);
        } else if (isa<JumpOp>(&innerOp)) {
            rewriter.clone(innerOp, mapping);
        } else if (auto nestedJP = dyn_cast<JoinpointOp>(&innerOp)) {
            lowerNestedJoinpoint(nestedJP, exitBlock, mapping, rewriter, typeConverter, cfCtx);
        } else {
            Operation *cloned = rewriter.clone(innerOp, mapping);
            for (auto [oldResult, newResult] :
                 llvm::zip(innerOp.getResults(), cloned->getResults())) {
                mapping.map(oldResult, newResult);
            }
        }
    }
}

/// The pattern that turns `eco.joinpoint` into blocks.
///
/// The operations after the joinpoint move to an exit block. The continuation region is copied into a block that the
/// joinpoint's own block branches to, and the body into a block whose arguments are the body's arguments. An
/// `eco.return` in either region becomes a branch to the exit block, and its operands are dropped. Only the first block
/// of each region is copied, so a region must not have more than one, and the continuation must not be empty. Nothing
/// here checks either.
///
/// The body's block is recorded in `cfCtx`, for `JumpOpLowering` to find.
struct JoinpointOpLowering : public OpConversionPattern<JoinpointOp> {
    /// The joinpoints' body blocks. The table must outlive the pattern.
    EcoCFContext &cfCtx;

    /// Creates the pattern, which keeps references to `typeConverter` and `cfCtx`. Both must outlive it.
    JoinpointOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                        EcoCFContext &cfCtx)
        : OpConversionPattern(typeConverter, ctx), cfCtx(cfCtx) {}

    LogicalResult
    matchAndRewrite(JoinpointOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        int64_t jpId = op.getId();
        Operation *parentFunc = op->getParentOfType<func::FuncOp>();

        Block *currentBlock = op->getBlock();
        Region *parentRegion = currentBlock->getParent();

        Region &bodyRegion = op.getBody();
        Block &bodyEntry = bodyRegion.front();

        Block *exitBlock = rewriter.createBlock(parentRegion);
        exitBlock->moveBefore(currentBlock->getNextNode());

        {
            auto opsToMove = llvm::make_early_inc_range(
                llvm::make_range(std::next(Block::iterator(op)), currentBlock->end()));
            for (Operation &opToMove : opsToMove) {
                opToMove.moveBefore(exitBlock, exitBlock->end());
            }
        }

        Block *jpBlock = rewriter.createBlock(parentRegion);
        jpBlock->moveBefore(exitBlock);

        for (BlockArgument arg : bodyEntry.getArguments()) {
            Type convertedType = getTypeConverter()->convertType(arg.getType());
            jpBlock->addArgument(convertedType, loc);
        }

        cfCtx.joinpointBlocks[{parentFunc, jpId}] = jpBlock;

        Block *contBlock = rewriter.createBlock(parentRegion);
        contBlock->moveBefore(jpBlock);

        rewriter.setInsertionPointToEnd(currentBlock);
        cf::BranchOp::create(rewriter, loc, contBlock);

        IRMapping mapping;
        for (auto [oldArg, newArg] : llvm::zip(bodyEntry.getArguments(),
                                                jpBlock->getArguments())) {
            mapping.map(oldArg, newArg);
        }

        rewriter.setInsertionPointToEnd(jpBlock);
        lowerJoinpointRegion(bodyEntry, jpBlock, exitBlock, mapping,
                             rewriter, getTypeConverter(), cfCtx, /*isBodyRegion=*/true);

        rewriter.setInsertionPointToEnd(contBlock);
        Region &contRegion = op.getContinuation();
        if (!contRegion.empty()) {
            Block &contEntry = contRegion.front();
            IRMapping contMapping;
            lowerJoinpointRegion(contEntry, contBlock, exitBlock, contMapping,
                                 rewriter, getTypeConverter(), cfCtx, /*isBodyRegion=*/false);
        }

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.yield
//===----------------------------------------------------------------------===//

/// The pattern that reports an error on any `eco.yield` it is asked to convert. `CaseOpLowering` replaces the yields of
/// the cases it lowers, so one that reaches this pattern normally belongs to a case that was not lowered, such as one
/// inside an `scf.if`, `scf.index_switch` or `scf.while`.
struct YieldOpLowering : public OpConversionPattern<YieldOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(YieldOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        return op.emitError("eco.yield should have been lowered by EcoControlFlowToSCF "
                           "or converted by CaseOpLowering; this indicates a missing "
                           "pattern for the parent eco.case");
    }
};

/// The pattern that turns `eco.jump` into a branch, with the jump's arguments, to the block recorded in `cfCtx` for its
/// target id. A jump to an id with no recorded block is an error. The functions are `llvm.func` by now, so the lookup
/// of an enclosing `func.func` finds none, and only the id tells the entries apart.
struct JumpOpLowering : public OpConversionPattern<JumpOp> {
    /// The joinpoints' body blocks. The table must outlive the pattern.
    EcoCFContext &cfCtx;

    /// Creates the pattern, which keeps references to `typeConverter` and `cfCtx`. Both must outlive it.
    JumpOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                   EcoCFContext &cfCtx)
        : OpConversionPattern(typeConverter, ctx), cfCtx(cfCtx) {}

    LogicalResult
    matchAndRewrite(JumpOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        int64_t targetId = op.getTarget();
        Operation *parentFunc = op->getParentOfType<func::FuncOp>();

        auto it = cfCtx.joinpointBlocks.find({parentFunc, targetId});
        if (it == cfCtx.joinpointBlocks.end()) {
            return op.emitError("jump to unknown joinpoint id ") << targetId;
        }

        Block *targetBlock = it->second;
        rewriter.replaceOpWithNewOp<cf::BranchOp>(op, targetBlock, adaptor.getArgs());
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoControlFlowPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime,
    EcoCFContext &cfCtx) {

    auto *ctx = patterns.getContext();
    patterns.add<ReturnOpLowering>(typeConverter, ctx);
    patterns.add<GetTagOpLowering>(typeConverter, ctx, runtime);
    patterns.add<IsConstantOpLowering>(typeConverter, ctx);
    patterns.add<IsWordOpLowering>(typeConverter, ctx);
    patterns.add<WordTagOpLowering>(typeConverter, ctx);
    patterns.add<TagWordOpLowering>(typeConverter, ctx);
    patterns.add<UntagOpLowering>(typeConverter, ctx);
    patterns.add<CaseOpLowering>(typeConverter, ctx, runtime);
    patterns.add<YieldOpLowering>(typeConverter, ctx);
    patterns.add<JoinpointOpLowering>(typeConverter, ctx, cfCtx);
    patterns.add<JumpOpLowering>(typeConverter, ctx, cfCtx);
}

// This must stay the same test as `isAsciiLiteral` in EcoToLLVMTypes.cpp. `materializeStringGlobal` chooses the form of
// a global with that copy, and `lowerStringCase` chooses how to read it with this one.
static bool isAsciiCasePattern(llvm::StringRef s) {
    for (char c : s)
        if (static_cast<unsigned char>(c) & 0x80) return false;
    return true;
}

void eco::detail::preMaterializeStringCases(
    OpBuilder &builder, const EcoRuntime &runtime,
    llvm::ArrayRef<PreMatDemand> demand) {
    for (const PreMatDemand &d : demand)
        for (Operation *o : d.cases) {
            auto op = cast<CaseOp>(o);
            auto ck = op.getCaseKindAttr();
            if (!(ck && ck.getValue() == "str")) continue;
            auto pats = op.getStringPatternsAttr();
            if (!pats) continue;
            for (Attribute p : pats) {
                StringRef pattern = cast<StringAttr>(p).getValue();
                if (!pattern.empty())  // the Empty constant needs no global
                    materializeStringGlobal(builder, runtime, pattern);
            }
        }
}
