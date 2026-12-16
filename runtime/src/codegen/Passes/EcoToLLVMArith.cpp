//===- EcoToLLVMArith.cpp - Arithmetic lowering patterns ------------------===//
//
// Elm's scalar operations are mostly single machine instructions, and this file turns the eco
// dialect's scalar operations into those instructions, as conversion patterns of the `eco-to-llvm`
// pass.
//
// A scalar here is an unboxed Int (i64), Float (f64), Char (i32, a code point) or Bool (i1).
// Most operations become one arith or LLVM dialect op. The patterns that do more exist because the
// Elm operation is defined where the LLVM instruction is not, or means something different:
//
// - Integer division and remainder are total (CGEN_084). LLVM's `sdiv` and `srem` are undefined for
//   a divisor of 0 and for the minimum Int divided by -1, so a divisor of 0 or -1 is replaced by 1
//   before the instruction and the result is chosen afterwards. `modBy` is floored division modulo:
//   a non-zero result takes the sign of the modulus, where `srem`'s takes the sign of the dividend.
// - A shift count is taken modulo 64 (CGEN_085), because an LLVM shift by 64 or more is poison.
// - Chars are ordered by unsigned comparison of their code points, and an Int outside 0..0x10FFFF
//   converted to a Char becomes U+FFFD.
// - Float comparisons use ordered predicates, so each one is false when either operand is NaN.
//
// The comparisons that produce an Elm `Order` (`LT`, `EQ` or `GT`) return a boxed `!eco.value`. For
// Int, Float and Char the comparison is done inline and a runtime function only supplies the
// `Order` value (CGEN_075); for String one runtime function compares and returns it.
// `eco.value.eq` becomes a call to the `__eco_value_eq` marker, a declaration with no definition
// that the backend later replaces with inline code (CGEN_076).
//
// The patterns are added by `populateEcoArithPatterns`, and those that call a runtime function by
// `populateEcoArithPatternsWithRuntime`. Every runtime function they call is declared gc-leaf by
// `EcoRuntime`.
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

/**
 * Lowers `eco.int.add` to a wrapping 64-bit `arith.addi`.
 */
struct IntAddOpLowering : public OpConversionPattern<IntAddOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntAddOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AddIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers `eco.int.sub` to a wrapping 64-bit `arith.subi`.
 */
struct IntSubOpLowering : public OpConversionPattern<IntSubOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntSubOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::SubIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers `eco.int.mul` to a wrapping 64-bit `arith.muli`.
 */
struct IntMulOpLowering : public OpConversionPattern<IntMulOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMulOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MulIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Int division `//`, which truncates toward zero and is total: `x // 0` is 0 and `x // -1` is
 * the wrapping negation of `x`, so the minimum Int divided by -1 is the minimum Int (CGEN_084).
 */
struct IntDivOpLowering : public OpConversionPattern<IntDivOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntDivOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value lhs = adaptor.getLhs();
        Value rhs = adaptor.getRhs();

        // `sdiv` by 0, or of the minimum Int by -1, is undefined, so a divisor in {-1, 0} (tested with
        // one unsigned compare, rhs + 1 <=u 1) divides by 1 instead, and the result is rhs * lhs,
        // which is 0 or the wrapping negation.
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

/**
 * Lowers `modBy`, the floored remainder: `modBy 3 (-5)` is 1 where `srem` gives -2. A modulus of 0
 * or -1 gives 0 (CGEN_084).
 */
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

        // `srem` by 0, or of the minimum Int by -1, is undefined, so a modulus in {-1, 0} (m + 1 <=u 1)
        // is replaced by 1. The floored remainder by 1 is 0 for every x, so no final select is needed.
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

/**
 * Lowers `remainderBy`, the truncated remainder, which takes the sign of the dividend. A divisor
 * of 0 or -1 gives 0 (CGEN_084).
 */
