//===- EcoToLLVMArith.cpp - Arithmetic lowering patterns ------------------===//
//
// An Elm operation on a number, a character or a Boolean is often one machine instruction, but the instruction of the
// same name does not always mean the same: Elm gives `x // 0` a value, and LLVM's division does not. This file lowers
// the eco dialect's scalar operations to `arith` and LLVM dialect ops that keep the meaning eco gives them. That is
// Elm's meaning in ordinary cases. It differs on purpose in some others, such as a divisor of 0 in `modBy` and
// `remainderBy`, or NaN in `min`, `max` and `compare`. It also lowers the operations that compare two values, test them
// for equality, or hash them. Each lowering is a conversion pattern of the `eco-to-llvm` pass.
//
// A scalar here is an Int (i64), a Float (f64), a Char (i32, a code point) or a Bool (i1) that is not boxed. Most
// scalar operations become one op, or a few that spell the operation out. Some need extra ops because the instruction
// is undefined where eco's operation is not, or means something different:
//
//   - Integer division and remainder have a result for every divisor. `sdiv` and `srem` are undefined for a divisor of
//     0 and for the minimum Int divided by -1, so a divisor of 0 or -1 is replaced by 1 before the instruction.
//     `modBy` is the floored remainder: a non-zero result takes the sign of the modulus, where that of `srem` takes
//     the sign of the dividend.
//   - A shift count is taken modulo 64, the width of an Int here, because a shift by 64 or more gives poison, LLVM's
//     name for the result of an invalid operation.
//   - A Float converted to an Int saturates, and NaN gives 0, where `fptosi` gives poison for a value that does not
//     fit.
//   - Chars are ordered by unsigned comparison of their code points, and an Int outside 0..0x10FFFF converted to a
//     Char becomes U+FFFD.
//   - Float `<`, `<=`, `>`, `>=` and `==` are ordered comparisons, false when either operand is NaN. `/=` is the
//     negation of `==`, so it is true then. `compare` is different again: it treats NaN as equal to itself and above
//     every number.
//
// The operations that produce an Elm `Order` (`LT`, `EQ` or `GT`) return a boxed `!eco.value`. For Int, Float and
// Char the comparison is inline and the runtime only supplies the `Order` value. For String one runtime function does
// both.
//
// About a fifth of the file is the value hash, the number that eco/system's `Hash.hash` gives for a value. The
// runtime computes it by walking the value (`allocator/ValueHash.cpp`, called the walker here): a 32-bit state, the
// running state, takes in a small number for the kind of each part, called its marker, and then the part's contents.
// The code emitted here does the same steps inline for an Int, Float, Char or Bool, and must give the same number as
// the walker, bit for bit.
//
// A Hashed is an eco/system `Hash.Hashed`, a value kept together with its hash. It has two forms. A wrapper is an
// `ElmHashed` object, which holds both. A view is the word of the value itself with bit 53 set, for a value whose
// object has a hash slot of its own: a Custom, a Record or a String.
//
// The word marker has a second meaning. A backend marker is a call to a function with no definition, named
// `__eco_...`, that the backend later replaces.
//
// Every runtime function and backend marker called here is declared gc-leaf by `EcoRuntime`, which tells LLVM's
// statepoint pass that a call to it needs no safepoint. The markers `__eco_resolve_fwd`,
// `__eco_hashed_hash_inline` and `__eco_value_eq` are replaced before that pass runs, and the code that
// replaces one may call a function that is not gc-leaf. The marker `__eco_slot_to_hptr`, which
// `loadHashedValue` uses through `heapLoadI64ToValue`, stands for a pointer cast and is replaced just after
// that pass. The `eco-to-llvm` pass may convert function bodies on several threads at once. By then the
// `EcoRuntime` is frozen (`EcoRuntime::freeze`), so a pattern can only look up functions that are already
// declared.
//
//===----------------------------------------------------------------------===//

#include <cstdint>
#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../../allocator/Heap.hpp"

#include "mlir/Dialect/Arith/IR/Arith.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// Integer Arithmetic
//===----------------------------------------------------------------------===//

/// The lowering of `eco.int.add` to a wrapping 64-bit `arith.addi`.
struct IntAddOpLowering : public OpConversionPattern<IntAddOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntAddOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AddIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of `eco.int.sub` to a wrapping 64-bit `arith.subi`.
struct IntSubOpLowering : public OpConversionPattern<IntSubOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntSubOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::SubIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of `eco.int.mul` to a wrapping 64-bit `arith.muli`.
struct IntMulOpLowering : public OpConversionPattern<IntMulOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMulOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MulIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int division `//`, which truncates toward zero and has a result for every divisor: `x // 0` is 0,
/// and `x // -1` is the wrapping negation of `x`, so the minimum Int divided by -1 is the minimum Int.
struct IntDivOpLowering : public OpConversionPattern<IntDivOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntDivOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value lhs = adaptor.getLhs();
        Value rhs = adaptor.getRhs();

        // A divisor in {-1, 0} (tested with one unsigned compare, rhs + 1 <=u 1) divides by 1 instead, and the
        // result is then rhs * lhs, which is the wrapping negation or 0.
        auto one = arith::ConstantIntOp::create(rewriter, loc, 1, /*width=*/64);
        auto rhsPlus1 = arith::AddIOp::create(rewriter, loc, rhs, one);
        auto isSpecial = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::ule,
                                                         rhsPlus1, one);
        auto safeRhs = arith::SelectOp::create(rewriter, loc, isSpecial, one, rhs);

        auto divResult = arith::DivSIOp::create(rewriter, loc, lhs, safeRhs);
        auto specialResult = arith::MulIOp::create(rewriter, loc, rhs, lhs);
        auto result = arith::SelectOp::create(rewriter, loc, isSpecial, specialResult,
                                                       divResult);

        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `modBy`, the floored remainder: `modBy 3 (-5)` is 1 where `srem` gives -2. A modulus of 0 or -1
/// gives 0.
struct IntModByOpLowering : public OpConversionPattern<IntModByOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntModByOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value modulus = adaptor.getModulus();
        Value x = adaptor.getX();

        // r = x srem m; a non-zero r whose sign differs from m's ((r ^ m) < 0) has m added.

        auto zero = arith::ConstantIntOp::create(rewriter, loc, 0, /*width=*/64);

        // A modulus in {-1, 0} (m + 1 <=u 1) is replaced by 1. The floored remainder by 1 is 0 for every x, so no
        // final select is needed.
        auto one = arith::ConstantIntOp::create(rewriter, loc, 1, /*width=*/64);
        auto modPlus1 = arith::AddIOp::create(rewriter, loc, modulus, one);
        auto isSpecial = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::ule,
                                                         modPlus1, one);
        auto safeModulus = arith::SelectOp::create(rewriter, loc, isSpecial, one, modulus);

        auto truncRem = arith::RemSIOp::create(rewriter, loc, x, safeModulus);

        auto remIsNonZero = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::ne,
                                                            truncRem, zero);
        auto xorVal = arith::XOrIOp::create(rewriter, loc, truncRem, safeModulus);
        auto signsDiffer = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::slt,
                                                           xorVal, zero);
        auto needsAdjust = arith::AndIOp::create(rewriter, loc, remIsNonZero, signsDiffer);

        auto adjusted = arith::AddIOp::create(rewriter, loc, truncRem, safeModulus);
        auto result = arith::SelectOp::create(rewriter, loc, needsAdjust, adjusted, truncRem);

        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `remainderBy`, the truncated remainder, which takes the sign of the dividend. A divisor of 0 or -1
