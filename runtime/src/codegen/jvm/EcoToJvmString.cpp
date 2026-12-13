//===- EcoToJvmString.cpp - The eco.string.* and eco.parser.is_sub_char templates ----===//
//
// The String and Parser kernels that call back into Elm once per Char (EcoStringOps.td, "String
// callback ops"), which the compiler emits under `stringTemplates` (JVM phase 5 H12; plans/
// jvm-phase5-08-string-templates.md). Natively EcoSpanTemplate expands them over the String's span; on
// the JVM they follow the array recipe (EcoToJvmArray.cpp):
//
//   * With a direct callee (directCallee: the op's captures, then the Char as an i32, then the
//     accumulator for a fold), the op becomes a loop at the call site over the code points of the flat
//     String (eco.runtime.StringLoops.flat: an EStr, a rope's cached flat copy, null for Empty), read
//     with EStr.codePointAt (forward) or EStr.codePointBefore (foldr, backward), which decode as native:
//     a high surrogate followed by a low one is one Char, any other unit (a lone surrogate) a Char of
//     its own value. The callee is called with invokestatic. any and all stop at the first Char that
//     decides them; map and filter append to an eco.runtime.EStrBuilder (appendCodePoint, which writes
//     a kept Char's own units) and build (Empty for no units); is_sub_char reads one Char
//     (StringLoops.subCharAt / subCharNext: -1 outside or rejected, -2 for an accepted newline, else
//     the offset after it).
//   * Without one, the op is the kernel call the switch-off MLIR makes: eco.kernel.elm.String's
//     foldl / foldr (or the twin of the accumulator's kind, foldl$OJO_J ...), any, all, map, filter;
//     eco.kernel.elm.Parser.isSubChar.
//
// Callback order is native's (SPAN_014): first to last, except foldr, last to first.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

constexpr const char *LoopsC = "eco/runtime/StringLoops";
constexpr const char *EStrC = "eco/runtime/EStr";
constexpr const char *EStrDesc = "Leco/runtime/EStr;";
constexpr const char *BuilderC = "eco/runtime/EStrBuilder";
constexpr const char *StringK = "eco/kernel/elm/String";
constexpr const char *ParserK = "eco/kernel/elm/Parser";

} // namespace

std::pair<size_t, size_t> stringDirectShape(llvm::StringRef n) {
    if (n == "eco.string.foldl" || n == "eco.string.foldr") {
        return {2, 2};
    }
    if (n == "eco.string.any" || n == "eco.string.all" || n == "eco.string.map" || n == "eco.string.filter") {
        return {1, 1};
    }
    if (n == "eco.parser.is_sub_char") {
        return {2, 1};
    }
    return {0, 0};
}

bool FunctionConverter::lowerStringTemplateOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    auto [nk, nargs] = stringDirectShape(n);
    if (nk == 0) {
        handled = false;
        return true;
    }
    handled = true;
    if (!op->getAttrOfType<mlir::IntegerAttr>("result_kind") || op->getNumOperands() < 1 + nk || op->getNumResults() != 1) {
        return fail(op, "string template without result_kind, its operands or its result");
    }
    if (const FuncSym *f = directCallee(op, nk, nargs)) {
        return lowerStringDirect(op, *f, nk);
    }
    mlir::Value r = op->getResult(0);
    constexpr const char *OOO = "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;";
    if (n == "eco.string.foldl" || n == "eco.string.foldr") {
        std::string base = n == "eco.string.foldl" ? "foldl" : "foldr";
        SsaKind ak = kindOf(op->getOperand(1), op);
        SsaKind rk = kindOf(r, op);
        const char *twin = ak != rk ? nullptr : ak == SsaKind::I64 ? "$OJO_J" : ak == SsaKind::F64 ? "$ODO_D"
                                                                  : ak == SsaKind::I32 ? "$OCO_C" : nullptr;
        push(op->getOperand(0));
        if (twin) {
            push(op->getOperand(1));
            push(op->getOperand(2));
            std::string d = descOf(ak);
            cb.invokeStatic(StringK, base + twin, "(Ljava/lang/Object;" + d + "Ljava/lang/Object;)" + d);
            pop(r);
            return true;
        }
        pushBoxed(op->getOperand(1));
        push(op->getOperand(2));
        cb.invokeStatic(StringK, base, "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    } else if (n == "eco.parser.is_sub_char") {
        push(op->getOperand(0));
        pushAs(op->getOperand(1), SsaKind::I64, op);
        push(op->getOperand(2));
        cb.invokeStatic(ParserK, "isSubChar", "(Ljava/lang/Object;JLjava/lang/Object;)J");
        pop(r);
        return true;
    } else {
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.invokeStatic(StringK, n.drop_front(std::string("eco.string.").size()).str(), OOO);
    }
    unbox(kindOf(r, op));
    pop(r);
    return true;
}

