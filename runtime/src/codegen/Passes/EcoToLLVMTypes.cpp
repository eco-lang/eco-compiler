//===- EcoToLLVMTypes.cpp - Type and constant lowering patterns -----------===//
//
// The eco-to-llvm conversion patterns for the operations that produce an Elm value without allocating a new
// object: `eco.constant`, `eco.constant.null_cons`, `eco.constant.spare` and `eco.string_literal`.
//
// The two constant operations need no heap object at all. An embedded constant (False, True, or Empty, which
// stands for Unit, Nil, Nothing and the empty String among others) and a null-cons word (a nullary constructor
// with its declaration index in bits 43-52) are HPointer words that are not addresses, so each lowers to an
// `i64` constant converted by `inttoptr` to `ptr addrspace(1)`. The words come from `value_enc::encodeConstant`
// and `value_enc::encodeNullCons` in EcoToLLVMInternal.h, which own the encoding.
//
// A non-empty string literal does need an object, built at run time by a runtime call from a constant global
// `__eco_str_<h>`, named by its text's content (`stringGlobalName`, CGEN_116), so equal texts share a global
// and no name depends on where a literal occurs. The empty literal is the Empty constant and has no global.
// The rest of the file follows from one constraint: the body conversion runs in parallel and may not create
// module-level symbols, so every global is created beforehand, serially, by `preMaterializeStringLiterals`;
// the pattern recomputes the name from the text. A literal whose bytes are all below 0x80 is
// stored as `[L x i8]` and built by `eco_alloc_string_literal_utf8`; any other is converted to UTF-16, stored
// as `[L x i16]`, and built by `eco_alloc_string_literal`. Both halves choose with `isAsciiLiteral`, which
// looks only at the bytes, so they agree without sharing any state.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// eco.constant -> inttoptr of the embedded-constant word
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant` to its embedded-constant word as a `ptr addrspace(1)`.
 *
 * The op's kind is passed to `encodeConstant` unchecked.
 */
struct ConstantOpLowering : public OpConversionPattern<ConstantOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        int64_t kindValue = static_cast<int64_t>(op.getKind());
        int64_t encoded = value_enc::encodeConstant(kindValue);

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.constant.null_cons -> inttoptr of the null-cons word (HEAP_044)
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant.null_cons` to the null-cons word of its declaration index, as a
 * `ptr addrspace(1)`.
 *
 * An index below 0 or above `value_enc::NullConsMax` aborts the compiler with `report_fatal_error`.
 */