/// gives 0.
struct IntRemainderByOpLowering : public OpConversionPattern<IntRemainderByOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntRemainderByOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value divisor = adaptor.getDivisor();
        Value x = adaptor.getX();

        // A divisor in {-1, 0} (d + 1 <=u 1) is replaced by 1, whose remainder is 0 for every x.
        auto one = arith::ConstantIntOp::create(rewriter, loc, 1, /*width=*/64);
        auto divPlus1 = arith::AddIOp::create(rewriter, loc, divisor, one);
        auto isSpecial = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::ule,
                                                         divPlus1, one);
        auto safeDivisor = arith::SelectOp::create(rewriter, loc, isSpecial, one, divisor);

        auto result = arith::RemSIOp::create(rewriter, loc, x, safeDivisor);

        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of Int negation to `0 - x`, which wraps for the minimum Int.
struct IntNegateOpLowering : public OpConversionPattern<IntNegateOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntNegateOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto zero = arith::ConstantIntOp::create(rewriter, loc, 0, /*width=*/64);
        rewriter.replaceOpWithNewOp<arith::SubIOp>(op, zero, adaptor.getValue());
        return success();
    }
};

/// The lowering of Int `abs` to a select of `x` and `0 - x`; the minimum Int is returned unchanged.
struct IntAbsOpLowering : public OpConversionPattern<IntAbsOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntAbsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value x = adaptor.getValue();

        auto zero = arith::ConstantIntOp::create(rewriter, loc, 0, /*width=*/64);
        auto isNeg = arith::CmpIOp::create(rewriter, loc, arith::CmpIPredicate::slt, x, zero);
        auto negX = arith::SubIOp::create(rewriter, loc, zero, x);
        rewriter.replaceOpWithNewOp<arith::SelectOp>(op, isNeg, negX, x);
        return success();
    }
};

/// The lowering of Int `^` to a call to the runtime function `eco_int_pow`.
struct IntPowOpLowering : public OpConversionPattern<IntPowOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    IntPowOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                     const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(IntPowOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto func = runtime.getOrCreateIntPow(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, func,
            ValueRange{adaptor.getBase(), adaptor.getExp()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Float Arithmetic
//===----------------------------------------------------------------------===//

/// The lowering of Float addition to `arith.addf`.
struct FloatAddOpLowering : public OpConversionPattern<FloatAddOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatAddOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AddFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float subtraction to `arith.subf`.
struct FloatSubOpLowering : public OpConversionPattern<FloatSubOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSubOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::SubFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float multiplication to `arith.mulf`.
struct FloatMulOpLowering : public OpConversionPattern<FloatMulOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatMulOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MulFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float division `/` to `arith.divf`; division by zero gives an infinity or NaN.
struct FloatDivOpLowering : public OpConversionPattern<FloatDivOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatDivOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::DivFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float negation to `arith.negf`.
struct FloatNegateOpLowering : public OpConversionPattern<FloatNegateOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatNegateOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::NegFOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of Float `abs` to `llvm.intr.fabs`.
struct FloatAbsOpLowering : public OpConversionPattern<FloatAbsOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatAbsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::FAbsOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of Float `^` to `llvm.intr.pow`.
struct FloatPowOpLowering : public OpConversionPattern<FloatPowOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatPowOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::PowOp>(op, adaptor.getBase(), adaptor.getExp());
        return success();
    }
};

/// The lowering of `sqrt` to `llvm.intr.sqrt`.
struct FloatSqrtOpLowering : public OpConversionPattern<FloatSqrtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSqrtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::SqrtOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of `sin` to `llvm.intr.sin`.
struct FloatSinOpLowering : public OpConversionPattern<FloatSinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::SinOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of `cos` to `llvm.intr.cos`.
struct FloatCosOpLowering : public OpConversionPattern<FloatCosOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatCosOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::CosOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of `tan` to `sin x / cos x`, computed with the LLVM sine and cosine intrinsics.
struct FloatTanOpLowering : public OpConversionPattern<FloatTanOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatTanOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value x = adaptor.getValue();
        auto sinX = LLVM::SinOp::create(rewriter, loc, x);
        auto cosX = LLVM::CosOp::create(rewriter, loc, x);
        rewriter.replaceOpWithNewOp<arith::DivFOp>(op, sinX, cosX);
        return success();
    }
};

/// The lowering of `asin` to a call to the C library function `asin`.
struct FloatAsinOpLowering : public OpConversionPattern<FloatAsinOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FloatAsinOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                        const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(FloatAsinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto func = runtime.getOrCreateAsin(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, func, ValueRange{adaptor.getValue()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The lowering of `acos` to a call to the C library function `acos`.
struct FloatAcosOpLowering : public OpConversionPattern<FloatAcosOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FloatAcosOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                        const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(FloatAcosOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto func = runtime.getOrCreateAcos(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, func, ValueRange{adaptor.getValue()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The lowering of `atan` to a call to the C library function `atan`.
struct FloatAtanOpLowering : public OpConversionPattern<FloatAtanOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FloatAtanOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                        const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(FloatAtanOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto func = runtime.getOrCreateAtan(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, func, ValueRange{adaptor.getValue()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The lowering of `atan2 y x` to a call to the C library function `atan2(y, x)`.
struct FloatAtan2OpLowering : public OpConversionPattern<FloatAtan2Op> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FloatAtan2OpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                         const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(FloatAtan2Op op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto func = runtime.getOrCreateAtan2(rewriter);
        auto call = LLVM::CallOp::create(rewriter, loc, func,
            ValueRange{adaptor.getY(), adaptor.getX()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The lowering of the natural logarithm to `llvm.intr.log`.
struct FloatLogOpLowering : public OpConversionPattern<FloatLogOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatLogOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::LogOp>(op, adaptor.getValue());
        return success();
    }
};

/// The lowering of `isNaN` to an unordered self-comparison, which is true only for NaN.
struct FloatIsNaNOpLowering : public OpConversionPattern<FloatIsNaNOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatIsNaNOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(op, arith::CmpFPredicate::UNO,
                                                    adaptor.getValue(), adaptor.getValue());
        return success();
    }
};

/// The lowering of `isInfinite` to a test that the absolute value equals positive infinity.
struct FloatIsInfiniteOpLowering : public OpConversionPattern<FloatIsInfiniteOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatIsInfiniteOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto f64Ty = Float64Type::get(ctx);

        Value x = adaptor.getValue();
        auto absX = LLVM::FAbsOp::create(rewriter, loc, x);
        auto inf = arith::ConstantOp::create(rewriter, loc, f64Ty,
            rewriter.getF64FloatAttr(std::numeric_limits<double>::infinity()));
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(op, arith::CmpFPredicate::OEQ, absX, inf);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Type Conversions
//===----------------------------------------------------------------------===//

/// The lowering of `toFloat` to a signed integer-to-float conversion.
struct IntToFloatOpLowering : public OpConversionPattern<IntToFloatOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntToFloatOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto *ctx = rewriter.getContext();
        auto f64Ty = Float64Type::get(ctx);
        rewriter.replaceOpWithNewOp<arith::SIToFPOp>(op, f64Ty, adaptor.getValue());
        return success();
    }
};

/// Emits the saturating conversion of `x`, an f64, to i64, and returns the result.
///
/// NaN gives 0, a value at or above 2^63 gives the maximum Int, a value below -2^63 gives the minimum Int, and any
/// other value is truncated toward zero. `arith.fptosi` alone gives poison for a value outside the Int range. It is
/// computed unconditionally all the same, because a select ignores the poison of the operand it does not pick.
static Value emitSatFPToSI(Location loc, Value x, ConversionPatternRewriter &rewriter) {
    auto i64Ty = rewriter.getIntegerType(64);
    auto f64Ty = rewriter.getF64Type();
    auto fconst = [&](double v) -> Value {
        return arith::ConstantOp::create(rewriter, loc, rewriter.getFloatAttr(f64Ty, v));
    };
    auto iconst = [&](int64_t v) -> Value {
        return arith::ConstantOp::create(rewriter, loc, rewriter.getI64IntegerAttr(v));
    };
    Value conv = arith::FPToSIOp::create(rewriter, loc, i64Ty, x);
    Value isNaN = arith::CmpFOp::create(rewriter, loc, arith::CmpFPredicate::UNO, x, x);
    Value tooHigh = arith::CmpFOp::create(rewriter, loc, arith::CmpFPredicate::OGE, x, fconst(9223372036854775808.0));
    Value tooLow = arith::CmpFOp::create(rewriter, loc, arith::CmpFPredicate::OLT, x, fconst(-9223372036854775808.0));
    Value v = arith::SelectOp::create(rewriter, loc, isNaN, iconst(0), conv);
    v = arith::SelectOp::create(rewriter, loc, tooLow, iconst(INT64_MIN), v);
    return arith::SelectOp::create(rewriter, loc, tooHigh, iconst(INT64_MAX), v);
}

/// The lowering of `round` to the nearest integer, ties going toward positive infinity as in JavaScript's
/// `Math.round`, followed by the saturating conversion to Int (`emitSatFPToSI`).
struct FloatRoundOpLowering : public OpConversionPattern<FloatRoundOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatRoundOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        // floor(x), plus 1 when x - floor(x) >= 0.5. `llvm.round` would not do: it takes ties away from zero. The
        // subtraction can be inexact only for x between -0.5 and 0, where its result is still at least 0.5.
        auto f64Ty = rewriter.getF64Type();
        Value x = adaptor.getValue();
        Value fl = LLVM::FFloorOp::create(rewriter, loc, x);
        Value frac = arith::SubFOp::create(rewriter, loc, x, fl);
        Value half = arith::ConstantOp::create(rewriter, loc, rewriter.getFloatAttr(f64Ty, 0.5));
        Value one = arith::ConstantOp::create(rewriter, loc, rewriter.getFloatAttr(f64Ty, 1.0));
        Value up = arith::CmpFOp::create(rewriter, loc, arith::CmpFPredicate::OGE, frac, half);
        Value next = arith::AddFOp::create(rewriter, loc, fl, one);
        Value rounded = arith::SelectOp::create(rewriter, loc, up, next, fl);
        rewriter.replaceOp(op, emitSatFPToSI(loc, rounded, rewriter));
        return success();
    }
};

/// The lowering of `floor` to `llvm.intr.floor` and the saturating conversion to Int (`emitSatFPToSI`).
struct FloatFloorOpLowering : public OpConversionPattern<FloatFloorOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatFloorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        auto floored = LLVM::FFloorOp::create(rewriter, loc, adaptor.getValue());
        rewriter.replaceOp(op, emitSatFPToSI(loc, floored, rewriter));
        return success();
    }
};

/// The lowering of `ceiling` to `llvm.intr.ceil` and the saturating conversion to Int (`emitSatFPToSI`).
struct FloatCeilingOpLowering : public OpConversionPattern<FloatCeilingOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatCeilingOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        auto ceiled = LLVM::FCeilOp::create(rewriter, loc, adaptor.getValue());
        rewriter.replaceOp(op, emitSatFPToSI(loc, ceiled, rewriter));
        return success();
    }
};

