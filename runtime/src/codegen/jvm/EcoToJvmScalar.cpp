//===- EcoToJvmScalar.cpp - Constants, arithmetic and comparisons -------------===//
//
// eco.int.*, eco.float.*, eco.char.*, eco.bool.* and the arith ops the
// compiler emits. Semantics per R1 §2 / §2.1
// (design_docs/jvm-backend/research/R1-dialect.md); where one JVM instruction
// does not match Elm's semantics bit for bit, the op calls an eco.runtime.Rt
// helper that cites its native lowering (D9):
//
//   * int.div / modby / remainderby: division by 0 gives 0 (CGEN_084); modBy
//     takes the modulus first. Rt.intDiv/intModBy/intRemainderBy.
//   * int.shl/shr/shru take the amount first; Java masks a long shift by 63,
//     as natively (CGEN_085).
//   * int.pow: Rt.intPow (negative exponents, ruling A43).
//   * float.round is JavaScript Math.round, floor/ceiling/truncate saturate
//     (CGEN_086): Rt.float*. float.tan is sin/cos; float.pow is C pow
//     (Rt.floatTan, Rt.floatPow). float.min/max are IEEE 754-2019 minimum /
//     maximum, which Math.min/max are.
//   * float comparisons are ordered except ne (unordered): dcmpg for < <=,
//     dcmpl for > >= == !=.
//   * cmp_order ops return the Order constructor (Rt.*CmpOrder; Float's total
//     order with NaN above everything).
//   * char comparisons are unsigned; code points are non-negative, so the
//     signed int compare is the same.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

// A binary op that is one JVM instruction.
struct BinInsn {
    const char *name;
    Op insn;
};

constexpr BinInsn BinaryInsns[] = {
    {"eco.int.add", Op::LAdd},   {"eco.int.sub", Op::LSub},   {"eco.int.mul", Op::LMul},
    {"eco.int.and", Op::LAnd},   {"eco.int.or", Op::LOr},     {"eco.int.xor", Op::LXor},
    {"eco.float.add", Op::DAdd}, {"eco.float.sub", Op::DSub}, {"eco.float.mul", Op::DMul},
    {"eco.float.div", Op::DDiv}, {"eco.bool.and", Op::IAnd},  {"eco.bool.or", Op::IOr},
    {"eco.bool.xor", Op::IXor},
};

// An op that is one invokestatic of a helper; operands pushed in order.
struct StaticCall {
    const char *name;
    const char *owner;
    const char *method;
    const char *desc;
};

constexpr const char *RtC = "eco/runtime/Rt";
constexpr const char *MathC = "java/lang/Math";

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

// A comparison producing an i1.
enum class CmpForm : u8 {
    Long,   // lcmp, then if<cond> against 0.
    DoubleG, // dcmpg (NaN -> 1): < and <=.
    DoubleL, // dcmpl (NaN -> -1): > >= == !=.
    Int,    // if_icmp<cond>.
};

