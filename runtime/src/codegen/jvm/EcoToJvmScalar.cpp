//===- EcoToJvmScalar.cpp - Arithmetic, comparisons and conversions -----------===//
//
// Many scalar ops of the eco program are one JVM instruction, or one call of a
// method of the JDK. For others there is no such instruction or method, or the
// nearest one gives a different result in some cases where the op must agree with
// the native back end. Such an op becomes a short sequence of instructions, or a
// call of a helper in `eco.runtime.Rt`.
//
// This file defines the two members of `FunctionConverter` that lower scalar ops:
// `lowerScalarOp` for the `eco` dialect and `lowerArithOp` for `arith`. Three
// tables cover most of the `eco` ops: `BinaryInsns`, `StaticCalls` and `Compares`.
//
// The cases where the choice of instruction or helper matters:
//
//   * Int division. `eco.int.div`, `eco.int.modby` and `eco.int.remainderby` give
//     0 for a divisor of 0, where the JVM's instructions throw. The last two take
//     the divisor as their first operand. `eco.int.modby` rounds the quotient
//     down, so a result other than 0 has the sign of the divisor, where the JVM's
//     `lrem` truncates. `arith.divsi`, `arith.remsi`, `arith.divui` and
//     `arith.remui` do throw.
//   * Int power. A negative exponent gives 1 for the base 1, 1 or -1 by the
//     exponent's parity for the base -1, and 0 for any other base.
//   * Shifts. The `eco` ops take the amount first and the value second. The amount
//     counts modulo 64, which is also what the JVM's shifts of a long do.
//   * Float to Int. The `eco` ops saturate at the ends of the Int range and give 0
//     for NaN. `eco.float.round` takes ties toward positive infinity.
//   * Int to Char. `eco.char.fromInt` gives U+FFFD for a number outside 0 to
//     0x10FFFF.
//   * Float functions. `eco.float.tan` is the sine divided by the cosine.
//     `eco.float.pow` is Java's `Math.pow`, except that it gives 1, as C's `pow`
//     does, for the base 1 with the exponent NaN or an infinity, and for the base
//     -1 with an infinite exponent. `eco.float.min` and `eco.float.max` give NaN
//     if either operand is NaN, and order -0 below +0.
//   * Float comparisons. With a NaN operand the `eco` ops for `==`, `<`, `<=`,
//     `>` and `>=` give false and the one for `!=` gives true. The JVM has two
//     instructions that compare doubles, `dcmpl` and `dcmpg`, which push a
//     negative, zero or positive int. They differ only for a NaN operand: `dcmpl`
//     pushes -1 and `dcmpg` pushes 1. Each of these `eco` ops uses one that gives
//     it the right result for NaN. For `arith.cmpf` the predicate says what a NaN
//     operand gives, and some predicates need two tests.
//   * Order. The `cmp_order` ops give an Elm `Order`. For Floats it comes from an
//     order in which NaN equals itself and is above every number, and -0 equals
//     +0.
//   * Conditions. An `i1` is held as the int 0 or 1. As a signed number the `i1`
//     1 means -1, so a signed comparison of two `i1` values reverses the order of
//     the ints, and sign extension negates the int.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

/// An op with two operands that becomes one JVM instruction, with the operands pushed in order.
struct BinInsn {
    const char *name;
    Op insn;
};

/// The `eco` ops that are one two-operand instruction. Int arithmetic wraps, as the JVM's does.
constexpr BinInsn BinaryInsns[] = {
    {"eco.int.add", Op::LAdd},   {"eco.int.sub", Op::LSub},   {"eco.int.mul", Op::LMul},
    {"eco.int.and", Op::LAnd},   {"eco.int.or", Op::LOr},     {"eco.int.xor", Op::LXor},
    {"eco.float.add", Op::DAdd}, {"eco.float.sub", Op::DSub}, {"eco.float.mul", Op::DMul},
    {"eco.float.div", Op::DDiv}, {"eco.bool.and", Op::IAnd},  {"eco.bool.or", Op::IOr},
    {"eco.bool.xor", Op::IXor},
};

/// An op that becomes one call of a static method, with the operands passed in order.
struct StaticCall {
    const char *name;
    const char *owner; ///< Internal name of the class, such as `java/lang/Math`.
    const char *method;
    const char *desc; ///< The method's JVM descriptor.
};