/// The lowering of `truncate` to the saturating float-to-Int conversion (`emitSatFPToSI`), which rounds toward zero.
struct FloatTruncateOpLowering : public OpConversionPattern<FloatTruncateOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatTruncateOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        rewriter.replaceOp(op, emitSatFPToSI(op.getLoc(), adaptor.getValue(), rewriter));
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Integer Comparisons
//===----------------------------------------------------------------------===//

/// The lowering of Int `<` to a signed comparison.
struct IntLtOpLowering : public OpConversionPattern<IntLtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntLtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::slt, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `<=` to a signed comparison.
struct IntLeOpLowering : public OpConversionPattern<IntLeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntLeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::sle, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `>` to a signed comparison.
struct IntGtOpLowering : public OpConversionPattern<IntGtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntGtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::sgt, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `>=` to a signed comparison.
struct IntGeOpLowering : public OpConversionPattern<IntGeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntGeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::sge, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `==` to an integer equality comparison.
struct IntEqOpLowering : public OpConversionPattern<IntEqOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntEqOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::eq, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `/=` to an integer inequality comparison.
struct IntNeOpLowering : public OpConversionPattern<IntNeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntNeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::ne, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Float Comparisons
//===----------------------------------------------------------------------===//

/// The lowering of Float `<` to the ordered comparison `olt`.
struct FloatLtOpLowering : public OpConversionPattern<FloatLtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatLtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::OLT, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `<=` to the ordered comparison `ole`.
struct FloatLeOpLowering : public OpConversionPattern<FloatLeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatLeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::OLE, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `>` to the ordered comparison `ogt`.
struct FloatGtOpLowering : public OpConversionPattern<FloatGtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatGtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::OGT, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `>=` to the ordered comparison `oge`.
struct FloatGeOpLowering : public OpConversionPattern<FloatGeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatGeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::OGE, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `==` to the ordered comparison `oeq`.
struct FloatEqOpLowering : public OpConversionPattern<FloatEqOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatEqOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::OEQ, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `/=` to the unordered comparison `une`, the negation of `==`, which is true when either
/// operand is NaN.
struct FloatNeOpLowering : public OpConversionPattern<FloatNeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatNeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpFOp>(
            op, arith::CmpFPredicate::UNE, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Min/Max Operations
//===----------------------------------------------------------------------===//

/// The lowering of Int `min` to a signed minimum.
struct IntMinOpLowering : public OpConversionPattern<IntMinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MinSIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Int `max` to a signed maximum.
struct IntMaxOpLowering : public OpConversionPattern<IntMaxOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMaxOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MaxSIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `min` to `llvm.intr.minimum`: NaN in either operand gives NaN, and -0 is below +0.
struct FloatMinOpLowering : public OpConversionPattern<FloatMinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatMinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::MinimumOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Float `max` to `llvm.intr.maximum`: NaN in either operand gives NaN, and +0 is above -0.
struct FloatMaxOpLowering : public OpConversionPattern<FloatMaxOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatMaxOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::MaximumOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Value Hash
//===----------------------------------------------------------------------===//

// The inline arithmetic of the value hash, and the reads of a Hashed, shared by the patterns below. The state is that
// of 32-bit FNV-1a, taking in 32 bits at a step where the usual FNV-1a takes in a byte. The functions that take a
// builder `b` emit their ops at its insertion point.
namespace valuehash {

/// The FNV-1a offset basis, which is the state before anything is mixed in, and the FNV prime, which each step
/// multiplies by.
constexpr uint32_t kOffset = 2166136261u, kPrime = 16777619u;
/// The markers mixed in before an Int, a Float, a Char and an embedded constant other than the empty String, which here
/// is always a Bool. They must equal the `Marker` values of the same names in `allocator/ValueHash.cpp`.
constexpr uint32_t kInt = 1, kFloat = 2, kChar = 3, kConst = 6;

/// Returns the i32 constant `x`.
Value c32(OpBuilder &b, Location loc, uint32_t x) {
    return arith::ConstantIntOp::create(b, loc, b.getI32Type(), static_cast<int64_t>(x)).getResult();
}

/// Returns the state `h` after one FNV-1a step that takes in `x`; both are i32.
Value mix(OpBuilder &b, Location loc, Value h, Value x) {
    return arith::MulIOp::create(b, loc, arith::XOrIOp::create(b, loc, h, x), c32(b, loc, kPrime)).getResult();
}

/// Returns the low 32 bits of the i64 `x64`.
Value lo32(OpBuilder &b, Location loc, Value x64) {
    return arith::TruncIOp::create(b, loc, b.getI32Type(), x64).getResult();
}

/// Returns the high 32 bits of the i64 `x64`.
Value hi32(OpBuilder &b, Location loc, Value x64) {
    Value sh = arith::ShRUIOp::create(b, loc, x64, arith::ConstantIntOp::create(b, loc, b.getI64Type(), 32));
    return lo32(b, loc, sh);
}

/// Returns the state `h` (i32) after the walker's step for the scalar `v`: its marker, then its contents.
///
/// `kind` says what `v` is: `int` (i64), `float` (f64) or `char` (i32). Any other kind is taken as a Bool, and `v`
/// must then be an i1.
Value mixPrimitive(OpBuilder &b, Location loc, Value h, Value v, llvm::StringRef kind) {
    if (kind == "int")
        return mix(b, loc, mix(b, loc, mix(b, loc, h, c32(b, loc, kInt)), lo32(b, loc, v)), hi32(b, loc, v));
    if (kind == "float") {
        // -0.0 hashes as 0.0, since `==` finds them equal.
        Value zero = arith::ConstantFloatOp::create(b, loc, b.getF64Type(), llvm::APFloat(0.0));
        Value isZero = arith::CmpFOp::create(b, loc, arith::CmpFPredicate::OEQ, v, zero);
        Value norm = arith::SelectOp::create(b, loc, isZero, zero, v);
        Value bits = arith::BitcastOp::create(b, loc, b.getI64Type(), norm);
        return mix(b, loc, mix(b, loc, mix(b, loc, h, c32(b, loc, kFloat)), lo32(b, loc, bits)), hi32(b, loc, bits));
    }
    if (kind == "char")
        return mix(b, loc, mix(b, loc, h, c32(b, loc, kChar)), v);
    // The walker sees a Bool as its constant word, 0x5 for True and 0x4 for False, and mixes in both halves.
    Value word = arith::SelectOp::create(b, loc, v, c32(b, loc, 5), c32(b, loc, 4));
    return mix(b, loc, mix(b, loc, mix(b, loc, h, c32(b, loc, kConst)), word), c32(b, loc, 0));
}

/// Returns the hash, an i64, that the state `h` (i32) ends in: `h` through fmix32, the finalizer of MurmurHash3, with
/// a result of 0 changed to 1. 0 is kept free to mean that a hash is not computed.
Value finish(OpBuilder &b, Location loc, Value h) {
    auto shr = [&](Value x, unsigned n) { return arith::ShRUIOp::create(b, loc, x, c32(b, loc, n)).getResult(); };
    auto xorv = [&](Value a, Value c) { return arith::XOrIOp::create(b, loc, a, c).getResult(); };
    auto mul = [&](Value a, uint32_t k) { return arith::MulIOp::create(b, loc, a, c32(b, loc, k)).getResult(); };
    h = xorv(h, shr(h, 16));
    h = mul(h, 0x85ebca6bu);
    h = xorv(h, shr(h, 13));
    h = mul(h, 0xc2b2ae35u);
    h = xorv(h, shr(h, 16));
    Value isZero = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::eq, h, c32(b, loc, 0));
    h = arith::SelectOp::create(b, loc, isZero, c32(b, loc, 1), h);
    return arith::ExtUIOp::create(b, loc, b.getI64Type(), h).getResult();
}

/// The marker mixed in before the stored hash of a Hashed. It must equal `kHashed` in `allocator/ValueHash.cpp`.
constexpr uint32_t kHashed = 18;

/// The byte offsets of `hash` and `value` in an `ElmHashed`. Only the second is used to emit code.
constexpr int64_t kHashedHashOffset = 8, kHashedValueOffset = 16;
static_assert(offsetof(Elm::ElmHashed, hash) == kHashedHashOffset, "ElmHashed.hash moved");
static_assert(offsetof(Elm::ElmHashed, value) == kHashedValueOffset, "ElmHashed.value moved");

/// The position of the bit that is set in the word of a view and clear in that of a wrapper. It is the bit of
/// `VIEW_BIT`.
constexpr int64_t kViewBit = 53;

/// Returns an i1 that says whether the Hashed `hptr` is a view.
///
/// The pointer is converted to an integer only to test the bit, so no integer copy of it is live across a call that
/// could collect.
Value isView(OpBuilder &b, Location loc, Value hptr) {
    Type i64Ty = b.getI64Type();
    Value bits = valueToI64(b, loc, hptr);
    Value bit = LLVM::AndOp::create(b, loc, LLVM::LShrOp::create(b, loc, bits,
        LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(kViewBit))),
        LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(1)));
    return LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::ne, bit,
                                LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(0)));
}

