//===- EcoToJvmArray.cpp - The eco.array.* callback templates ------------------------===//
//
// eco.array.map, indexed_map, initialize, foldl and foldr (EcoArrayOps.td; SPAN_008), the JsArray
// kernels that call back into Elm, which the compiler emits under `arrayTemplates` (JVM phase 5
// H11; research RD §2-§4). Natively EcoSpanTemplate expands them into span loops; on the JVM they
// follow the phase-3 list recipe (EcoToJvmList.cpp):
//
//   * With a `callee` the op can call directly (directCallee: a known, not wide, not CAF function of
//     one result taking the op's captures and then the callback's arguments), the op becomes a
//     counted loop at the call site over the array in its element class (`elem_kind`: long[],
//     double[], int[] or Object[], read through JsArrays.longsOf/doublesOf/charsOf/objectsOf, which
//     give the empty array of the class for the shared empty JsArray and throw on a real kind
//     mismatch). Each element goes to `invokestatic` of the callee, captures first, every value at
//     its JVM type (no Closure, no argument array, no box where the kinds agree). A map's results are
//     stored at `result_kind` into a new typed array that JsArrays.ofLongs/... adopts (the shared
//     empty array for none; -Deco.arrays.check verifies it). The callback closure is then not built
//     (directCallbackUse).
//   * Without one, the op is the kernel call the switch-off MLIR makes: eco.kernel.elm.JsArray's
//     map / map_Int / ..., indexedMap_Int[_K], initialize_Int[_K], or foldl / foldr and their typed
//     twins foldl$OJO_J ... by the accumulator's kind (closures-and-calls.md §14), which apply the closure.
//
// Callback order is native's (SPAN_014): first to last, except foldr, last to first. A fold over no
// elements is its accumulator; a map over none, and initialize of a size at most 0, call nothing.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

constexpr const char *JsArraysC = "eco/runtime/JsArrays";
constexpr const char *JsArrayK = "eco/kernel/elm/JsArray";

// The JVM array of a slot letter: descriptor, element load and store, JsArrays view and adopter.
struct ArrayKind {
    const char *desc;   // "[J"
    Op load;            // laload
    Op store;           // lastore
    const char *view;   // JsArrays.longsOf
    const char *adopt;  // JsArrays.ofLongs
};

ArrayKind arrayKindOf(char l) {
    switch (l) {
    case 'J':
        return {"[J", Op::LALoad, Op::LAStore, "longsOf", "ofLongs"};
    case 'D':
        return {"[D", Op::DALoad, Op::DAStore, "doublesOf", "ofDoubles"};
    case 'C':
        return {"[I", Op::IALoad, Op::IAStore, "charsOf", "ofChars"};
    default:
        return {"[Ljava/lang/Object;", Op::AALoad, Op::AAStore, "objectsOf", "ofObjects"};
    }
}

// The kernel variant suffix of a slot kind: _Int, _Float, _Char; "" for boxed.
const char *kindSuffix(int64_t k) {
    switch (k) {
    case 1:
        return "_Int";
    case 2:
        return "_Float";
    case 3:
        return "_Char";
    default:
        return "";
    }
}

} // namespace

std::pair<size_t, size_t> arrayDirectShape(llvm::StringRef n) {
    if (n == "eco.array.map") {
        return {1, 1};
    }
    if (n == "eco.array.indexed_map" || n == "eco.array.foldl" || n == "eco.array.foldr") {
        return {2, 2};
    }
    if (n == "eco.array.initialize") {
        return {2, 1};
    }
    return {0, 0};
}