/// The internal name of the runtime class that has the helpers this file calls.
constexpr const char *RtC = "eco/runtime/Rt";
/// The internal name of the JDK's `Math` class.
constexpr const char *MathC = "java/lang/Math";

/// The scalar `eco` ops that are one static call.
///
/// An op calls the JDK where it has a suitable method, and `Rt` otherwise. The result of the `cmp_order` ops is an
/// object, the `Order` constructor.
constexpr StaticCall StaticCalls[] = {
    {"eco.int.div", RtC, "intDiv", "(JJ)J"},
    {"eco.int.modby", RtC, "intModBy", "(JJ)J"},
    {"eco.int.remainderby", RtC, "intRemainderBy", "(JJ)J"},
    {"eco.int.pow", RtC, "intPow", "(JJ)J"},
    {"eco.int.abs", MathC, "abs", "(J)J"},
    {"eco.int.max", MathC, "max", "(JJ)J"},
    {"eco.int.min", MathC, "min", "(JJ)J"},
    {"eco.int.cmp_order", RtC, "intCmpOrder", "(JJ)Ljava/lang/Object;"},
    {"eco.float.pow", RtC, "floatPow", "(DD)D"},
    {"eco.float.sqrt", MathC, "sqrt", "(D)D"},
    {"eco.float.log", MathC, "log", "(D)D"},
    {"eco.float.sin", MathC, "sin", "(D)D"},
    {"eco.float.cos", MathC, "cos", "(D)D"},
    {"eco.float.tan", RtC, "floatTan", "(D)D"},
    {"eco.float.asin", MathC, "asin", "(D)D"},
    {"eco.float.acos", MathC, "acos", "(D)D"},
    {"eco.float.atan", MathC, "atan", "(D)D"},
    {"eco.float.atan2", MathC, "atan2", "(DD)D"},
    {"eco.float.abs", MathC, "abs", "(D)D"},
    {"eco.float.min", MathC, "min", "(DD)D"},
    {"eco.float.max", MathC, "max", "(DD)D"},
    {"eco.float.round", RtC, "floatRound", "(D)J"},
    {"eco.float.floor", RtC, "floatFloor", "(D)J"},
    {"eco.float.ceiling", RtC, "floatCeiling", "(D)J"},
    {"eco.float.truncate", RtC, "floatTruncate", "(D)J"},
    {"eco.float.isNaN", "java/lang/Double", "isNaN", "(D)Z"},
    {"eco.float.isInfinite", "java/lang/Double", "isInfinite", "(D)Z"},
    {"eco.float.cmp_order", RtC, "floatCmpOrder", "(DD)Ljava/lang/Object;"},
    {"eco.char.fromInt", RtC, "charFromInt", "(J)I"},
    {"eco.char.cmp_order", RtC, "charCmpOrder", "(II)Ljava/lang/Object;"},
};

/// The instructions that compare the two operands of a `Compare`, both already pushed, and branch if the comparison
/// holds.
enum class CmpForm : u8 {
    Long,   ///< `lcmp`, then a branch on its result compared with 0.
    DoubleG, ///< `dcmpg`, then a branch as for `Long`. NaN gives 1, so `Lt` and `Le` are false.
    DoubleL, ///< `dcmpl`, then a branch as for `Long`. NaN gives -1, so `Eq`, `Gt` and `Ge` are false and `Ne` is true.
    Int,    ///< One branch that compares two ints, as signed numbers.
};

/// An op that compares two operands and gives an `i1`.
struct Compare {
    const char *name;
    CmpForm form;
    Cond cond;
};

/// The `eco` ops that compare two Ints, Floats or Chars and give an `i1`.
///
/// Chars are ordered as unsigned numbers. A code point is not negative, so the signed comparison of `CmpForm::Int`
/// gives the same order.
constexpr Compare Compares[] = {
    {"eco.int.eq", CmpForm::Long, Cond::Eq},      {"eco.int.ne", CmpForm::Long, Cond::Ne},
    {"eco.int.lt", CmpForm::Long, Cond::Lt},      {"eco.int.le", CmpForm::Long, Cond::Le},
    {"eco.int.gt", CmpForm::Long, Cond::Gt},      {"eco.int.ge", CmpForm::Long, Cond::Ge},
    {"eco.float.eq", CmpForm::DoubleL, Cond::Eq}, {"eco.float.ne", CmpForm::DoubleL, Cond::Ne},
    {"eco.float.lt", CmpForm::DoubleG, Cond::Lt}, {"eco.float.le", CmpForm::DoubleG, Cond::Le},
    {"eco.float.gt", CmpForm::DoubleL, Cond::Gt}, {"eco.float.ge", CmpForm::DoubleL, Cond::Ge},
    {"eco.char.eq", CmpForm::Int, Cond::Eq},      {"eco.char.ne", CmpForm::Int, Cond::Ne},
    {"eco.char.lt", CmpForm::Int, Cond::Lt},      {"eco.char.le", CmpForm::Int, Cond::Le},
    {"eco.char.gt", CmpForm::Int, Cond::Gt},      {"eco.char.ge", CmpForm::Int, Cond::Ge},
};

} // namespace