/// Returns `hptr` with its word masked by `mask`, as a pointer derived from `hptr` (`llvm.ptrmask`).
Value maskWord(OpBuilder &b, Location loc, Value hptr, uint64_t mask) {
    Value m = LLVM::ConstantOp::create(b, loc, b.getI64Type(), b.getI64IntegerAttr(static_cast<int64_t>(mask)));
    return LLVM::PtrMaskOp::create(b, loc, hptr.getType(), hptr, m);
}

/// Returns the address of the object that the Hashed `hptr` refers to, for use as the base of a load
/// (`inlineResolvedBase`).
///
/// The address is the low 43 bits of the word. The bits dropped are the view bit and the constructor tag that the
/// word of a viewed value may carry in bits 43-52. `hptr` must not be an embedded constant.
Value hashedObject(OpBuilder &b, Location loc, Value hptr, const EcoRuntime &runtime) {
    return inlineResolvedBase(b, loc, maskWord(b, loc, hptr, (1ULL << 43) - 1), runtime);
}

/// Returns the stored hash, an i32, of the Hashed `hptr`.
///
/// This is a call to the backend marker `__eco_hashed_hash_inline`. The code that replaces it loads the hash of a
/// wrapper, or of a view of a Custom or Record, inline. It calls `eco_hashed_view_hash` for a view of a String, and
/// for a slot whose hash is not computed yet. It is a marker because that code needs new blocks, and the read may be
/// inside a single-block scf region.
Value loadHashedHash(OpBuilder &b, Location loc, Value hptr, const EcoRuntime &runtime) {
    return LLVM::CallOp::create(b, loc, runtime.getOrCreateHashedHashInlineMarker(b), ValueRange{hptr})
        .getResult();
}

/// Returns the value of the Hashed `hptr` as a boxed value: the word without its view bit for a view, or the `value`
/// slot of a wrapper, which must hold a boxed value.
///
/// There is no branch. The load at the offset of `value` is made for a view too, and its result is then not used. A
/// short String with a hash slot can be only 16 bytes long, and for a view of one the load reads the word after the
/// object.
Value loadHashedValue(OpBuilder &b, Location loc, Value hptr, const EcoRuntime &runtime) {
    Value view = isView(b, loc, hptr);
    Value base = hashedObject(b, loc, hptr, runtime);
    Value off = LLVM::ConstantOp::create(b, loc, b.getI64Type(), kHashedValueOffset);
    Value fieldPtr = LLVM::GEPOp::create(b, loc, base.getType(), b.getI8Type(), base, ValueRange{off});
    Value word = LLVM::LoadOp::create(b, loc, b.getI64Type(), fieldPtr, 8).getResult();
    Value wrapped = heapLoadI64ToValue(b, loc, word);
    Value stripped = maskWord(b, loc, hptr, ~(1ULL << kViewBit));
    return LLVM::SelectOp::create(b, loc, view, stripped, wrapped);
}