struct IntRemainderByOpLowering : public OpConversionPattern<IntRemainderByOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntRemainderByOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        Value divisor = adaptor.getDivisor();
        Value x = adaptor.getX();

        // `srem` by 0, or of the minimum Int by -1, is undefined, so a divisor in {-1, 0} (d + 1 <=u 1)
        // is replaced by 1, whose remainder is 0 for every x.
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

/**
 * Lowers Int negation to `0 - x`, which wraps for the minimum Int.
 */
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

/**
 * Lowers Int `abs` to a select of `x` and `0 - x`; the minimum Int is returned unchanged.
 */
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

/**
 * Lowers Int `^` to a call to the runtime function `eco_int_pow`.
 */
struct IntPowOpLowering : public OpConversionPattern<IntPowOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers Float addition to `arith.addf`.
 */
struct FloatAddOpLowering : public OpConversionPattern<FloatAddOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatAddOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AddFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float subtraction to `arith.subf`.
 */
struct FloatSubOpLowering : public OpConversionPattern<FloatSubOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSubOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::SubFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float multiplication to `arith.mulf`.
 */
struct FloatMulOpLowering : public OpConversionPattern<FloatMulOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatMulOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MulFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float division `/` to `arith.divf`; division by zero gives an infinity or NaN.
 */
struct FloatDivOpLowering : public OpConversionPattern<FloatDivOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatDivOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::DivFOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float negation to `llvm.fneg`.
 */
struct FloatNegateOpLowering : public OpConversionPattern<FloatNegateOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatNegateOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::NegFOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers Float `abs` to `llvm.intr.fabs`.
 */
struct FloatAbsOpLowering : public OpConversionPattern<FloatAbsOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatAbsOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::FAbsOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers Float `^` to `llvm.intr.pow`.
 */
struct FloatPowOpLowering : public OpConversionPattern<FloatPowOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatPowOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::PowOp>(op, adaptor.getBase(), adaptor.getExp());
        return success();
    }
};

/**
 * Lowers `sqrt` to `llvm.intr.sqrt`.
 */
struct FloatSqrtOpLowering : public OpConversionPattern<FloatSqrtOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSqrtOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::SqrtOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers `sin` to `llvm.intr.sin`.
 */
struct FloatSinOpLowering : public OpConversionPattern<FloatSinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatSinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::SinOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers `cos` to `llvm.intr.cos`.
 */
struct FloatCosOpLowering : public OpConversionPattern<FloatCosOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatCosOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::CosOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers `tan` to `sin x / cos x`, computed with the LLVM sine and cosine intrinsics.
 */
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

/**
 * Lowers `asin` to a call to the C library function `asin`.
 */
struct FloatAsinOpLowering : public OpConversionPattern<FloatAsinOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `acos` to a call to the C library function `acos`.
 */
struct FloatAcosOpLowering : public OpConversionPattern<FloatAcosOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `atan` to a call to the C library function `atan`.
 */
struct FloatAtanOpLowering : public OpConversionPattern<FloatAtanOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `atan2 y x` to a call to the C library function `atan2(y, x)`.
 */
struct FloatAtan2OpLowering : public OpConversionPattern<FloatAtan2Op> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers the natural logarithm to `llvm.intr.log`.
 */
struct FloatLogOpLowering : public OpConversionPattern<FloatLogOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatLogOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::LogOp>(op, adaptor.getValue());
        return success();
    }
};

/**
 * Lowers `isNaN` to an unordered self-comparison, which is true only for NaN.
 */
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

/**
 * Lowers `isInfinite` to a test that the absolute value equals positive infinity.
 */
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

/**
 * Lowers `toFloat` to a signed integer-to-float conversion.
 */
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

/**
 * Emits the saturating conversion of `x`, an f64, to i64 (CGEN_086): NaN gives 0, a value at or
 * above 2^63 gives INT64_MAX, a value below -2^63 gives INT64_MIN, and any other value is truncated
 * toward zero. `fptosi` alone is poison outside the Int range; `select` passes its poison on only
 * when it picks it, so it can be computed unconditionally.
 */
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

