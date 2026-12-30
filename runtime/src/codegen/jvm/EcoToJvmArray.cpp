//===- EcoToJvmArray.cpp - The eco.array.* callback templates ------------------------===//
//
// The kernel functions of JsArray that call back into Elm (map, indexedMap, initialize, foldl and foldr) apply a
// closure once for each element. This file avoids that where the callback's function can be called directly, by
// making the kernel function's loop part of the calling method.
//
// If its setting `arrayTemplates` is on, the compiler can emit an array template, one of the ops `eco.array.map`,
// `indexed_map`, `initialize`, `foldl` and `foldr`, in place of a call of the kernel function with all its arguments.
// It keeps the call if the array's type contains a type variable, or if the stages of the callback's type do not take
// exactly the arguments that the template gives. An array here is a JsArray, not an `Array` of elm/core, which is
// built from JsArrays.
//
// On the JVM a JsArray is a plain Java array whose class says what the elements are: `long[]` for Int, `double[]` for
// Float, `int[]` for Char, as code points, and `Object[]` for anything else. The exception is a JsArray without
// elements, which is normally one shared `Object[]` whatever the element type. So a loop can neither cast the array it
// reads to the class it expects nor return a new array as it is. It uses two kinds of function of
// `eco.runtime.JsArrays` instead:
//
//   * A view, such as `longsOf`, gives the array in the class asked for. For an empty array of another class it gives
//     an empty one of the class asked for, and for a non-empty one of another class it throws.
//   * An adopter, such as `ofLongs`, makes a new Java array a JsArray without copying it, so the array must not be
//     written afterwards. For an empty one it gives the shared empty JsArray. If the program runs with
//     `-Deco.arrays.check=true`, it also checks that an `Object[]` holds no Int, Float or Char.
//
// If `directCallee` gives a function, the template becomes a counted loop. The loop goes over the view of the array,
// or for `initialize`, which reads no array, over the indexes below the size. For the ops that read an array the op's
// `elem_kind` decides which view, and for the ops that make one its `result_kind` decides the class of the new one.
// Each round calls the function with the captures first, and boxes or unboxes a value only where its kind differs
// from the one wanted. The loop does not read the callback, so a closure that has no other use need not be created.
// If `directCallee` gives none, the template becomes a call of the kernel function in `eco.kernel.elm.JsArray`, in
// the variant for the kind of the callback's results or of the accumulator, which applies the closure.
//
// Either way the callback is called for the elements first to last, except by `foldr`, which goes last to first. It is
// not called for an empty array or for a size of 0 or less: a fold then gives its initial accumulator and the others
// the empty array.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

/// The class with the views and adopters of JsArrays.
constexpr const char *JsArraysC = "eco/runtime/JsArrays";
/// The class of the JsArray kernel functions. Those called from this file apply the callback's closure.
constexpr const char *JsArrayK = "eco/kernel/elm/JsArray";

/// The class of Java array that holds the elements of one slot letter (EcoToJvmShapes.h), and how to work with it.
/// The strings are literals.
struct ArrayKind {
    const char *desc;   ///< The descriptor of the array class.
    Op load;
    Op store;
    const char *view;   ///< The name of the view in `JsArrays`.
    const char *adopt;  ///< The name of the adopter in `JsArrays`.
};

/// Returns the array class for elements of the slot letter `l`: `J`, `D` or `C`. Any other letter gives `Object[]`.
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

/// Returns the end of the name of the variant of the kernel functions `map`, `indexedMap_Int` and `initialize_Int`
/// for callback results of the slot kind `k`: `_Int` for 1, `_Float` for 2, `_Char` for 3, and an empty string for 0,
/// which is boxed, and any other number. The string is a literal.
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
    // Where `directCallbackUse` returns true, the closure may not have been created, so the conditions there must
    // imply that `directCallee` gives a function here.
    if (const FuncSym *f = directCallee(op, nk, nargs)) {
        return lowerArrayDirect(op, *f, nk);
    }
    mlir::Value r = op->getResult(0);
    // `sfx` is for the kind of the results. The `_Int` that `indexedMap_Int` and `initialize_Int` always have means
    // that their Int parameters are raw.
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
        // Each fold has twins, variants that take and return an Int, Float or Char accumulator raw. The letters in a
        // twin's name are those of its parameters and, after the underscore, of its result.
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

    // Emits code that sets the new locals `arr` and `len` to the view of `array` and its length.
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
    // Returns the callback argument `arr[i]`.
    auto element = [&](Local arr, Local i) {
        return Arg{[this, arr, i, ik]() {
                       cb.load(arr);
                       cb.load(i);
                       cb.op(ik.load);
                   },
                   shapes::kindOfLetter(in)};
    };
    // Emits a loop around the code that `body(i)` emits, with `i` going from 0 to `len - 1`, or back from there to 0
    // if `down`.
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
    // Emits code that sets the op's result to a new array of `len` elements. `value(i)` must emit the code that
    // leaves element `i` on the stack, and return its kind. That code must contain no label or branch, because the
    // array and the index are on the stack below it.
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
        // The accumulator is the last argument of the callback. It is kept in the kind that `f` takes, so that it is
        // converted at most once a round, when `f` returns another kind.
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
    // What is left is eco.array.initialize. `templateSize` gives 0 for a size of 0 or less, and throws if the size is
    // greater than an int can hold.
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