/// Returns whether hashes are computed and read inline where they can be. It is true unless the environment variable
/// `ECO_HASH_INLINE` is exactly `0`, and is read once per process.
///
/// With `0`, `eco.hash` of every kind, and `eco.hash.mix` of a Hashed, call the runtime, so that tests can compare
/// the inline code with the walker. The other kinds of `eco.hash.mix` do not depend on it.
bool inlineEnabled() {
    static const bool on = [] {
        const char *v = std::getenv("ECO_HASH_INLINE");
        return !(v != nullptr && std::string(v) == "0");
    }();
    return on;
}

} // namespace valuehash

/// The lowering of `eco.hash`, the hash of a value of a known kind, as an i64 in [1, 2^32).
///
/// An Int, Float, Char or Bool is hashed inline. A Hashed (kind `hashed`) gives its stored hash, read through
/// `loadHashedHash`. A String calls `eco_hash_string` and any other value `eco_hash_value`. When `inlineEnabled` is
/// false, the kinds that would be inline call the runtime instead.
struct HashOpLowering : public OpConversionPattern<HashOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    HashOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx, const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(HashOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type i64Ty = rewriter.getI64Type();
        llvm::StringRef kind = op.getKind();
        Value v = adaptor.getValue();

        auto call = [&](LLVM::LLVMFuncOp func, Value arg) {
            return LLVM::CallOp::create(rewriter, loc, func, ValueRange{arg}).getResult();
        };

        if (kind == "string") {
            rewriter.replaceOp(op, call(runtime.getOrCreateHashString(rewriter), v));
            return success();
        }
        if (kind == "value" || (kind == "hashed" && !valuehash::inlineEnabled())) {
            rewriter.replaceOp(op, call(runtime.getOrCreateHashValue(rewriter), v));
            return success();
        }
        if (kind == "hashed") {
            // The stored hash is already finished and never 0.
            Value h = valuehash::loadHashedHash(rewriter, loc, v, runtime);
            rewriter.replaceOpWithNewOp<arith::ExtUIOp>(op, i64Ty, h);
            return success();
        }
        if (!valuehash::inlineEnabled()) {
            if (kind == "int") rewriter.replaceOp(op, call(runtime.getOrCreateHashI64(rewriter), v));
            else if (kind == "float") rewriter.replaceOp(op, call(runtime.getOrCreateHashF64(rewriter), v));
            else if (kind == "char") rewriter.replaceOp(op, call(runtime.getOrCreateHashChar(rewriter), v));
            else {
                // The runtime takes a Bool boxed, as its constant word: 0x5 for True, 0x4 for False.
                Value t = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 5);
                Value f = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 4);
                Value word = arith::SelectOp::create(rewriter, loc, v, t, f);
                Value ptr = LLVM::IntToPtrOp::create(rewriter, loc,
                                                     LLVM::LLVMPointerType::get(rewriter.getContext(), 1), word);
                rewriter.replaceOp(op, call(runtime.getOrCreateHashValue(rewriter), ptr));
            }
            return success();
        }
        Value h = valuehash::mixPrimitive(rewriter, loc, valuehash::c32(rewriter, loc, valuehash::kOffset), v, kind);
        rewriter.replaceOp(op, valuehash::finish(rewriter, loc, h));
        return success();
    }
};

/// The lowering of `eco.hash.mix`, which applies the runtime walker's step for one field to the running state.
///
/// The step is inline for an Int, Float, Char or Bool, the Bool as an i1 or as its constant word (kind `boolword`). A
/// String calls `eco_hash_mix_string`. A Hashed (kind `hashed`) mixes in its stored hash, or calls `eco_hash_walk`
/// when `inlineEnabled` is false. Kind `marker` mixes in the op's marker number alone and ignores the operand.
struct HashMixOpLowering : public OpConversionPattern<HashMixOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    HashMixOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx, const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(HashMixOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        llvm::StringRef kind = op.getKind();
        if (kind == "string") {
            auto func = runtime.getOrCreateHashMixString(rewriter);
            rewriter.replaceOp(op, LLVM::CallOp::create(rewriter, loc, func,
                                                        ValueRange{adaptor.getState(), adaptor.getValue()})
                                       .getResult());
            return success();
        }
        if (kind == "hashed" && !valuehash::inlineEnabled()) {
            // The walker ignores the depth and the item count for a Hashed, so any numbers would do.
            Type i64Ty = rewriter.getI64Type();
            Value one = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 1).getResult();
            Value zero = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 0).getResult();
            Value packed = LLVM::CallOp::create(rewriter, loc, runtime.getOrCreateHashWalk(rewriter),
                                                ValueRange{adaptor.getState(), one, adaptor.getValue(), zero})
                               .getResult();
            Value mask = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 0xFFFFFFFFLL).getResult();
            rewriter.replaceOpWithNewOp<arith::AndIOp>(op, packed, mask);
            return success();
        }
        Value h = valuehash::lo32(rewriter, loc, adaptor.getState());
        if (kind == "boolword") {
            // The word is compared with True (0x5) rather than converted to an integer, so that no pointer becomes
            // an i64.
            Value five = arith::ConstantIntOp::create(rewriter, loc, rewriter.getI64Type(), 5).getResult();
            Value trueWord = LLVM::IntToPtrOp::create(rewriter, loc, adaptor.getValue().getType(), five);
            Value isTrue = LLVM::ICmpOp::create(rewriter, loc, LLVM::ICmpPredicate::eq, adaptor.getValue(), trueWord);
            rewriter.replaceOpWithNewOp<arith::ExtUIOp>(
                op, rewriter.getI64Type(), valuehash::mixPrimitive(rewriter, loc, h, isTrue, "bool"));
            return success();
        }
        if (kind == "marker")
            h = valuehash::mix(rewriter, loc, h, valuehash::c32(rewriter, loc, static_cast<uint32_t>(*op.getMarker())));
        else if (kind == "hashed") {
            Value stored = valuehash::loadHashedHash(rewriter, loc, adaptor.getValue(), runtime);
            h = valuehash::mix(rewriter, loc, valuehash::mix(rewriter, loc, h, valuehash::c32(rewriter, loc, valuehash::kHashed)), stored);
        }
        else
            h = valuehash::mixPrimitive(rewriter, loc, h, adaptor.getValue(), kind);
        rewriter.replaceOpWithNewOp<arith::ExtUIOp>(op, rewriter.getI64Type(), h);
        return success();
    }
};

/// The lowering of `eco.hash.walk` to a call to `eco_hash_walk(state, items, value, depth)`, whose result packs the
/// new state in bits 0-31 and the items left, signed, in bits 32-63.
struct HashWalkOpLowering : public OpConversionPattern<HashWalkOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    HashWalkOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx, const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(HashWalkOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type i64Ty = rewriter.getI64Type();
        auto func = runtime.getOrCreateHashWalk(rewriter);
        Value depth = arith::ConstantIntOp::create(rewriter, loc, i64Ty, static_cast<int64_t>(op.getDepth())).getResult();
        Value packed = LLVM::CallOp::create(rewriter, loc, func,
                                            ValueRange{adaptor.getState(), adaptor.getItems(), adaptor.getValue(), depth})
                           .getResult();
        Value mask = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 0xFFFFFFFFLL).getResult();
        Value c32 = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 32).getResult();
        Value state = arith::AndIOp::create(rewriter, loc, packed, mask);
        // The shift is arithmetic because `items` can be negative: a record uses one up after a field that took the
        // last.
        Value items = arith::ShRSIOp::create(rewriter, loc, packed, c32);
        rewriter.replaceOp(op, ValueRange{state, items});
        return success();
    }
};