bool FunctionConverter::lowerStringDirect(mlir::Operation *op, const FuncSym &f, size_t nk) {
    llvm::StringRef n = op->getName().getStringRef();
    mlir::Value r = op->getResult(0);
    mlir::ValueRange captures = op->getOperands().drop_front(1 + nk);
    using Arg = std::pair<std::function<void()>, SsaKind>;
    mlir::Value str = op->getOperand(nk); // the String is the last kernel operand

    // e = StringLoops.flat(str); len = StringLoops.length(e).
    Local e = cb.newLocal(JType::Ref, EStrC);
    Local len = cb.newLocal(JType::Int);
    push(str);
    cb.invokeStatic(LoopsC, "flat", std::string("(Ljava/lang/Object;)") + EStrDesc);
    cb.store(e);

    if (n == "eco.parser.is_sub_char") {
        // cp = subCharAt(e, offset); cp < 0 -> -1; f cp False -> -1; else subCharNext(e, offset, cp).
        Local off = cb.newLocal(JType::Long);
        Local cp = cb.newLocal(JType::Int);
        Local res = cb.newLocal(JType::Long);
        pushAs(op->getOperand(1), SsaKind::I64, op);
        cb.store(off);
        cb.lconst(-1);
        cb.store(res);
        cb.load(e);
        cb.load(off);
        cb.invokeStatic(LoopsC, "subCharAt", std::string("(") + EStrDesc + "J)I");
        cb.store(cp);
        Label end = cb.newLabel();
        cb.load(cp);
        cb.ifZero(Cond::Lt, end);
        SsaKind rk = callDirect(f, captures, {Arg{[this, cp]() { cb.load(cp); }, SsaKind::I32}}, op);
        convertTop(rk, SsaKind::I1, op);
        cb.ifZero(Cond::Eq, end);
        cb.load(e);
        cb.load(off);
        cb.load(cp);
        cb.invokeStatic(LoopsC, "subCharNext", std::string("(") + EStrDesc + "JI)J");
        cb.store(res);
        cb.bind(end);
        cb.load(res);
        convertTop(SsaKind::I64, kindOf(r, op), op);
        pop(r);
        return true;
    }

    cb.load(e);
    cb.invokeStatic(LoopsC, "length", std::string("(") + EStrDesc + ")I");
    cb.store(len);
    Local cp = cb.newLocal(JType::Int);
    Arg ch{[this, cp]() { cb.load(cp); }, SsaKind::I32};
    // i = 0 .. len (or len .. 0): cp = e.codePointAt(i), i += units(cp); body(next, end).
    auto loop = [&](bool down, auto body) {
        Local i = cb.newLocal(JType::Int);
        Label head = cb.newLabel(), end = cb.newLabel();
        if (down) {
            cb.load(len);
        } else {
            cb.iconst(0);
        }
        cb.store(i);
        cb.bind(head);
        cb.load(i);
        if (down) {
            cb.ifZero(Cond::Le, end);
        } else {
            cb.load(len);
            cb.ifICmp(Cond::Ge, end);
        }
        cb.load(e);
        cb.load(i);
        cb.invokeVirtual(EStrC, down ? "codePointBefore" : "codePointAt", "(I)I");
        cb.store(cp);
        // The units of cp: 2 above 0xFFFF, else 1.
        Label one = cb.newLabel(), stepped = cb.newLabel();
        cb.load(cp);
        cb.iconst(0xFFFF);
        cb.ifICmp(Cond::Le, one);
        cb.load(i);
        cb.iconst(down ? -2 : 2);
        cb.op(Op::IAdd);
        cb.store(i);
        cb.goTo(stepped);
        cb.bind(one);
        cb.load(i);
        cb.iconst(down ? -1 : 1);
        cb.op(Op::IAdd);
        cb.store(i);
        cb.bind(stepped);
        body(head, end);
        cb.goTo(head);
        cb.bind(end);
    };

    if (n == "eco.string.foldl" || n == "eco.string.foldr") {
        mlir::Value acc0 = op->getOperand(1);
        SsaKind ak = f.params.back();
        Local acc = cb.newLocal(jtypeOf(ak));
        push(acc0);
        convertTop(kindOf(acc0, op), ak, op);
        cb.store(acc);
        loop(n == "eco.string.foldr", [&](Label, Label) {
            SsaKind rk = callDirect(f, captures, {ch, Arg{[this, acc]() { cb.load(acc); }, ak}}, op);
            convertTop(rk, ak, op);
            cb.store(acc);
        });
        cb.load(acc);
        convertTop(ak, kindOf(r, op), op);
        pop(r);
        return true;
    }
    if (n == "eco.string.any" || n == "eco.string.all") {
        bool any = n == "eco.string.any";
        Local res = cb.newLocal(JType::Int);
        cb.iconst(any ? 0 : 1);
        cb.store(res);
        loop(false, [&](Label next, Label end) {
            SsaKind rk = callDirect(f, captures, {ch}, op);
            convertTop(rk, SsaKind::I1, op);
            // any: continue while False; all: continue while True.
            cb.ifZero(any ? Cond::Eq : Cond::Ne, next);
            cb.iconst(any ? 1 : 0);
            cb.store(res);
            cb.goTo(end);
        });
        cb.load(res);
        convertTop(SsaKind::I1, kindOf(r, op), op);
        pop(r);
        return true;
    }
    // map / filter: an EStrBuilder of len units' capacity.
    bool map = n == "eco.string.map";
    Local b = cb.newLocal(JType::Ref, BuilderC);
    cb.load(len);
    cb.newInit(BuilderC, "(I)V");
    cb.store(b);
    loop(false, [&](Label next, Label) {
        if (map) {
            cb.load(b);
            SsaKind rk = callDirect(f, captures, {ch}, op);
            convertTop(rk, SsaKind::I32, op);
            cb.invokeStatic(LoopsC, "append", "(Leco/runtime/EStrBuilder;I)V");
        } else {
            SsaKind rk = callDirect(f, captures, {ch}, op);
            convertTop(rk, SsaKind::I1, op);
            cb.ifZero(Cond::Eq, next);
            cb.load(b);
            cb.load(cp);
            cb.invokeStatic(LoopsC, "append", "(Leco/runtime/EStrBuilder;I)V");
        }
    });
    cb.load(b);
    cb.invokeVirtual(BuilderC, "build", "()Ljava/lang/Object;");
    convertTop(SsaKind::Ref, kindOf(r, op), op);
    pop(r);
    return true;
}

} // namespace eco::jvm