struct Compare {
    const char *name;
    CmpForm form;
    Cond cond;
};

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
        // zext i32 -> i64; a code point is non-negative.
        push(op->getOperand(0));
        cb.op(Op::I2L);
        cb.lconst(0xFFFFFFFFLL);
        cb.op(Op::LAnd);
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.int.shl" || n == "eco.int.shr" || n == "eco.int.shru") {
        // Operand 0 is the amount, operand 1 the value (R1 §2.1); the JVM masks by 63.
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
        // popcount((u32)bitmap & ((1 << (index & 31)) - 1)) (Ops: EcoArithOps.td IntBitmapIndexOp;
        // EcoToLLVMArith.cpp IntBitmapIndexOpLowering; system-kernel-cpp BitmapExports.cpp:14-17).
        // The mask is below 2^31, so it also clears bits 32-63.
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
    if (n == "eco.hash") {
        // eco.hash (hand-written fixtures; the JVM profile's hashIntrinsic=false keeps it out of
        // compiler output). EcoToLLVMArith.cpp HashOpLowering hashes an Int, Float, Char or Bool
        // inline exactly as the runtime walker does, a String through eco_hash_string, a Hashed as
        // its stored hash and any other value through eco_hash_value. The one Java implementation of
        // that walker is the eco/kernel ValueHash class (a port of runtime/src/allocator/ValueHash.cpp,
        // bit-exact), so every kind calls it: hashInt / hashFloat / hashChar for the raw kinds, hash
        // (Object) for the rest, a Bool boxed to Boolean (the True/False constant words), a Hashed
        // answering its stored hash. Result in [1, 2^32).
        auto kind = op->getAttrOfType<mlir::StringAttr>("kind");
        if (!kind) {
            return fail(op, "eco.hash without a kind");
        }
        constexpr const char *VH = "eco/kernel/eco/ValueHash";
        llvm::StringRef k = kind.getValue();
        push(op->getOperand(0));
        if (k == "int") {
            cb.invokeStatic(VH, "hashInt", "(J)J");
        } else if (k == "float") {
            cb.invokeStatic(VH, "hashFloat", "(D)J");
        } else if (k == "char") {
            cb.invokeStatic(VH, "hashChar", "(I)J");
        } else if (k == "bool" || k == "string" || k == "value" || k == "hashed") {
            box(kindOf(op->getOperand(0), op));
            cb.invokeStatic(VH, "hash", "(Ljava/lang/Object;)J");
        } else {
            return fail(op, "eco.hash of kind '" + k.str() + "'");
        }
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

// The arith ops: constant, cmpi, and the integer ops the compiler's span and loop code uses.
// i1 results are kept 0/1.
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
                // An i1 is 0/1, so unsigned and signed order agree only through compareUnsigned for i32.
                cb.invokeStatic("java/lang/Integer", "compareUnsigned", "(II)I");
                cb.ifZero(c, t);
            } else if (k == SsaKind::I1) {
                // Signed i1: 1 is -1. Compare the negations.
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
        // MLIR CmpFPredicate: 0 false, 1-7 ordered (oeq ogt oge olt ole one ord), 8-14 unordered
        // (ueq ugt uge ult ule une uno), 15 true. dcmpl gives -1 and dcmpg +1 on a NaN.
        auto pred = op->getAttrOfType<mlir::IntegerAttr>("predicate");
        int64_t p = pred ? pred.getInt() : -1;
        mlir::Value a = op->getOperand(0), b = op->getOperand(1), r = op->getResult(0);
        if (kindOf(a, op) != SsaKind::F64 || p < 0 || p > 15) {
            return fail(op, "arith.cmpf with predicate " + std::to_string(p) + " on " + typeStr(a.getType()));
        }
        auto simple = [&](Op cmp, Cond c) {
            push(a);
            push(b);
            condToBool(r, [&](Label t) {
                cb.op(cmp);
                cb.ifZero(c, t);
            });
        };
        // Two tests: `first` and `second` each branch to `hit` when they hold; the result is
        // `on_hit` when either does, else !on_hit.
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
        auto isNaN = [&](mlir::Value v) {
            return [&, v](Label t) {
                push(v);
                push(v);
                cb.op(Op::DCmpL);
                cb.ifZero(Cond::Ne, t);
            };
        };
        auto lt = [&](Label t) {
            push(a);
            push(b);
            cb.op(Op::DCmpG);
            cb.ifZero(Cond::Lt, t);
        };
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
    struct IntBin {
        const char *name;
        Op i32op;
        Op i64op;
    };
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
    // Float arithmetic (hand-written fixtures): IEEE 754 binary64, as LLVM's fadd/fsub/fmul/fdiv/fneg
    // and fmod (arith.remf) are; dneg flips the sign of a NaN as LLVM fneg does.
    struct FloatBin {
        const char *name;
        Op insn;
    };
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
        // IEEE 754-2019 maximum / minimum (NaN-propagating, -0 < +0), which Math.max/min are.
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
            // Out of range is poison in LLVM; the JVM saturates (and gives 0 for NaN).
            cb.op(Op::D2L);
        } else if (n == "arith.bitcast" && from == SsaKind::I64 && to == SsaKind::F64) {
            // Raw bits: NaN payloads are kept (Double.longBitsToDouble does not canonicalise).
            cb.invokeStatic("java/lang/Double", "longBitsToDouble", "(J)D");
        } else if (n == "arith.bitcast" && from == SsaKind::F64 && to == SsaKind::I64) {
            cb.invokeStatic("java/lang/Double", "doubleToRawLongBits", "(D)J");
        } else if (n == "arith.bitcast" && from == to) {
            // A no-op cast between equal JVM kinds.
        } else {
            return fail(op, n.str() + " from " + typeStr(op->getOperand(0).getType()) + " to " +
                                typeStr(op->getResult(0).getType()) + " is not supported");
        }
        pop(op->getResult(0));
        return true;
    }
    if (n == "arith.divsi" || n == "arith.remsi" || n == "arith.divui" || n == "arith.remui") {
        // LLVM sdiv/srem/udiv/urem. Division by zero (and sdiv of the minimum by -1) is undefined
        // natively, which traps on x86-64 (SIGFPE); on the JVM division by zero throws
        // ArithmeticException (an internal error, exit 3) and MIN / -1 wraps.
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
        // A shift amount of at least the bit width is poison in LLVM; the JVM masks it.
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