/**
 * Lowers `round` to JS `Math.round` (ties toward +infinity) followed by the saturating conversion to
 * Int (`emitSatFPToSI`).
 */
struct FloatRoundOpLowering : public OpConversionPattern<FloatRoundOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatRoundOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        // JS Math.round, which Elm's `round` is: floor(x), plus 1 when x - floor(x) >= 0.5, so ties go
        // toward +infinity (llvm.round ties away from zero). x - floor(x) is exact for a double.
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

/**
 * Lowers `floor` to `llvm.intr.floor` and the saturating conversion to Int (`emitSatFPToSI`).
 */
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

/**
 * Lowers `ceiling` to `llvm.intr.ceil` and the saturating conversion to Int (`emitSatFPToSI`).
 */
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

/**
 * Lowers `truncate` to the saturating float-to-Int conversion (`emitSatFPToSI`), which rounds toward zero.
 */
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

/**
 * Lowers Int `<` to a signed comparison.
 */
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

/**
 * Lowers Int `<=` to a signed comparison.
 */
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

/**
 * Lowers Int `>` to a signed comparison.
 */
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

/**
 * Lowers Int `>=` to a signed comparison.
 */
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

/**
 * Lowers Int `==` to an integer equality comparison.
 */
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

/**
 * Lowers Int `/=` to an integer inequality comparison.
 */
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

/**
 * Lowers Float `<` to the ordered comparison `olt`.
 */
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

/**
 * Lowers Float `<=` to the ordered comparison `ole`.
 */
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

/**
 * Lowers Float `>` to the ordered comparison `ogt`.
 */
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

/**
 * Lowers Float `>=` to the ordered comparison `oge`.
 */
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

/**
 * Lowers Float `==` to the ordered comparison `oeq`.
 */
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

/**
 * Lowers Float `/=` to the unordered comparison `une`, which is true when either operand is NaN: the
 * negation of `==`, as IEEE 754 defines not-equal and Elm (JS `!==`) behaves.
 */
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

/**
 * Lowers Int `min` to a signed minimum.
 */
struct IntMinOpLowering : public OpConversionPattern<IntMinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MinSIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Int `max` to a signed maximum.
 */
struct IntMaxOpLowering : public OpConversionPattern<IntMaxOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntMaxOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::MaxSIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float `min` to `llvm.intr.minimum`, IEEE 754-2019 minimum (CGEN_086): NaN in either
 * operand gives NaN, and -0 is below +0.
 */