bool FunctionConverter::lowerArrayOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    auto [nk, nargs] = arrayDirectShape(n);
    if (nk == 0) {
        handled = false;
        return true;
    }
    handled = true;
    auto elem_kind = op->getAttrOfType<mlir::IntegerAttr>("elem_kind");
    auto result_kind = op->getAttrOfType<mlir::IntegerAttr>("result_kind");
    if (!elem_kind || !result_kind || op->getNumOperands() < 1 + nk || op->getNumResults() != 1) {
        return fail(op, "array template without elem_kind, result_kind, its operands or its result");
    }
    if (const FuncSym *f = directCallee(op, nk, nargs)) {
        return lowerArrayDirect(op, *f, nk);
    }
    // Fallback: the kernel (or its typed twin) applies the closure.
    mlir::Value r = op->getResult(0);
    std::string sfx = kindSuffix(result_kind.getInt());
    if (n == "eco.array.map") {
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.invokeStatic(JsArrayK, "map" + sfx, "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    } else if (n == "eco.array.indexed_map") {
        push(op->getOperand(0));
        pushAs(op->getOperand(1), SsaKind::I64, op);
        push(op->getOperand(2));
        cb.invokeStatic(JsArrayK, "indexedMap_Int" + sfx, "(Ljava/lang/Object;JLjava/lang/Object;)Ljava/lang/Object;");
    } else if (n == "eco.array.initialize") {
        pushAs(op->getOperand(1), SsaKind::I64, op);
        pushAs(op->getOperand(2), SsaKind::I64, op);
        push(op->getOperand(0));
        cb.invokeStatic(JsArrayK, "initialize_Int" + sfx, "(JJLjava/lang/Object;)Ljava/lang/Object;");
    } else {
        // foldl / foldr: an Int, Float or Char accumulator (and result) through the twin of its kind.
        std::string base = n == "eco.array.foldl" ? "foldl" : "foldr";
        SsaKind ak = kindOf(op->getOperand(1), op);
        SsaKind rk = kindOf(r, op);
        const char *twin = ak != rk ? nullptr : ak == SsaKind::I64 ? "$OJO_J" : ak == SsaKind::F64 ? "$ODO_D"
                                                                  : ak == SsaKind::I32 ? "$OCO_C" : nullptr;
        push(op->getOperand(0));
        if (twin) {
            push(op->getOperand(1));
            push(op->getOperand(2));
            std::string d = descOf(ak);
            cb.invokeStatic(JsArrayK, base + twin, "(Ljava/lang/Object;" + d + "Ljava/lang/Object;)" + d);
            pop(r);
            return true;
        }
        pushBoxed(op->getOperand(1));
        push(op->getOperand(2));
        cb.invokeStatic(JsArrayK, base, "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    }
    unbox(kindOf(r, op));
    pop(r);
    return true;
}

bool FunctionConverter::lowerArrayDirect(mlir::Operation *op, const FuncSym &f, size_t nk) {
    llvm::StringRef n = op->getName().getStringRef();
    mlir::Value r = op->getResult(0);
    mlir::ValueRange captures = op->getOperands().drop_front(1 + nk);
    char in = shapes::letterOfKind(static_cast<int>(op->getAttrOfType<mlir::IntegerAttr>("elem_kind").getInt()));
    char out = shapes::letterOfKind(static_cast<int>(op->getAttrOfType<mlir::IntegerAttr>("result_kind").getInt()));
    ArrayKind ik = arrayKindOf(in), ok = arrayKindOf(out);
    using Arg = std::pair<std::function<void()>, SsaKind>;

    // arr = JsArrays.<view>(array); len = arr.length.
    auto viewOf = [&](mlir::Value array, Local &arr, Local &len) {
        arr = cb.newLocal(JType::Ref, ik.desc);
        len = cb.newLocal(JType::Int);
        push(array);
        cb.invokeStatic(JsArraysC, ik.view, std::string("(Ljava/lang/Object;)") + ik.desc);
        cb.store(arr);
        cb.load(arr);
        cb.op(Op::ArrayLength);
        cb.store(len);
    };
    // arr[i], read in the element class.
    auto element = [&](Local arr, Local i) {
        return Arg{[this, arr, i, ik]() {
                       cb.load(arr);
                       cb.load(i);
                       cb.op(ik.load);
                   },
                   shapes::kindOfLetter(in)};
    };
    // for (i = 0; i < len; i++) body(i), first to last; or from len - 1 down to 0.
    auto loop = [&](Local len, bool down, auto body) {
        Local i = cb.newLocal(JType::Int);
        Label head = cb.newLabel(), end = cb.newLabel();
        if (down) {
            cb.load(len);
            cb.iconst(1);
            cb.op(Op::ISub);
        } else {
            cb.iconst(0);
        }
        cb.store(i);
        cb.bind(head);
        cb.load(i);
        if (down) {
            cb.ifZero(Cond::Lt, end);
        } else {
            cb.load(len);
            cb.ifICmp(Cond::Ge, end);
        }
        body(i);
        cb.load(i);
        cb.iconst(down ? -1 : 1);
        cb.op(Op::IAdd);
        cb.store(i);
        cb.goTo(head);
        cb.bind(end);
    };
    // result = new <out>[len]; loop storing value(i) at `out`; result adopted by JsArrays.of<...>.
    auto build = [&](Local len, auto value) {
        Local res = cb.newLocal(JType::Ref, ok.desc);
        cb.load(len);
        switch (out) {
        case 'J':
            cb.newArray(ArrayElem::Long);
            break;
        case 'D':
            cb.newArray(ArrayElem::Double);
            break;
        case 'C':
            cb.newArray(ArrayElem::Int);
            break;
        default:
            cb.anewarray(rt::Object);
            break;
        }
        cb.store(res);
        loop(len, false, [&](Local i) {
            cb.load(res);
            cb.load(i);
            SsaKind rk = value(i);
            convertTop(rk, shapes::kindOfLetter(out), op);
            cb.op(ok.store);
        });
        cb.load(res);
        cb.invokeStatic(JsArraysC, ok.adopt, std::string("(") + ok.desc + ")Ljava/lang/Object;");
        convertTop(SsaKind::Ref, kindOf(r, op), op);
        pop(r);
    };

    if (n == "eco.array.foldl" || n == "eco.array.foldr") {
        mlir::Value acc0 = op->getOperand(1);
        SsaKind ak = f.params.back();
        Local acc = cb.newLocal(jtypeOf(ak));
        push(acc0);
        convertTop(kindOf(acc0, op), ak, op);
        cb.store(acc);
        Local arr, len;
        viewOf(op->getOperand(2), arr, len);
        loop(len, n == "eco.array.foldr", [&](Local i) {
            SsaKind rk = callDirect(f, captures, {element(arr, i), Arg{[this, acc]() { cb.load(acc); }, ak}}, op);
            convertTop(rk, ak, op);
            cb.store(acc);
        });
        cb.load(acc);
        convertTop(ak, kindOf(r, op), op);
        pop(r);
        return true;
    }
    if (n == "eco.array.map") {
        Local arr, len;
        viewOf(op->getOperand(1), arr, len);
        build(len, [&](Local i) { return callDirect(f, captures, {element(arr, i)}, op); });
        return true;
    }
    if (n == "eco.array.indexed_map") {
        Local offset = cb.newLocal(JType::Long);
        pushAs(op->getOperand(1), SsaKind::I64, op);
        cb.store(offset);
        Local arr, len;
        viewOf(op->getOperand(2), arr, len);
        build(len, [&](Local i) {
            Arg index{[this, offset, i]() {
                          cb.load(offset);
                          cb.load(i);
                          cb.op(Op::I2L);
                          cb.op(Op::LAdd);
                      },
                      SsaKind::I64};
            return callDirect(f, captures, {index, element(arr, i)}, op);
        });
        return true;
    }
    // eco.array.initialize: len = JsArrays.templateSize(size) (0 for size <= 0); f (offset + i).
    Local offset = cb.newLocal(JType::Long);
    Local len = cb.newLocal(JType::Int);
    pushAs(op->getOperand(2), SsaKind::I64, op);
    cb.store(offset);
    pushAs(op->getOperand(1), SsaKind::I64, op);
    cb.invokeStatic(JsArraysC, "templateSize", "(J)I");
    cb.store(len);
    build(len, [&](Local i) {
        Arg index{[this, offset, i]() {
                      cb.load(offset);
                      cb.load(i);
                      cb.op(Op::I2L);
                      cb.op(Op::LAdd);
                  },
                  SsaKind::I64};
        return callDirect(f, captures, {index}, op);
    });
    return true;
}

} // namespace eco::jvm