bool FunctionConverter::lowerScalarOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    for (const BinInsn &b : BinaryInsns) {
        if (n == b.name) {
            push(op->getOperand(0));
            push(op->getOperand(1));
            cb.op(b.insn);
            pop(op->getResult(0));
            return true;
        }
    }
    for (const StaticCall &c : StaticCalls) {
        if (n == c.name) {
            for (mlir::Value v : op->getOperands()) {
                push(v);
            }
            cb.invokeStatic(c.owner, c.method, c.desc);
            pop(op->getResult(0));
            return true;
        }
    }
    for (const Compare &c : Compares) {
        if (n == c.name) {
            push(op->getOperand(0));
            push(op->getOperand(1));
            condToBool(op->getResult(0), [&](Label t) {
                switch (c.form) {
                case CmpForm::Long:
                    cb.op(Op::LCmp);
                    cb.ifZero(c.cond, t);
                    break;
                case CmpForm::DoubleG:
                    cb.op(Op::DCmpG);
                    cb.ifZero(c.cond, t);
                    break;
                case CmpForm::DoubleL:
                    cb.op(Op::DCmpL);
                    cb.ifZero(c.cond, t);
                    break;
                case CmpForm::Int:
                    cb.ifICmp(c.cond, t);
                    break;
                }
            });
            return true;
        }
    }
    if (n == "eco.int.negate" || n == "eco.float.negate") {
        push(op->getOperand(0));
        cb.op(n == "eco.int.negate" ? Op::LNeg : Op::DNeg);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.complement") {
        push(op->getOperand(0));
        cb.lconst(-1);
        cb.op(Op::LXor);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.toFloat") {
        push(op->getOperand(0));
        cb.op(Op::L2D);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.char.toInt") {
        // The mask makes this a zero extension. It changes nothing for a code point, which is not negative.
        push(op->getOperand(0));
        cb.op(Op::I2L);
        cb.lconst(0xFFFFFFFFLL);
        cb.op(Op::LAnd);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.shl" || n == "eco.int.shr" || n == "eco.int.shru") {
        // Operand 0 is the amount and operand 1 the value. The JVM uses only the low 6 bits of the amount, so `L2I`
        // loses nothing that counts.
        push(op->getOperand(1));
        push(op->getOperand(0));
        cb.op(Op::L2I);
        cb.op(n == "eco.int.shl" ? Op::LShl : n == "eco.int.shr" ? Op::LShr : Op::LUShr);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.popcount32") {
        push(op->getOperand(0));
        cb.lconst(0xFFFFFFFFLL);
        cb.op(Op::LAnd);
        cb.invokeStatic("java/lang/Long", "bitCount", "(J)I");
        cb.op(Op::I2L);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.bitmap_index") {
        // Counts the set bits of the bitmap below bit `index & 31`. The mask, `(1 << (index & 31)) - 1`, is below 2^31,
        // so it also clears bits 32 to 63 of the bitmap.
        push(op->getOperand(0));
        cb.lconst(1);
        push(op->getOperand(1));
        cb.op(Op::L2I);
        cb.iconst(31);
        cb.op(Op::IAnd);
        cb.op(Op::LShl);
        cb.lconst(1);
        cb.op(Op::LSub);
        cb.op(Op::LAnd);
        cb.invokeStatic("java/lang/Long", "bitCount", "(J)I");
        cb.op(Op::I2L);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.bool.not") {
        push(op->getOperand(0));
        cb.iconst(1);
        cb.op(Op::IXor);
        pop(op->getResult(0));
        return true;
    }
    handled = false;
    return true;
}