struct FloatMinOpLowering : public OpConversionPattern<FloatMinOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(FloatMinOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<LLVM::MinimumOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Float `max` to `llvm.intr.maximum`, IEEE 754-2019 maximum (CGEN_086): NaN in either
 * operand gives NaN, and +0 is above -0.
 */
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
// Bitwise Operations
//===----------------------------------------------------------------------===//

// The value hash's inline arithmetic (design_docs/theory/runtime/value-hash.md, which
// runtime/src/allocator/ValueHash.cpp implements): a 32-bit FNV-1a state, the walker's markers, and
// fmix32 with 0 mapped to 1. Shared by the lowerings of `eco.hash`, `eco.hash.mix` and
// `eco.hash.finish`.
namespace valuehash {

constexpr uint32_t kOffset = 2166136261u, kPrime = 16777619u;
constexpr uint32_t kInt = 1, kFloat = 2, kChar = 3, kConst = 6;

Value c32(OpBuilder &b, Location loc, uint32_t x) {
    return arith::ConstantIntOp::create(b, loc, b.getI32Type(), static_cast<int64_t>(x)).getResult();
}

Value mix(OpBuilder &b, Location loc, Value h, Value x) {
    return arith::MulIOp::create(b, loc, arith::XOrIOp::create(b, loc, h, x), c32(b, loc, kPrime)).getResult();
}

Value lo32(OpBuilder &b, Location loc, Value x64) {
    return arith::TruncIOp::create(b, loc, b.getI32Type(), x64).getResult();
}

Value hi32(OpBuilder &b, Location loc, Value x64) {
    Value sh = arith::ShRUIOp::create(b, loc, x64, arith::ConstantIntOp::create(b, loc, b.getI64Type(), 32));
    return lo32(b, loc, sh);
}

// The walker's step for an unboxed primitive of `kind` (`int` i64, `float` f64, `char` i32, `bool` i1)
// applied to the state `h` (i32): its marker, then its words.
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
    // A Bool is the True or False constant word (0x5 or 0x4): `kConst`, then the word's halves.
    Value word = arith::SelectOp::create(b, loc, v, c32(b, loc, 5), c32(b, loc, 4));
    return mix(b, loc, mix(b, loc, mix(b, loc, h, c32(b, loc, kConst)), word), c32(b, loc, 0));
}

// fmix32 of `h` (i32), 0 mapped to 1, zero-extended to i64.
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

constexpr uint32_t kHashed = 18;

// An ElmHashed's fields (Heap.hpp, HEAP_089), which `eco.hash`, `eco.hash.mix` of kind `hashed` and
// `eco.hashed.value` read inline.
constexpr int64_t kHashedHashOffset = 8, kHashedValueOffset = 16;
static_assert(offsetof(Elm::ElmHashed, hash) == kHashedHashOffset, "ElmHashed.hash moved");
static_assert(offsetof(Elm::ElmHashed, value) == kHashedValueOffset, "ElmHashed.value moved");

// A Hashed is a wrapper (an ElmHashed) or a view (HEAP_091): its value's word with bit 53 set, referring to a
// Custom or Record that ends in a hash slot (HEAP_090). Both are read without a branch: the address is the
// word's low 43 bits either way, and bit 53 selects between the two offsets or values.
constexpr int64_t kViewBit = 53;

// Returns whether the Hashed `hptr` is a view: bit 53 of its word, a bit test (REP_LLVM_001(d)).
Value isView(OpBuilder &b, Location loc, Value hptr) {
    Type i64Ty = b.getI64Type();
    Value bits = valueToI64(b, loc, hptr);
    Value bit = LLVM::AndOp::create(b, loc, LLVM::LShrOp::create(b, loc, bits,
        LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(kViewBit))),
        LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(1)));
    return LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::ne, bit,
                                LLVM::ConstantOp::create(b, loc, i64Ty, b.getI64IntegerAttr(0)));
}

// Returns `hptr` with its word masked by `mask` (`llvm.ptrmask`), a pointer derived from it.
Value maskWord(OpBuilder &b, Location loc, Value hptr, uint64_t mask) {
    Value m = LLVM::ConstantOp::create(b, loc, b.getI64Type(), b.getI64IntegerAttr(static_cast<int64_t>(mask)));
    return LLVM::PtrMaskOp::create(b, loc, hptr.getType(), hptr, m);
}

// Returns the object of the Hashed `hptr` (a heap word, never a constant) through the forwarding check
// (HEAP_030): its word's low 43 bits, without a view's bit 53 or a viewed tagged word's bits 43-52.
Value hashedObject(OpBuilder &b, Location loc, Value hptr, const EcoRuntime &runtime) {
    return inlineResolvedBase(b, loc, maskWord(b, loc, hptr, (1ULL << 43) - 1), runtime);
}

// Returns the stored hash (u32) of the Hashed `hptr`: the `__eco_hashed_hash_inline` marker, which
// EcoBackend expands (expandHashedHashMarkers) to a wrapper's u32 at byte 8 or a Custom or Record view's slot
// at byte 16 + 8 * (header.size + header.unboxed) (HEAP_090), loaded inline through the forwarding check,
// and a call of `eco_hashed_view_hash` for a String view. A marker, not an MLIR diamond, because the read
// may sit inside a single-block scf region.
Value loadHashedHash(OpBuilder &b, Location loc, Value hptr, const EcoRuntime &runtime) {
    return LLVM::CallOp::create(b, loc, runtime.getOrCreateHashedHashInlineMarker(b), ValueRange{hptr})
        .getResult();
}