/// The lowering of `eco.hashed.value`, the value inside a Hashed.
///
/// With an `!eco.value` result the Hashed may be a wrapper or a view (`loadHashedValue`). With an i64, f64 or i32
/// result it must be a wrapper whose `value` slot holds an Int, Float or Char raw, and the slot is loaded without a
/// test. Any other result type is a match failure.
struct HashedValueOpLowering : public OpConversionPattern<HashedValueOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    HashedValueOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx, const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(HashedValueOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type resTy = op.getResult().getType();
        if (isa<eco::ValueType>(resTy)) {
            rewriter.replaceOp(op, valuehash::loadHashedValue(rewriter, loc, adaptor.getHashed(), runtime));
            return success();
        }
        // A view never holds a raw Int, Float or Char, so this is a wrapper.
        Value base = valuehash::hashedObject(rewriter, loc, adaptor.getHashed(), runtime);
        Value off = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI64Type(), valuehash::kHashedValueOffset);
        Value fieldPtr = LLVM::GEPOp::create(rewriter, loc, base.getType(), rewriter.getI8Type(), base, ValueRange{off});
        Value word = LLVM::LoadOp::create(rewriter, loc, rewriter.getI64Type(), fieldPtr, 8).getResult();
        Value out = word;
        if (resTy.isF64()) {
            out = LLVM::BitcastOp::create(rewriter, loc, rewriter.getF64Type(), word);
        } else if (resTy.isInteger(32)) {
            out = LLVM::TruncOp::create(rewriter, loc, rewriter.getI32Type(), word);
        } else if (!resTy.isInteger(64)) {
            return rewriter.notifyMatchFailure(op, "eco.hashed.value: result must be !eco.value, i64, f64 or i32");
        }
        rewriter.replaceOp(op, out);
        return success();
    }
};

/// The lowering of `eco.hashed.view`, which stores the low 32 bits of a hash in the hash slot of a new Custom and
/// returns the view of that object.
///
/// The object must have a hash slot, and must be fresh: no call that can collect may come between its construction and
/// this op. A stored 0 means that the hash is not computed yet. The view is a pointer derived from the object's, so if
/// the object's word carries a constructor tag, the view carries it too.
struct HashedViewOpLowering : public OpConversionPattern<HashedViewOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(HashedViewOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type i64Ty = rewriter.getI64Type();
        auto c64 = [&](int64_t v) {
            return LLVM::ConstantOp::create(rewriter, loc, i64Ty, rewriter.getI64IntegerAttr(v)).getResult();
        };
        Value obj = adaptor.getObject();
        // The object is fresh, so it is written without `inlineResolvedBase`. The slot is the word after the
        // header.size field words and the header.unboxed (`k`) extension kind words, which start at byte 16.
        Value base = valuehash::maskWord(rewriter, loc, obj, (1ULL << 43) - 1);
        Value header = LLVM::LoadOp::create(rewriter, loc, i64Ty, base, 8).getResult();
        Value size = LLVM::LShrOp::create(rewriter, loc, header, c64(32));
        Value k = LLVM::AndOp::create(rewriter, loc, LLVM::LShrOp::create(rewriter, loc, header, c64(10)), c64(63));
        Value off = LLVM::AddOp::create(rewriter, loc,
            LLVM::ShlOp::create(rewriter, loc, LLVM::AddOp::create(rewriter, loc, size, k), c64(3)), c64(16));
        Value slot = LLVM::GEPOp::create(rewriter, loc, base.getType(), rewriter.getI8Type(), base, ValueRange{off});
        Value hash = LLVM::AndOp::create(rewriter, loc, adaptor.getHash(), c64(0xFFFFFFFFLL));
        LLVM::StoreOp::create(rewriter, loc, hash, slot, 8);
        Value view = LLVM::GEPOp::create(rewriter, loc, obj.getType(), rewriter.getI8Type(), obj,
                                         ValueRange{c64(static_cast<int64_t>(1ULL << valuehash::kViewBit))});
        rewriter.replaceOp(op, view);
        return success();
    }
};

/// The lowering of `eco.hash.finish`, which turns the running state into the hash (`valuehash::finish`).
struct HashFinishOpLowering : public OpConversionPattern<HashFinishOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(HashFinishOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        rewriter.replaceOp(op, valuehash::finish(rewriter, loc, valuehash::lo32(rewriter, loc, adaptor.getState())));
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Bit Counts and Bitwise Operations
//===----------------------------------------------------------------------===//

/// The lowering of `eco.int.bitmap_index` to a population count of the bitmap's bits below `index & 31`:
/// `ctpop(bitmap & ((1 << (index & 31)) - 1))`. The mask is below 2^31, so it also clears bits 32-63.
struct IntBitmapIndexOpLowering : public OpConversionPattern<IntBitmapIndexOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntBitmapIndexOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type i64Ty = rewriter.getI64Type();
        Value c31 = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 31);
        Value one = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 1);
        Value idx = arith::AndIOp::create(rewriter, loc, adaptor.getIndex(), c31);
        Value bit = arith::ShLIOp::create(rewriter, loc, one, idx);
        Value mask = arith::SubIOp::create(rewriter, loc, bit, one);
        Value below = arith::AndIOp::create(rewriter, loc, adaptor.getBitmap(), mask);
        rewriter.replaceOpWithNewOp<LLVM::CtPopOp>(op, i64Ty, below);
        return success();
    }
};

/// The lowering of `eco.int.popcount32` to `ctpop(value & 0xFFFFFFFF)`.
struct IntPopCount32OpLowering : public OpConversionPattern<IntPopCount32Op> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntPopCount32Op op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Location loc = op.getLoc();
        Type i64Ty = rewriter.getI64Type();
        Value low = arith::ConstantIntOp::create(rewriter, loc, i64Ty, 0xFFFFFFFFll);
        Value masked = arith::AndIOp::create(rewriter, loc, adaptor.getValue(), low);
        rewriter.replaceOpWithNewOp<LLVM::CtPopOp>(op, i64Ty, masked);
        return success();
    }
};

/// The lowering of `Bitwise.and` to `arith.andi`.
struct IntAndOpLowering : public OpConversionPattern<IntAndOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntAndOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AndIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of `Bitwise.or` to `arith.ori`.
struct IntOrOpLowering : public OpConversionPattern<IntOrOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntOrOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::OrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of `Bitwise.xor` to `arith.xori`.
struct IntXorOpLowering : public OpConversionPattern<IntXorOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntXorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::XOrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of `Bitwise.complement` to an exclusive or with all bits set.
struct IntComplementOpLowering : public OpConversionPattern<IntComplementOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntComplementOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto allOnes = arith::ConstantIntOp::create(rewriter, loc, -1, /*width=*/64);
        rewriter.replaceOpWithNewOp<arith::XOrIOp>(op, adaptor.getValue(), allOnes);
        return success();
    }
};

/// Returns `amount & 63`, the shift count modulo 64; a negative count wraps too. A shift of an i64 by 64 or more
/// gives poison, so every Elm shift lowered here takes its count through this function.
static Value shiftAmountMod64(ConversionPatternRewriter &rewriter, Location loc,
                              Value amount) {
    auto mask = arith::ConstantIntOp::create(rewriter, loc, 63, /*width=*/64);
    return arith::AndIOp::create(rewriter, loc, amount, mask);
}

/// The lowering of `eco.int.shl` to a left shift by the count modulo 64.
struct IntShiftLeftOpLowering : public OpConversionPattern<IntShiftLeftOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntShiftLeftOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::ShLIOp>(op, adaptor.getValue(),
            shiftAmountMod64(rewriter, op.getLoc(), adaptor.getAmount()));
        return success();
    }
};

/// The lowering of `eco.int.shr` to an arithmetic (sign-filling) right shift by the count modulo 64.
struct IntShiftRightOpLowering : public OpConversionPattern<IntShiftRightOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntShiftRightOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::ShRSIOp>(op, adaptor.getValue(),
            shiftAmountMod64(rewriter, op.getLoc(), adaptor.getAmount()));
        return success();
    }
};