// Where `arith` leaves a case undefined or its result poison, such as a shift by the width or more, what happens is
// what the instructions or the Java method used here do. An op with an overflow flag is refused. An op that gives an
// `i1` stores 0 or 1.
bool FunctionConverter::lowerArithOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    if (!n.starts_with("arith.")) {
        handled = false;
        return true;
    }
    handled = true;
    if (auto of = op->getAttr("overflowFlags")) {
        auto ia = llvm::dyn_cast<mlir::arith::IntegerOverflowFlagsAttr>(of);
        if (!ia || ia.getValue() != mlir::arith::IntegerOverflowFlags::none) {
            return fail(op, "integer overflow flags other than 'none' are not supported (wrapping semantics)");
        }
    }
    if (n == "arith.constant") {
        // `lowerOp` has already emitted every constant that the two branches below accept (see `isRemat`), so only an
        // unsupported constant gets here, and it is reported as an error.
        mlir::Value r = op->getResult(0);
        mlir::Attribute a = op->getAttr("value");
        SsaKind k = kindOf(r, op);
        if (auto ia = llvm::dyn_cast_or_null<mlir::IntegerAttr>(a); ia && k != SsaKind::F64 && k != SsaKind::Ref) {
            llvm::APInt v = ia.getValue();
            switch (k) {
            case SsaKind::I64:
                cb.lconst(v.getSExtValue());
                break;
            case SsaKind::I32:
                cb.iconst(static_cast<i32>(v.getSExtValue()));
                break;
            case SsaKind::I1:
                cb.iconst(v.isZero() ? 0 : 1);
                break;
            default:
                break;
            }
            pop(r);
            return true;
        }
        if (auto fa = llvm::dyn_cast_or_null<mlir::FloatAttr>(a); fa && k == SsaKind::F64) {
            cb.dconst(fa.getValueAsDouble());
            pop(r);
            return true;
        }
        return fail(op, "arith.constant of type " + typeStr(r.getType()) + " is not supported");
    }
    if (n == "arith.cmpi") {
        auto pred = op->getAttrOfType<mlir::IntegerAttr>("predicate");
        if (!pred) {
            return fail(op, "arith.cmpi without a predicate");
        }
        SsaKind k = kindOf(op->getOperand(0), op);
        int64_t p = pred.getInt();
        if (p < 0 || p > 9) {
            return fail(op, "arith.cmpi predicate " + std::to_string(p) + " is not supported");
        }
        Cond c = Cond::Eq;
        bool is_unsigned = false;
        switch (static_cast<mlir::arith::CmpIPredicate>(p)) {
        case mlir::arith::CmpIPredicate::eq: c = Cond::Eq; break;
        case mlir::arith::CmpIPredicate::ne: c = Cond::Ne; break;
        case mlir::arith::CmpIPredicate::slt: c = Cond::Lt; break;
        case mlir::arith::CmpIPredicate::sle: c = Cond::Le; break;
        case mlir::arith::CmpIPredicate::sgt: c = Cond::Gt; break;
        case mlir::arith::CmpIPredicate::sge: c = Cond::Ge; break;
        case mlir::arith::CmpIPredicate::ult: c = Cond::Lt; is_unsigned = true; break;
        case mlir::arith::CmpIPredicate::ule: c = Cond::Le; is_unsigned = true; break;
        case mlir::arith::CmpIPredicate::ugt: c = Cond::Gt; is_unsigned = true; break;
        case mlir::arith::CmpIPredicate::uge: c = Cond::Ge; is_unsigned = true; break;
        }
        if (k != SsaKind::I64 && k != SsaKind::I32 && k != SsaKind::I1) {
            return fail(op, "arith.cmpi on " + typeStr(op->getOperand(0).getType()));
        }
        push(op->getOperand(0));
        push(op->getOperand(1));
        condToBool(op->getResult(0), [&](Label t) {
            if (k == SsaKind::I64) {
                if (is_unsigned) {
                    cb.invokeStatic("java/lang/Long", "compareUnsigned", "(JJ)I");
                } else {
                    cb.op(Op::LCmp);
                }
                cb.ifZero(c, t);
            } else if (is_unsigned) {
                // Only an i32 needs this call. An unsigned comparison of i1 values comes here too, but as they are 0
                // or 1 a signed comparison of the ints would give the same result.
                cb.invokeStatic("java/lang/Integer", "compareUnsigned", "(II)I");
                cb.ifZero(c, t);
            } else if (k == SsaKind::I1) {
                // As a signed i1, 1 means -1, so the order is the reverse of that of the ints 0 and 1.
                cb.ifICmp(c == Cond::Lt ? Cond::Gt : c == Cond::Gt ? Cond::Lt : c == Cond::Le ? Cond::Ge
                                                                     : c == Cond::Ge ? Cond::Le : c,
                          t);
            } else {
                cb.ifICmp(c, t);
            }
        });
        return true;
    }
    if (n == "arith.cmpf") {
        // The numbers are those of `arith::CmpFPredicate`: 0 is always false, 1 to 7 are ordered (false if an operand
        // is NaN), 8 to 14 are unordered (true if one is) and 15 is always true. On NaN `dcmpl` pushes -1 and `dcmpg`
        // pushes 1.
        auto pred = op->getAttrOfType<mlir::IntegerAttr>("predicate");
        int64_t p = pred ? pred.getInt() : -1;
        mlir::Value a = op->getOperand(0), b = op->getOperand(1), r = op->getResult(0);
        if (kindOf(a, op) != SsaKind::F64 || p < 0 || p > 15) {
            return fail(op, "arith.cmpf with predicate " + std::to_string(p) + " on " + typeStr(a.getType()));
        }
        // Emits a predicate that is one test: `cmp`, then its result compared with 0 as `c` says.
        auto simple = [&](Op cmp, Cond c) {
            push(a);
            push(b);
            condToBool(r, [&](Label t) {
                cb.op(cmp);
                cb.ifZero(c, t);
            });
        };
        // Emits a predicate that needs two tests. `first` and `second` must each emit a branch to the given label that
        // is taken when its test holds. The result is `on_hit`, 0 or 1, if either test holds, and otherwise the other
        // of the two.
        auto twoTests = [&](llvm::function_ref<void(Label)> first, llvm::function_ref<void(Label)> second,
                            int on_hit) {
            Label hit = cb.newLabel(), end = cb.newLabel();
            first(hit);
            second(hit);
            cb.iconst(1 - on_hit);
            pop(r);
            cb.goTo(end);
            cb.bind(hit);
            cb.iconst(on_hit);
            pop(r);
            cb.bind(end);
        };
        // Returns a test for `twoTests` that holds if `v` is NaN: only then does `v` differ from itself.
        auto isNaN = [&](mlir::Value v) {
            return [&, v](Label t) {
                push(v);
                push(v);
                cb.op(Op::DCmpL);
                cb.ifZero(Cond::Ne, t);
            };
        };
        // The test `a < b`, false if either is NaN.
        auto lt = [&](Label t) {
            push(a);
            push(b);
            cb.op(Op::DCmpG);
            cb.ifZero(Cond::Lt, t);
        };
        // The test `a > b`, false if either is NaN.
        auto gt = [&](Label t) {
            push(a);
            push(b);
            cb.op(Op::DCmpL);
            cb.ifZero(Cond::Gt, t);
        };
        switch (p) {
        case 0:
        case 15:
            cb.iconst(p == 15 ? 1 : 0);
            pop(r);
            break;
        case 1: simple(Op::DCmpL, Cond::Eq); break;  // oeq
        case 2: simple(Op::DCmpL, Cond::Gt); break;  // ogt
        case 3: simple(Op::DCmpL, Cond::Ge); break;  // oge
        case 4: simple(Op::DCmpG, Cond::Lt); break;  // olt
        case 5: simple(Op::DCmpG, Cond::Le); break;  // ole
        case 6: twoTests(lt, gt, 1); break;          // one: a < b or a > b
        case 7: twoTests(isNaN(a), isNaN(b), 0); break; // ord
        case 8: twoTests(lt, gt, 0); break;          // ueq: neither a < b nor a > b
        case 9: simple(Op::DCmpG, Cond::Gt); break;  // ugt
        case 10: simple(Op::DCmpG, Cond::Ge); break; // uge
        case 11: simple(Op::DCmpL, Cond::Lt); break; // ult
        case 12: simple(Op::DCmpL, Cond::Le); break; // ule
        case 13: simple(Op::DCmpL, Cond::Ne); break; // une
        case 14: twoTests(isNaN(a), isNaN(b), 1); break; // uno
        default: break;
        }
        return true;
    }
    if (n == "arith.select") {
        Label other = cb.newLabel(), end = cb.newLabel();
        push(op->getOperand(0));
        cb.ifZero(Cond::Eq, other);
        push(op->getOperand(1));
        pop(op->getResult(0));
        cb.goTo(end);
        cb.bind(other);
        push(op->getOperand(2));
        pop(op->getResult(0));
        cb.bind(end);
        return true;
    }
    // An op on integers that is one instruction, `i64op` for longs and `i32op` for ints.
    struct IntBin {
        const char *name;
        Op i32op;
        Op i64op;
    };
    // The integer ops with two operands that are one instruction and are also supported for an `i1`, where a mask
    // after the instruction keeps the low bit.
    static constexpr IntBin IntBins[] = {
        {"arith.addi", Op::IAdd, Op::LAdd}, {"arith.subi", Op::ISub, Op::LSub}, {"arith.muli", Op::IMul, Op::LMul},
        {"arith.andi", Op::IAnd, Op::LAnd}, {"arith.ori", Op::IOr, Op::LOr},    {"arith.xori", Op::IXor, Op::LXor},
    };
    for (const IntBin &b : IntBins) {
        if (n != b.name) {
            continue;
        }
        SsaKind k = kindOf(op->getResult(0), op);
        if (k == SsaKind::F64 || k == SsaKind::Ref) {
            return fail(op, "integer op on " + typeStr(op->getResult(0).getType()));
        }
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.op(k == SsaKind::I64 ? b.i64op : b.i32op);
        if (k == SsaKind::I1) {
            cb.iconst(1);
            cb.op(Op::IAnd);
        }
        pop(op->getResult(0));
        return true;
    }
    // An op on two doubles that is one instruction.
    struct FloatBin {
        const char *name;
        Op insn;
    };
    // The float ops with two operands that are one instruction. `DRem` truncates the quotient, as C's `fmod` does.
    static constexpr FloatBin FloatBins[] = {
        {"arith.addf", Op::DAdd}, {"arith.subf", Op::DSub}, {"arith.mulf", Op::DMul},
        {"arith.divf", Op::DDiv}, {"arith.remf", Op::DRem},
    };
    for (const FloatBin &b : FloatBins) {
        if (n != b.name) {
            continue;
        }
        if (kindOf(op->getResult(0), op) != SsaKind::F64) {
            return fail(op, n.str() + " on " + typeStr(op->getResult(0).getType()));
        }
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.op(b.insn);
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.negf") {
        if (kindOf(op->getResult(0), op) != SsaKind::F64) {
            return fail(op, "arith.negf on " + typeStr(op->getResult(0).getType()));
        }
        push(op->getOperand(0));
        cb.op(Op::DNeg);
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.maximumf" || n == "arith.minimumf") {
        // Both ops give NaN if either operand is NaN and order -0 below +0, as `Math.max` and `Math.min` do.
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.invokeStatic("java/lang/Math", n == "arith.maximumf" ? "max" : "min", "(DD)D");
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.sitofp" || n == "arith.uitofp" || n == "arith.fptosi" || n == "arith.bitcast") {
        SsaKind from = kindOf(op->getOperand(0), op), to = kindOf(op->getResult(0), op);
        push(op->getOperand(0));
        if (n == "arith.sitofp" && from == SsaKind::I64 && to == SsaKind::F64) {
            cb.op(Op::L2D);
        } else if (n == "arith.sitofp" && from == SsaKind::I32 && to == SsaKind::F64) {
            cb.op(Op::I2D);
        } else if (n == "arith.uitofp" && from == SsaKind::I32 && to == SsaKind::F64) {
            cb.op(Op::I2L);
            cb.lconst(0xFFFFFFFFLL);
            cb.op(Op::LAnd);
            cb.op(Op::L2D);
        } else if (n == "arith.uitofp" && from == SsaKind::I64 && to == SsaKind::F64) {
            callRt("unsignedToFloat", "(J)D");
        } else if (n == "arith.fptosi" && from == SsaKind::F64 && to == SsaKind::I64) {
            // For a value outside the range of a long `D2L` saturates, and for NaN it gives 0.
            cb.op(Op::D2L);
        } else if (n == "arith.bitcast" && from == SsaKind::I64 && to == SsaKind::F64) {
            cb.invokeStatic("java/lang/Double", "longBitsToDouble", "(J)D");
        } else if (n == "arith.bitcast" && from == SsaKind::F64 && to == SsaKind::I64) {
            // The raw form keeps the bits of a NaN, where `doubleToLongBits` gives one pattern for all NaNs.
            cb.invokeStatic("java/lang/Double", "doubleToRawLongBits", "(D)J");
        } else if (n == "arith.bitcast" && from == to) {
            // Both types are held the same way, so the value stays as it is.
        } else {
            return fail(op, n.str() + " from " + typeStr(op->getOperand(0).getType()) + " to " +
                                typeStr(op->getResult(0).getType()) + " is not supported");
        }
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.divsi" || n == "arith.remsi" || n == "arith.divui" || n == "arith.remui") {
        // Division by zero is undefined in `arith`, as is `arith.divsi` of the minimum by -1. On the JVM a zero
        // divisor throws an `ArithmeticException`, which `EcoMain` reports as an internal error if it ends the
        // program. For the minimum and -1, `arith.divsi` gives the minimum and `arith.remsi` gives 0.
        SsaKind k = kindOf(op->getResult(0), op);
        if (k != SsaKind::I64 && k != SsaKind::I32) {
            return fail(op, n.str() + " on " + typeStr(op->getResult(0).getType()));
        }
        push(op->getOperand(0));
        push(op->getOperand(1));
        bool l = k == SsaKind::I64;
        if (n == "arith.divsi") {
            cb.op(l ? Op::LDiv : Op::IDiv);
        } else if (n == "arith.remsi") {
            cb.op(l ? Op::LRem : Op::IRem);
        } else {
            const char *owner = l ? "java/lang/Long" : "java/lang/Integer";
            const char *desc = l ? "(JJ)J" : "(II)I";
            cb.invokeStatic(owner, n == "arith.divui" ? "divideUnsigned" : "remainderUnsigned", desc);
        }
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.shli" || n == "arith.shrsi" || n == "arith.shrui") {
        // The result for an amount of at least the bit width is poison in `arith`. The JVM takes the amount modulo the
        // width.
        SsaKind k = kindOf(op->getResult(0), op);
        if (k != SsaKind::I64 && k != SsaKind::I32) {
            return fail(op, n.str() + " on " + typeStr(op->getResult(0).getType()));
        }
        bool l = k == SsaKind::I64;
        push(op->getOperand(0));
        push(op->getOperand(1));
        if (l) {
            cb.op(Op::L2I);
        }
        cb.op(n == "arith.shli" ? (l ? Op::LShl : Op::IShl) : n == "arith.shrsi" ? (l ? Op::LShr : Op::IShr)
                                                                                 : (l ? Op::LUShr : Op::IUShr));
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.maxsi" || n == "arith.minsi") {
        SsaKind k = kindOf(op->getResult(0), op);
        if (k != SsaKind::I64 && k != SsaKind::I32) {
            return fail(op, "arith.maxsi/minsi on " + typeStr(op->getResult(0).getType()));
        }
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.invokeStatic("java/lang/Math", n == "arith.maxsi" ? "max" : "min", k == SsaKind::I64 ? "(JJ)J" : "(II)I");
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.trunci" || n == "arith.extui" || n == "arith.extsi") {
        SsaKind from = kindOf(op->getOperand(0), op), to = kindOf(op->getResult(0), op);
        push(op->getOperand(0));
        if (n == "arith.trunci") {
            if (from == SsaKind::I64) {
                cb.op(Op::L2I);
            }
            if (to == SsaKind::I1) {
                cb.iconst(1);
                cb.op(Op::IAnd);
            } else if (to != SsaKind::I32) {
                return fail(op, "arith.trunci to " + typeStr(op->getResult(0).getType()));
            }
        } else {
            bool sext = n == "arith.extsi";
            if (to == SsaKind::I64) {
                if (from == SsaKind::I1 && sext) {
                    // As a signed i1, 1 means -1.
                    cb.op(Op::INeg);
                }
                cb.op(Op::I2L);
                if (!sext && from == SsaKind::I32) {
                    cb.lconst(0xFFFFFFFFLL);
                    cb.op(Op::LAnd);
                }
            } else if (to == SsaKind::I32) {
                if (from == SsaKind::I1 && sext) {
                    cb.op(Op::INeg);
                }
            } else {
                return fail(op, n.str() + " to " + typeStr(op->getResult(0).getType()));
            }
        }
        pop(op->getResult(0));
        return true;
    }
    return unsupported(op);
}

} // namespace eco::jvm