// Returns the value of the Hashed `hptr`, boxed: a view's word without bit 53, or a wrapper's `value` slot. The
// load at byte 16 is in bounds for a view too (a slotted object has at least one field and the slot), and its
// result is then not used.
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

bool inlineEnabled() {
    static const bool on = [] {
        const char *v = std::getenv("ECO_HASH_INLINE");
        return !(v != nullptr && std::string(v) == "0");
    }();
    return on;
}

} // namespace valuehash

/**
 * Lowers `eco.hash` (plans/seq-data-structures-performance.md D1).
 *
 * An Int, Float, Char or Bool operand is hashed inline exactly as the runtime walker hashes the value
 * (`valuehash`). A Hashed (kind `hashed`, HEAP_089) is its stored hash, loaded inline. A String calls
 * `eco_hash_string`, any other value `eco_hash_value`. With
 * ECO_HASH_INLINE=0 in the environment at lowering time every kind calls the runtime (`eco_hash_i64`
 * etc.) instead: the switch the HashIdentity tests use to compare the inline code with the walker.
 */
struct HashOpLowering : public OpConversionPattern<HashOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
            // A Hashed on its own hashes as its stored hash (HEAP_089), already in [1, 2^32).
            Value h = valuehash::loadHashedHash(rewriter, loc, v, runtime);
            rewriter.replaceOpWithNewOp<arith::ExtUIOp>(op, i64Ty, h);
            return success();
        }
        if (!valuehash::inlineEnabled()) {
            if (kind == "int") rewriter.replaceOp(op, call(runtime.getOrCreateHashI64(rewriter), v));
            else if (kind == "float") rewriter.replaceOp(op, call(runtime.getOrCreateHashF64(rewriter), v));
            else if (kind == "char") rewriter.replaceOp(op, call(runtime.getOrCreateHashChar(rewriter), v));
            else {
                // A Bool is the True or False constant word (0x5 or 0x4), boxed.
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

/**
 * Lowers `eco.hash.mix` (D2): the walker's step for one field applied to the running state, inline for
 * an Int, Float, Char or Bool, through `eco_hash_mix_string` for a String, from the stored hash for a
 * Hashed (kind `hashed`; through `eco_hash_walk` with ECO_HASH_INLINE=0); a bare marker for kind
 * `marker`.
 */
struct HashMixOpLowering : public OpConversionPattern<HashMixOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
            // The walker's own step (`eco_hash_walk`), which ignores depth and items for a Hashed: the
            // reference the HashedIdentity tests compare the inline step with.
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
            // The True or False constant word (0x5 or 0x4), hashed as the walker hashes a constant:
            // `kConst`, then the word's halves. The word is compared with True rather than converted to
            // an integer, so no pointer becomes an i64 (REP_LLVM_001).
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
            // The walker's step for a nested Hashed: `kHashed`, then the stored hash; the value is not walked.
            Value stored = valuehash::loadHashedHash(rewriter, loc, adaptor.getValue(), runtime);
            h = valuehash::mix(rewriter, loc, valuehash::mix(rewriter, loc, h, valuehash::c32(rewriter, loc, valuehash::kHashed)), stored);
        }
        else
            h = valuehash::mixPrimitive(rewriter, loc, h, adaptor.getValue(), kind);
        rewriter.replaceOpWithNewOp<arith::ExtUIOp>(op, rewriter.getI64Type(), h);
        return success();
    }
};

/**
 * Lowers `eco.hash.walk` (D2) to `eco_hash_walk(state, items, value, depth)`, whose result packs the new
 * state in bits 0-31 and the items left (signed) in bits 32-63.
 */
struct HashWalkOpLowering : public OpConversionPattern<HashWalkOp> {
    // Declares the runtime function this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
        // `items` can be negative (a record uses one up after a field that took the last), so the shift
        // is arithmetic.
        Value items = arith::ShRSIOp::create(rewriter, loc, packed, c32);
        rewriter.replaceOp(op, ValueRange{state, items});
        return success();
    }
};