/// The lowering of `eco.int.shru` to a logical (zero-filling) right shift by the count modulo 64.
struct IntShiftRightZfOpLowering : public OpConversionPattern<IntShiftRightZfOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntShiftRightZfOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::ShRUIOp>(op, adaptor.getValue(),
            shiftAmountMod64(rewriter, op.getLoc(), adaptor.getAmount()));
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Boolean Operations
//===----------------------------------------------------------------------===//

/// The lowering of Bool `not` to an exclusive or with 1.
struct BoolNotOpLowering : public OpConversionPattern<BoolNotOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolNotOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto one = arith::ConstantIntOp::create(rewriter, loc, 1, /*width=*/1);
        rewriter.replaceOpWithNewOp<arith::XOrIOp>(op, adaptor.getValue(), one);
        return success();
    }
};

/// The lowering of Bool `&&` on i1 values to `arith.andi`; both operands are already evaluated.
struct BoolAndOpLowering : public OpConversionPattern<BoolAndOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolAndOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AndIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Bool `||` on i1 values to `arith.ori`; both operands are already evaluated.
struct BoolOrOpLowering : public OpConversionPattern<BoolOrOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolOrOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::OrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Bool `xor` to `arith.xori`.
struct BoolXorOpLowering : public OpConversionPattern<BoolXorOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolXorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::XOrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Character Operations
//===----------------------------------------------------------------------===//

/// The lowering of `Char.toCode` to the code point, zero-extended from i32 to i64.
struct CharToIntOpLowering : public OpConversionPattern<CharToIntOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharToIntOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto i64Ty = IntegerType::get(rewriter.getContext(), 64);
        rewriter.replaceOpWithNewOp<arith::ExtUIOp>(op, i64Ty, adaptor.getValue());
        return success();
    }
};

/// The lowering of `Char.fromCode` to a truncation of the Int to i32 when it is in 0..0x10FFFF (surrogates included),
/// and to U+FFFD otherwise.
struct CharFromIntOpLowering : public OpConversionPattern<CharFromIntOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharFromIntOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto charTy = eco::getEcoCharType(rewriter.getContext());

        Value input = adaptor.getValue();

        // One unsigned compare checks both ends: a negative Int is a huge unsigned value.
        Value limit = arith::ConstantIntOp::create(rewriter, loc, 0x110000, /*width=*/64);
        Value inRange = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::ult, input, limit);
        Value truncated = arith::TruncIOp::create(rewriter, loc, charTy, input);
        Value replacement =
            arith::ConstantIntOp::create(rewriter, loc, 0xFFFD, /*width=*/eco::kEcoCharBits);
        rewriter.replaceOpWithNewOp<arith::SelectOp>(op, inRange, truncated, replacement);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Char Comparisons
//===----------------------------------------------------------------------===//

/// The lowering of Char `<` to an unsigned comparison of the code points.
struct CharLtOpLowering : public OpConversionPattern<CharLtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharLtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::ult,
            adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Char `<=` to an unsigned comparison of the code points.
struct CharLeOpLowering : public OpConversionPattern<CharLeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharLeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::ule,
            adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Char `>` to an unsigned comparison of the code points.
struct CharGtOpLowering : public OpConversionPattern<CharGtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharGtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::ugt,
            adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Char `>=` to an unsigned comparison of the code points.
struct CharGeOpLowering : public OpConversionPattern<CharGeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharGeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::uge,
            adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Char `==` to an integer equality comparison.
struct CharEqOpLowering : public OpConversionPattern<CharEqOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharEqOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::eq, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/// The lowering of Char `/=` to an integer inequality comparison.
struct CharNeOpLowering : public OpConversionPattern<CharNeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharNeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::CmpIOp>(
            op, arith::CmpIPredicate::ne, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Comparison to an Order, and comparison and equality of values and Strings
//===----------------------------------------------------------------------===//

namespace {

/// Returns whether an `Order` is chosen by one call to `eco_order_from_sign`. It is true unless the environment
/// variable `ECO_ORDER_FROM_SIGN` is exactly `0`, and is read once per process.
static bool orderFromSignEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_ORDER_FROM_SIGN");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns the `Order` value for a comparison whose results are the i1 values `isLt` and `isGt`: `LT` when `isLt`
/// holds, else `GT` when `isGt` holds, else `EQ`.
///
/// By default the two flags become a sign of -1, 0 or 1 in an i64, and one call to `eco_order_from_sign` returns the
/// value. When `orderFromSignEnabled` is false, the three `Order` values are fetched by three runtime calls and
/// selected between.
static Value emitOrderSelect(Location loc, Value isLt, Value isGt,
                              const EcoRuntime &runtime,
                              ConversionPatternRewriter &rewriter) {
    if (orderFromSignEnabled()) {
        auto i64Ty = rewriter.getIntegerType(64);
        Value neg1 = LLVM::ConstantOp::create(rewriter,
            loc, i64Ty, rewriter.getI64IntegerAttr(-1));
        Value zero = LLVM::ConstantOp::create(rewriter,
            loc, i64Ty, rewriter.getI64IntegerAttr(0));
        Value one = LLVM::ConstantOp::create(rewriter,
            loc, i64Ty, rewriter.getI64IntegerAttr(1));
        Value gtOrEq = LLVM::SelectOp::create(rewriter, loc, isGt, one, zero);
        Value sign = LLVM::SelectOp::create(rewriter, loc, isLt, neg1, gtOrEq);
        auto fn = runtime.getOrCreateOrderFromSign(rewriter);
        return LLVM::CallOp::create(rewriter, loc, fn, ValueRange{sign})
            .getResult();
    }
    auto ltFn = runtime.getOrCreateGetOrderLT(rewriter);
    auto eqFn = runtime.getOrCreateGetOrderEQ(rewriter);
    auto gtFn = runtime.getOrCreateGetOrderGT(rewriter);
    Value lt = LLVM::CallOp::create(rewriter, loc, ltFn, ValueRange{}).getResult();
    Value eq = LLVM::CallOp::create(rewriter, loc, eqFn, ValueRange{}).getResult();
    Value gt = LLVM::CallOp::create(rewriter, loc, gtFn, ValueRange{}).getResult();
    Value gtOrEq = LLVM::SelectOp::create(rewriter, loc, isGt, gt, eq);
    return LLVM::SelectOp::create(rewriter, loc, isLt, lt, gtOrEq);
}

} // namespace

/// The lowering of `eco.int.cmp_order` to signed comparisons and `emitOrderSelect`.
struct IntCmpOrderOpLowering : public OpConversionPattern<IntCmpOrderOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    IntCmpOrderOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                          const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(IntCmpOrderOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value isLt = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::slt, adaptor.getLhs(), adaptor.getRhs());
        Value isGt = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::sgt, adaptor.getLhs(), adaptor.getRhs());
        rewriter.replaceOp(op, emitOrderSelect(loc, isLt, isGt, runtime, rewriter));
        return success();
    }
};

