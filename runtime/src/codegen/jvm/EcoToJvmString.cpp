//===- EcoToJvmString.cpp - The eco.string.* and eco.parser.is_sub_char templates ----===//
//
// How the ops that apply a callback to the Chars of a String become JVM code. They are the folds, `any`, `all`, `map`
// and `filter` of String, and the parser's `isSubChar`, which applies its callback to at most one Char.
//
// A kernel function that is given a closure has to call it through the closure. If the op names the callback's
// function and `directCallee` accepts it, code at the call site can call that function itself and does not read the
// closure. The direct call passes the Char unboxed if the function takes it so, and boxed otherwise. So each op has
// two lowerings: `lowerStringDirect` emits such code, a loop except for `isSubChar`, and `lowerStringTemplateOp`
// falls back on a call of the kernel function if there is no function to call directly.
//
// The operands of an op are the callback, then the other operands of the kernel function, with the String last, and
// then the values that the callback captures. A direct call passes the captures, then the Char, then the accumulator if
// the op is a fold.
//
// The code that `lowerStringDirect` emits works on the flat form of the String, an `EStr`, whose UTF-16 units can be
// read by index. For a String that is a rope, a tree of pieces, `StringLoops.flat` makes a flat copy and keeps it in
// the rope, where later calls find it. The empty String has no `EStr` and is represented by null, so only helpers
// that accept null may be given the flat form before the length or the offset has been checked.
//
// The unit of iteration is the code point, not the UTF-16 unit. A high surrogate followed by a low one is one Char,
// and any other surrogate is a Char of its own. The Chars are visited first to last, except in `foldr`, which goes
// from last to first. `any` and `all` stop at the first Char that decides the answer. A program can observe the
// calls, for example through `Debug.log`, so both lowerings make them in the same order.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

/// The class of static helpers for the code emitted here.
constexpr const char *LoopsC = "eco/runtime/StringLoops";
/// The class of a flat, non-empty String.
constexpr const char *EStrC = "eco/runtime/EStr";
/// The type descriptor of `EStrC`.
constexpr const char *EStrDesc = "Leco/runtime/EStr;";
/// The class of the growable buffer in which `map` and `filter` collect their result.
constexpr const char *BuilderC = "eco/runtime/EStrBuilder";
/// The class of the String kernel functions, which are called when there is no direct callee.
constexpr const char *StringK = "eco/kernel/elm/String";
/// The class of the parser kernel functions, called for `isSubChar` when there is no direct callee.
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
        // The kernel has a twin of each fold for an Int, a Float and a Char accumulator, which takes and returns it
        // unboxed. The suffix gives the kinds of the arguments and then of the result: O is an object, J an Int, D a
        // Float and C a Char. If the accumulator is of another kind, or the op's result is not of the accumulator's
        // kind, the accumulator is passed as an object.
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
    mlir::Value str = op->getOperand(nk);

    // The flat String, or null if it is empty.
    Local e = cb.newLocal(JType::Ref, EStrC);
    Local len = cb.newLocal(JType::Int);
    push(str);
    cb.invokeStatic(LoopsC, "flat", std::string("(Ljava/lang/Object;)") + EStrDesc);
    cb.store(e);

    if (n == "eco.parser.is_sub_char") {
        // The result is -1 if the offset is outside the String or the callback rejects the Char there, -2 if it
        // accepts a newline, and otherwise the next offset. `subCharAt` gives -1 for an offset outside the String.
        // For the next offset `subCharNext` adds 2 if the unit at the offset is a surrogate, even a lone one, as the
        // kernel function does, and otherwise 1. After a lone surrogate the result is therefore one unit too far, and
        // can be past the end of the String.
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
    // Emits a loop over the Chars, last to first if `down` is true. Each round stores a Char in `cp`, moves the index
    // past it, and then runs what `body` emits. `body` is given the labels for the next round and for the end of the
    // loop. The empty String gives no round, so its null is not dereferenced.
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
        // A Char above 0xFFFF takes two units, and any other Char takes one.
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
            // `any` goes on while the answers are False, `all` while they are True.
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
    // What is left is `map` and `filter`. The buffer starts with room for as many ASCII units as the String has. It
    // is allocated anew at the first unit that is not ASCII, and whenever a `map` needs more room than it has.
    bool map = n == "eco.string.map";
    Local b = cb.newLocal(JType::Ref, BuilderC);
    cb.load(len);
    cb.newInit(BuilderC, "(I)V");
    cb.store(b);
    loop(false, [&](Label next, Label) {
        if (map) {
            // The buffer stays on the stack while the callback runs. That is allowed only because `callDirect` and
            // `convertTop` emit no label or branch, where the stack would have to be empty.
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