/**
 * Lowers `eco.hashed.value` (HEAP_089): the Hashed's `value` slot, one inline load through the forwarding
 * check.
 */
struct HashedValueOpLowering : public OpConversionPattern<HashedValueOp> {
    // Declares the forwarding-check marker this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
        // A Hashed Int, Float or Char: a wrapper whose value slot holds the primitive raw (HEAP_089).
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

/**
 * Lowers `eco.hashed.view` (HEAP_091, CGEN_097): stores the hash in the slot of the fresh hash-slotted object
 * (HEAP_090), at byte 16 + 8 * (header.size + header.unboxed), and returns the object's word with bit 53 set,
 * a pointer derived from it (as `eco.tag_word` makes one).
 */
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
        // Fresh (no collection since the construct), so no forwarding check; the tag bits are masked off.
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

/**
 * Lowers `eco.hash.finish` (D2): fmix32 of the running state, 0 mapped to 1.
 */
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

/**
 * Lowers `eco.int.bitmap_index` to a population count of the bitmap's bits below `index & 31`:
 * `ctpop(bitmap & ((1 << (index & 31)) - 1))`. The mask is below 2^31, so it also clears bits 32-63.
 * On x86-64-v3 LLVM selects `bzhi` and `popcnt`.
 */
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

/**
 * Lowers `eco.int.popcount32` to `ctpop(value & 0xFFFFFFFF)`.
 */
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

/**
 * Lowers `Bitwise.and` to `arith.andi`.
 */
struct IntAndOpLowering : public OpConversionPattern<IntAndOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntAndOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AndIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers `Bitwise.or` to `arith.ori`.
 */
struct IntOrOpLowering : public OpConversionPattern<IntOrOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntOrOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::OrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers `Bitwise.xor` to `arith.xori`.
 */
struct IntXorOpLowering : public OpConversionPattern<IntXorOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(IntXorOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::XOrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers `Bitwise.complement` to an exclusive or with all bits set.
 */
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

// Returns `amount & 63`, the shift count modulo 64, with negative counts wrapping too (CGEN_085). An
// LLVM shift by 64 or more is poison, so every shift here takes its count through this function.
static Value shiftAmountMod64(ConversionPatternRewriter &rewriter, Location loc,
                              Value amount) {
    auto mask = arith::ConstantIntOp::create(rewriter, loc, 63, /*width=*/64);
    return arith::AndIOp::create(rewriter, loc, amount, mask);
}

/**
 * Lowers `eco.int.shl` to a left shift by the count modulo 64.
 */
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

/**
 * Lowers `eco.int.shr` to an arithmetic (sign-filling) right shift by the count modulo 64.
 */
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

/**
 * Lowers `eco.int.shru` to a logical (zero-filling) right shift by the count modulo 64.
 */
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

/**
 * Lowers Bool `not` to an exclusive or with 1.
 */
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

/**
 * Lowers Bool `&&` on i1 values to `arith.andi`; both operands are already evaluated.
 */
struct BoolAndOpLowering : public OpConversionPattern<BoolAndOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolAndOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::AndIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Bool `||` on i1 values to `arith.ori`; both operands are already evaluated.
 */
struct BoolOrOpLowering : public OpConversionPattern<BoolOrOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(BoolOrOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        rewriter.replaceOpWithNewOp<arith::OrIOp>(op, adaptor.getLhs(), adaptor.getRhs());
        return success();
    }
};

/**
 * Lowers Bool `xor` to `arith.xori`.
 */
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

/**
 * Lowers `Char.toCode` to the code point, zero-extended from i32 to i64.
 */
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

/**
 * Lowers `Char.fromCode` to a truncation of the Int to i32 when it is in 0..0x10FFFF (surrogates
 * included), and to U+FFFD otherwise.
 */
struct CharFromIntOpLowering : public OpConversionPattern<CharFromIntOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(CharFromIntOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto charTy = eco::getEcoCharType(rewriter.getContext());

        Value input = adaptor.getValue();

        // One unsigned compare checks both ends: a negative Int is a huge
        // unsigned value.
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

/**
 * Lowers Char `<` to an unsigned comparison of the code points (KERN_008).
 */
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

/**
 * Lowers Char `<=` to an unsigned comparison of the code points.
 */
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

/**
 * Lowers Char `>` to an unsigned comparison of the code points.
 */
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

/**
 * Lowers Char `>=` to an unsigned comparison of the code points.
 */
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

/**
 * Lowers Char `==` to an integer equality comparison.
 */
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

/**
 * Lowers Char `/=` to an integer inequality comparison.
 */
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
// Compare-to-Order (Int/Float/Char/String)
//===----------------------------------------------------------------------===//

namespace {

// Returns whether an `Order` is chosen by one call to `eco_order_from_sign`. It is true unless
// `ECO_ORDER_FROM_SIGN` is exactly `0`; the variable is read once per process.
static bool orderFromSignEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_ORDER_FROM_SIGN");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

// Emits the `Order` value for a comparison whose results are `isLt` and `isGt`: `LT` when `isLt`
// holds, else `GT` when `isGt` holds, else `EQ`, so `isLt` wins if both hold.
//
// By default the two flags become a sign of -1, 0 or 1 in i64 and one call to `eco_order_from_sign`
// returns the value (CGEN_075). When `orderFromSignEnabled` is false, the three `Order` values are
// fetched by calls to `Eco_Runtime_getOrderLT`, `Eco_Runtime_getOrderEQ` and `Eco_Runtime_getOrderGT`
// and selected between.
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

/**
 * Lowers `eco.int.cmp_order` to signed comparisons and `emitOrderSelect`.
 */
struct IntCmpOrderOpLowering : public OpConversionPattern<IntCmpOrderOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `eco.float.cmp_order` to comparisons and `emitOrderSelect`, as Float's total order
 * (CGEN_086): NaN equals NaN and is above every number, -0 equals +0. LT is `a < b`, or `b` NaN and
 * `a` not; GT is `a > b`, or `a` NaN and `b` not; EQ is the rest (equal, or both NaN). These tests
 * are repeated in the `EcoCompareCaseRewrite` pass and must change with it.
 */
struct FloatCmpOrderOpLowering : public OpConversionPattern<FloatCmpOrderOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `eco.char.cmp_order` to unsigned comparisons of the code points and `emitOrderSelect`.
 */
struct CharCmpOrderOpLowering : public OpConversionPattern<CharCmpOrderOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

// String compares do not use emitOrderSelect: the comparison is already a runtime call, and having
// that call return the `Order` value as well needs no second call.
/**
 * Lowers `eco.string.cmp_order` to one call to `eco_string_cmp_order`, which compares the strings
 * and returns the `Order` value.
 */
struct StringCmpOrderOpLowering : public OpConversionPattern<StringCmpOrderOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

// The fast and slow paths of value equality need new blocks, which cannot be built inside a
// region that the dialect conversion is still converting; a marker expanded later at LLVM IR level
// avoids that.
/**
 * Lowers `eco.value.eq` to a call to the marker `__eco_value_eq`, which the backend replaces with
 * inline equality code before RS4GC (CGEN_076).
 */
struct ValueEqOpLowering : public OpConversionPattern<ValueEqOp> {
    // Declares the `__eco_value_eq` marker this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `eco.string.cmp3` to a call to `eco_string_cmp3`, whose i64 result has the sign of the
 * comparison; its magnitude means nothing.
 */
struct StringCmp3OpLowering : public OpConversionPattern<StringCmp3Op> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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

/**
 * Lowers `eco.string.eq` to a call to the gc-leaf `eco_string_eq`, whose i64 result is non-zero when the
 * Strings are equal (plans/native-vs-js-gaps-2.md M4).
 */
struct StringEqOpLowering : public OpConversionPattern<StringEqOp> {
    // Declares the runtime functions this pattern calls.
    const EcoRuntime &runtime;

    // Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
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
        // Bitwise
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