/// The lowering of `eco.float.cmp_order`, `compare` on two Floats, to comparisons and `emitOrderSelect`.
///
/// The order is total: NaN equals NaN and is above every number, and -0 equals +0. `LT` is `a < b`, or `b` NaN and
/// `a` not. `GT` is `a > b`, or `a` NaN and `b` not. `EQ` is the rest. The `EcoCompareCaseRewrite` pass makes the
/// same tests, and the two must change together.
struct FloatCmpOrderOpLowering : public OpConversionPattern<FloatCmpOrderOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FloatCmpOrderOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(FloatCmpOrderOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value a = adaptor.getLhs(), b = adaptor.getRhs();
        auto cmp = [&](arith::CmpFPredicate p, Value x, Value y) -> Value {
            return arith::CmpFOp::create(rewriter, loc, p, x, y);
        };
        Value aNaN = cmp(arith::CmpFPredicate::UNO, a, a);
        Value bNaN = cmp(arith::CmpFPredicate::UNO, b, b);
        Value aNum = cmp(arith::CmpFPredicate::ORD, a, a);
        Value bNum = cmp(arith::CmpFPredicate::ORD, b, b);
        Value isLt = arith::OrIOp::create(rewriter,
            loc, cmp(arith::CmpFPredicate::OLT, a, b), arith::AndIOp::create(rewriter, loc, bNaN, aNum));
        Value isGt = arith::OrIOp::create(rewriter,
            loc, cmp(arith::CmpFPredicate::OGT, a, b), arith::AndIOp::create(rewriter, loc, aNaN, bNum));
        rewriter.replaceOp(op, emitOrderSelect(loc, isLt, isGt, runtime, rewriter));
        return success();
    }
};

/// The lowering of `eco.char.cmp_order` to unsigned comparisons of the code points and `emitOrderSelect`.
struct CharCmpOrderOpLowering : public OpConversionPattern<CharCmpOrderOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    CharCmpOrderOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                           const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(CharCmpOrderOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value lhs = adaptor.getLhs();
        Value rhs = adaptor.getRhs();
        Value isLt = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::ult, lhs, rhs);
        Value isGt = arith::CmpIOp::create(rewriter,
            loc, arith::CmpIPredicate::ugt, lhs, rhs);
        rewriter.replaceOp(op, emitOrderSelect(loc, isLt, isGt, runtime, rewriter));
        return success();
    }
};

/// The lowering of `eco.string.cmp_order` to one call to `eco_string_cmp_order`, which compares the strings and
/// returns the `Order` value. `emitOrderSelect` is not used, because it would add a second call.
struct StringCmpOrderOpLowering : public OpConversionPattern<StringCmpOrderOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    StringCmpOrderOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                             const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringCmpOrderOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateStringCmpOrder(rewriter);
        rewriter.replaceOpWithNewOp<LLVM::CallOp>(
            op, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()});
        return success();
    }
};

/// The lowering of `eco.value.eq` to a call to the backend marker `__eco_value_eq`, which the backend replaces before
/// RS4GC, LLVM's statepoint pass, with code that decides equality.
///
/// It is a marker because that code needs new blocks, and the op may be inside a single-block scf region, where a
/// pattern cannot add any.
struct ValueEqOpLowering : public OpConversionPattern<ValueEqOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    ValueEqOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                      const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ValueEqOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateValueEqMarker(rewriter);
        rewriter.replaceOpWithNewOp<LLVM::CallOp>(
            op, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()});
        return success();
    }
};

/// The lowering of `eco.string.cmp3` to a call to `eco_string_cmp3`, whose i64 result has the sign of the comparison;
/// its magnitude means nothing.
struct StringCmp3OpLowering : public OpConversionPattern<StringCmp3Op> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    StringCmp3OpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                         const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringCmp3Op op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateStringCmp3(rewriter);
        rewriter.replaceOpWithNewOp<LLVM::CallOp>(
            op, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()});
        return success();
    }
};

/// The lowering of `eco.string.eq` to a call to `eco_string_eq`, whose i64 result is non-zero when the Strings are
/// equal, and a test of that result against 0.
struct StringEqOpLowering : public OpConversionPattern<StringEqOp> {
    /// The module's runtime declarations. Not owned; they must outlive this pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    StringEqOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx, const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringEqOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto fn = runtime.getOrCreateStringEq(rewriter);
        Value r = LLVM::CallOp::create(rewriter, loc, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()}).getResult();
        Value zero = LLVM::ConstantOp::create(rewriter, loc, rewriter.getI64Type(), 0);
        rewriter.replaceOpWithNewOp<LLVM::ICmpOp>(op, LLVM::ICmpPredicate::ne, r, zero);
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoArithPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns) {

    auto *ctx = patterns.getContext();

    patterns.add<
        // Integer arithmetic
        IntAddOpLowering,
        IntSubOpLowering,
        IntMulOpLowering,
        IntDivOpLowering,
        IntModByOpLowering,
        IntRemainderByOpLowering,
        IntNegateOpLowering,
        IntAbsOpLowering,
        // Float arithmetic (basic)
        FloatAddOpLowering,
        FloatSubOpLowering,
        FloatMulOpLowering,
        FloatDivOpLowering,
        FloatNegateOpLowering,
        FloatAbsOpLowering,
        FloatPowOpLowering,
        FloatSqrtOpLowering,
        FloatSinOpLowering,
        FloatCosOpLowering,
        FloatTanOpLowering,
        FloatLogOpLowering,
        FloatIsNaNOpLowering,
        FloatIsInfiniteOpLowering,
        // Type conversions
        IntToFloatOpLowering,
        FloatRoundOpLowering,
        FloatFloorOpLowering,
        FloatCeilingOpLowering,
        FloatTruncateOpLowering,
        // Integer comparisons
        IntLtOpLowering,
        IntLeOpLowering,
        IntGtOpLowering,
        IntGeOpLowering,
        IntEqOpLowering,
        IntNeOpLowering,
        // Float comparisons
        FloatLtOpLowering,
        FloatLeOpLowering,
        FloatGtOpLowering,
        FloatGeOpLowering,
        FloatEqOpLowering,
        FloatNeOpLowering,
        // Min/Max
        IntMinOpLowering,
        IntMaxOpLowering,
        FloatMinOpLowering,
        FloatMaxOpLowering,
        // Hash finish, bit counts and bitwise
        HashFinishOpLowering,
        IntBitmapIndexOpLowering,
        IntPopCount32OpLowering,
        IntAndOpLowering,
        IntOrOpLowering,
        IntXorOpLowering,
        IntComplementOpLowering,
        IntShiftLeftOpLowering,
        IntShiftRightOpLowering,
        IntShiftRightZfOpLowering,
        // Boolean
        BoolNotOpLowering,
        BoolAndOpLowering,
        BoolOrOpLowering,
        BoolXorOpLowering,
        // Character
        CharToIntOpLowering,
        CharFromIntOpLowering,
        CharLtOpLowering,
        CharLeOpLowering,
        CharGtOpLowering,
        CharGeOpLowering,
        CharEqOpLowering,
        CharNeOpLowering
    >(typeConverter, ctx);
}

void eco::detail::populateEcoArithPatternsWithRuntime(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<IntPowOpLowering>(typeConverter, ctx, runtime);
    patterns.add<HashOpLowering>(typeConverter, ctx, runtime);
    patterns.add<HashMixOpLowering>(typeConverter, ctx, runtime);
    patterns.add<HashWalkOpLowering>(typeConverter, ctx, runtime);
    patterns.add<HashedValueOpLowering>(typeConverter, ctx, runtime);
    patterns.add<HashedViewOpLowering>(typeConverter, ctx);
    patterns.add<FloatAsinOpLowering>(typeConverter, ctx, runtime);
    patterns.add<FloatAcosOpLowering>(typeConverter, ctx, runtime);
    patterns.add<FloatAtanOpLowering>(typeConverter, ctx, runtime);
    patterns.add<FloatAtan2OpLowering>(typeConverter, ctx, runtime);
    patterns.add<IntCmpOrderOpLowering>(typeConverter, ctx, runtime);
    patterns.add<FloatCmpOrderOpLowering>(typeConverter, ctx, runtime);
    patterns.add<CharCmpOrderOpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringCmpOrderOpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringCmp3OpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringEqOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ValueEqOpLowering>(typeConverter, ctx, runtime);
}
