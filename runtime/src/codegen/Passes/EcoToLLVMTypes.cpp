//===- EcoToLLVMTypes.cpp - Constant and string literal lowering ----------===//
//
// The operations that name a fixed value, `eco.constant`, `eco.constant.null_cons`, `eco.constant.spare` and
// `eco.string_literal`, have to become LLVM IR that yields that value. This file holds their conversion patterns, and
// the code that creates the globals holding the text of string literals and of string-case patterns.
//
// The three constant operations need no heap object. Each stands for an embedded constant: a word that has the form of
// a heap reference but is not an address. These operations produce three groups of them. False, True and Empty have
// fixed words; Empty stands, among others, for Unit, the empty list, the empty String and, for most types, `Nothing`. A
// null-cons word stands for a constructor without fields and holds the constructor's index in bits 43-52. A spare word
// is the Empty word with a level of 1 or more in those bits; it stands for the constructor without fields in some types
// whose usual word for it is taken, as `spareWordFor` in `allocator/Heap.hpp` explains. Each operation lowers to an
// `i64` constant converted by `inttoptr` to `ptr addrspace(1)`. The encodings belong to `value_enc` in
// EcoToLLVMInternal.h.
//
// A non-empty string literal does need an object. Its text goes into a constant global, which is only the source data
// and not an Elm String, and a runtime call returns the String for that global. The empty literal is the Empty constant
// and has no global. The global is named by its text (`stringGlobalName`), so equal texts share one, and no name
// depends on where a literal occurs.
//
// The rest of the file follows from one constraint: the body conversion may run in parallel and must not create
// module-level symbols. The globals are therefore created beforehand, serially: those of literals by
// `preMaterializeStringLiterals`, and those of string-case patterns by `preMaterializeStringCases` in
// EcoToLLVMControlFlow.cpp. The pattern for literals computes the name again from the text. Text whose bytes are all
// below 0x80 is stored as `[n x i8]` and read by `eco_alloc_string_literal_utf8`. Any other text is stored as UTF-16
// units, `[n x i16]`, and read by `eco_alloc_string_literal`. The code that creates a global and the pattern for
// literals both choose with `isAsciiLiteral`, which looks only at the bytes, so they agree without sharing any state.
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

/// The pattern that lowers `eco.constant` to the word of False, True or Empty, as a `ptr addrspace(1)`.
///
/// The numbers of the operation's `ConstantKind` must be the codes that `value_enc::encodeConstant` takes. Nothing here
/// checks that.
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
// eco.constant.null_cons -> inttoptr of the null-cons word
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.constant.null_cons` to the null-cons word of its constructor index, as a
/// `ptr addrspace(1)`.
///
/// An index below 0 or above `value_enc::NullConsMax` stops the compiler with `report_fatal_error`.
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

        // The op verifier rejects the same indexes. This check also covers a module that was not verified.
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
// eco.constant.spare -> inttoptr of the spare word
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.constant.spare` to the spare word of its level, as a `ptr addrspace(1)`.
///
/// A level below 1 or above `value_enc::NullConsMax` stops the compiler with `report_fatal_error`.
struct ConstantSpareOpLowering : public OpConversionPattern<ConstantSpareOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConstantSpareOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto hptrTy = getHPtrLLVMType(*ctx);

        // The op verifier rejects the same levels. This check also covers a module that was not verified.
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

/// Returns whether every byte of `s` is below 0x80, which decides whether the global of the text `s` holds bytes or
/// UTF-16 units.
///
/// `isAsciiCasePattern` in EcoToLLVMControlFlow.cpp must give the same answer: the string-case lowering uses it to
/// choose how to read a global that `materializeStringGlobal` laid out with this function. It is a separate copy, and
/// nothing checks that the two agree.
static bool isAsciiLiteral(llvm::StringRef s) {
    for (char c : s)
        if (static_cast<unsigned char>(c) & 0x80) return false;
    return true;
}

/// The pattern that lowers a non-empty `eco.string_literal` to a runtime call that returns the String for the literal's
/// global, and the empty literal to the Empty constant.
///
/// The call gets the address of the global and its length, in bytes for ASCII text and in UTF-16 units otherwise.
///
/// The global must already exist, so `materializeStringGlobal` must have been called for the text on the same
/// `EcoRuntime`. If it was not, an assertion fails. In a build without assertions, the code produced refers to a global
/// that was never created.
struct StringLiteralOpLowering : public OpConversionPattern<StringLiteralOp> {
    /// The lowering state that holds the string globals and the runtime-function declarations. Not owned.
    const EcoRuntime &runtime;

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
// Pattern population and string globals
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
    // Equal texts share the global, so it must not carry the location of whichever operation needed it first.
    Location loc = runtime.module.getLoc();
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(runtime.module.getBody());
    if (isAsciiLiteral(value)) {
        auto i8Ty = IntegerType::get(ctx, 8);
        size_t byteLen = value.size();
        auto arrayTy = LLVM::LLVMArrayType::get(i8Ty, byteLen);
        auto globalOp = LLVM::GlobalOp::create(builder, loc, arrayTy, /*isConstant=*/true,
                                               LLVM::Linkage::Internal, globalName, Attribute{});
        // The job may run later. Its copy of `value` is a reference to characters that it does not own.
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
    auto utf16UnitTy = getU16StorageType(ctx);  // One UTF-16 unit of a String. An Elm Char is an `i32`.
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
            if (!value.empty())   // The empty string is the Empty constant and needs no global.
                materializeStringGlobal(builder, runtime, value);
        }
}