struct ConstantNullConsOpLowering
    : public OpConversionPattern<ConstantNullConsOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantNullConsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        // The op verifier already rejects this range; the check here does not depend on verification having
        // run.
        int64_t tag = op.getTag();
        if (tag < 0 || tag > static_cast<int64_t>(value_enc::NullConsMax))
            llvm::report_fatal_error(
                "eco.constant.null_cons: ctor index exceeds the 10-bit "
                "null_cons_idx capacity (HEAP_044)");
        int64_t encoded =
            value_enc::encodeNullCons(static_cast<uint64_t>(tag));

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.constant.spare -> inttoptr of the spare word (HEAP_085)
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.constant.spare` to the spare word of its level, as a `ptr addrspace(1)`.
 *
 * A level below 1 or above `value_enc::NullConsMax` aborts the compiler with `report_fatal_error`.
 */
struct ConstantSpareOpLowering : public OpConversionPattern<ConstantSpareOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantSpareOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        // The op verifier already rejects this range; the check here does not depend on verification having
        // run.
        int64_t level = op.getLevel();
        if (level < 1 || level > static_cast<int64_t>(value_enc::NullConsMax))
            llvm::report_fatal_error("eco.constant.spare: level outside [1, 1023] (HEAP_085)");
        int64_t encoded = value_enc::encodeSpare(static_cast<uint64_t>(level));

        Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
        Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.string_literal -> call eco_alloc_string_literal[_utf8]
//===----------------------------------------------------------------------===//

// Returns whether every byte of `s` is below 0x80, which decides whether a literal's global holds bytes or
// UTF-16 code units.
//
// `isAsciiCasePattern` in EcoToLLVMControlFlow.cpp is a separate copy of the same test for string-case
// patterns, whose globals `materializeStringGlobal` creates with this one. Nothing ties the two together.
static bool isAsciiLiteral(llvm::StringRef s) {
    for (char c : s)
        if (static_cast<unsigned char>(c) & 0x80) return false;
    return true;
}

/**
 * The pattern that lowers a non-empty `eco.string_literal` to a call that builds the String from its global
 * `__eco_str_<h>`, and the empty literal to the Empty constant.
 *
 * The global must already exist: `preMaterializeStringLiterals` must have run on this `EcoRuntime` for the
 * literal's function. Otherwise an assertion fails in builds with assertions on, and with them off the
 * lookup dereferences the map's end iterator.
 */
struct StringLiteralOpLowering : public OpConversionPattern<StringLiteralOp> {
    // The runtime whose string globals and runtime-function declarations the pattern uses. It must outlive
    // the pattern.
    const EcoRuntime &runtime;

    // Creates the pattern; `runtime` must outlive it.
    StringLiteralOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringLiteralOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        StringRef value = op.getValue();

        auto hptrTy = getHPtrLLVMType(*ctx);

        if (value.empty()) {
            int64_t encoded = value_enc::encodeConstant(value_enc::Empty);
            Value i64Val = LLVM::ConstantOp::create(rewriter, loc, i64Ty, encoded);
            Value result = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, i64Val);
            rewriter.replaceOp(op, result);
            return success();
        }

        // The global already exists (preMaterializeStringLiterals): the name is a function of the text alone.
        std::string globalName = stringGlobalName(value);
        assert(runtime.stringGlobals.count(globalName) && "string-literal global not pre-materialized");
        auto addrOf = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, globalName);

        if (isAsciiLiteral(value)) {
            auto func = runtime.getOrCreateAllocStringLiteralUtf8(rewriter);
            auto lenVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                static_cast<int32_t>(value.size()));
            auto call = LLVM::CallOp::create(rewriter, loc, func,
                ValueRange{addrOf, lenVal});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        std::vector<uint16_t> utf16 = utf8ToUtf16(value);
        size_t length = utf16.size();
        auto func = runtime.getOrCreateAllocStringLiteral(rewriter);
        auto lengthVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
            static_cast<int32_t>(length));
        auto call = LLVM::CallOp::create(rewriter, loc, func,
            ValueRange{addrOf, lengthVal});

        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoTypePatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<ConstantOpLowering>(typeConverter, ctx);
    patterns.add<ConstantNullConsOpLowering>(typeConverter, ctx);
    patterns.add<ConstantSpareOpLowering>(typeConverter, ctx);
    patterns.add<StringLiteralOpLowering>(typeConverter, ctx, runtime);
}

void eco::detail::materializeStringGlobal(OpBuilder &builder, const EcoRuntime &runtime,
                                          StringRef value) {
    assert(!value.empty() && "the empty string has no global");
    std::string globalName = stringGlobalName(value);
    auto [it, inserted] = runtime.stringGlobals.try_emplace(globalName, value);
    if (!inserted) {
        if (it->second != value)
            llvm::report_fatal_error(llvm::Twine("string global hash clash: two texts are named ") +
                                     globalName + " (CGEN_116)",
                                     /*gen_crash_diag=*/false);
        return;
    }
    auto *ctx = builder.getContext();
    // The module's location: a shared global carries nothing of the op that first needed it.
    Location loc = runtime.module.getLoc();
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(runtime.module.getBody());
    if (isAsciiLiteral(value)) {
        auto i8Ty = IntegerType::get(ctx, 8);
        size_t byteLen = value.size();
        auto arrayTy = LLVM::LLVMArrayType::get(i8Ty, byteLen);
        auto globalOp = LLVM::GlobalOp::create(builder, loc, arrayTy, /*isConstant=*/true,
                                               LLVM::Linkage::Internal, globalName, Attribute{});
        // Capturing `value` by copy is safe in a deferred job: it points into attribute storage, which lives
        // as long as the context.
        deferOrBuild(runtime, ctx, [=](OpBuilder &builder) mutable {
            Block *initBlock = builder.createBlock(&globalOp.getInitializerRegion());
            builder.setInsertionPointToStart(initBlock);
            SmallVector<int8_t> byteValues;
            for (char c : value) byteValues.push_back(static_cast<int8_t>(c));
            auto denseAttr = DenseElementsAttr::get(
                RankedTensorType::get({static_cast<int64_t>(byteLen)}, i8Ty),
                ArrayRef<int8_t>(byteValues));
            Value arrayVal = LLVM::ConstantOp::create(builder, loc, arrayTy, denseAttr);
            LLVM::ReturnOp::create(builder, loc, arrayVal);
        }, builder);
        return;
    }
    auto utf16UnitTy = getU16StorageType(ctx);  // String unit, not Char
    std::vector<uint16_t> utf16 = utf8ToUtf16(value);
    size_t length = utf16.size();
    auto arrayTy = LLVM::LLVMArrayType::get(utf16UnitTy, length);
    auto globalOp = LLVM::GlobalOp::create(builder, loc, arrayTy, /*isConstant=*/true,
                                           LLVM::Linkage::Internal, globalName, Attribute{});
    deferOrBuild(runtime, ctx, [=](OpBuilder &builder) mutable {
        Block *initBlock = builder.createBlock(&globalOp.getInitializerRegion());
        builder.setInsertionPointToStart(initBlock);
        SmallVector<int16_t> charValues;
        for (uint16_t c : utf16) charValues.push_back(static_cast<int16_t>(c));
        auto denseAttr = DenseElementsAttr::get(
            RankedTensorType::get({static_cast<int64_t>(length)}, utf16UnitTy),
            ArrayRef<int16_t>(charValues));
        Value arrayVal = LLVM::ConstantOp::create(builder, loc, arrayTy, denseAttr);
        LLVM::ReturnOp::create(builder, loc, arrayVal);
    }, builder);
}

void eco::detail::preMaterializeStringLiterals(
    OpBuilder &builder, const EcoRuntime &runtime,
    llvm::ArrayRef<PreMatDemand> demand) {
    for (const PreMatDemand &d : demand)
        for (Operation *o : d.literals) {
            StringRef value = cast<StringLiteralOp>(o).getValue();
            if (!value.empty())   // the empty string is an embedded constant; no global
                materializeStringGlobal(builder, runtime, value);
        }
}
