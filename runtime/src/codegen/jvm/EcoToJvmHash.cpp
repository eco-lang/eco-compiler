//===- EcoToJvmHash.cpp - The value-hash ops -------------------------------------===//
//
// A program can compute the hash of an Elm value in several ways, and compares hashes that were computed in different
// ways, so they must all give the same number for a value. On the JVM that number is the one that the walker gives,
// except that the hash of a `Hashed`, a value paired with its hash, is the hash it holds. The walker is the Java code
// in `eco.runtime.ValueHash` that visits a value of any type and mixes what it finds into a 32-bit running state.
//
// Where the type of a value is known, the front end can often ask for less than a full walk. This file lowers the ops
// with which it asks for hashes, and those that make and read a `Hashed`:
//
//   `eco.hash`          the hash of one value, whose `kind` says what it is
//   `eco.hash.mix`      the walker's step for one field of a known kind, or for a bare marker, a small number that the
//                       walker mixes in to tell one sort of value from another
//   `eco.hash.walk`     the walker itself, resumed for one field of any type
//   `eco.hash.finish`   the last step, which turns the running state into the hash
//   `eco.hashed.view`   the `Hashed` of an object that has just been built
//   `eco.hashed.value`  the value inside a `Hashed`
//
// For a tuple, or a record with fields, the front end normally writes a chain of `mix` and `walk` ops with a `finish`
// at the end. If the type has too many parts, it writes one `eco.hash` of kind `value` instead, which is a full walk.
// A `Hashed` is always a separate object on the JVM.
//
// The arithmetic of the hash is not in this file. Each op becomes one call of a static Java method, with the
// conversions of its operands and results. For `eco.hash` the method gives a whole hash, for the other `eco.hash.*`
// ops it does one part of the walk or the last step, and for the `eco.hashed.*` ops it makes or reads a `Hashed`. The
// methods are in `eco.runtime.HashOps`, in `ValueHash`, and, for reading an Int, Float or Char out of a `Hashed`, in
// `eco.kernel.system.FNV`.
//
// A running state is held in a long. The state that an op returns has zeros in its high 32 bits.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <cstdlib>
#include <cstring>

namespace eco::jvm {

namespace {

/// The Java class, by internal name, with the methods for `eco.hash.mix`, `eco.hash.walk` and `eco.hash.finish`, for
/// `eco.hash` of a Bool, String or `Hashed`, for `eco.hashed.view`, and for `eco.hashed.value` with an object as its
/// result.
constexpr const char *HashOpsC = "eco/runtime/HashOps";
/// The Java class of the walker, which also hashes a single Int, Float or Char, by internal name.
constexpr const char *ValueHashC = "eco/runtime/ValueHash";
/// The Java class whose `value$O_*` methods read a `Hashed` Int, Float or Char without boxing it, by internal name.
constexpr const char *FnvC = "eco/kernel/system/FNV";
/// The descriptor of a method that takes an object and returns a long.
constexpr const char *ObjToJ = "(Ljava/lang/Object;)J";

/// Returns whether `eco.hash` of a Bool or a `Hashed`, and `eco.hash.mix` of a `Hashed`, call the typed helpers in
/// `HashOps`. It is true unless the environment variable `ECO_HASH_INLINE` is exactly `0` at the first call in the
/// process.
///
/// If it is false, those ops call `ValueHash.hash` or `HashOps.walk` instead, which give the same numbers. The other
/// kinds do not depend on it. The native back end reads the same variable, but there it also makes `eco.hash` of an
/// Int, Float or Char call the runtime.
bool hashInlineEnabled() {
    static const bool enabled = [] {
        const char *v = std::getenv("ECO_HASH_INLINE");
        return !(v && std::strcmp(v, "0") == 0);
    }();
    return enabled;
}

} // namespace

bool FunctionConverter::lowerHashOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    auto kindAttr = [&]() -> llvm::StringRef {
        auto k = op->getAttrOfType<mlir::StringAttr>("kind");
        return k ? k.getValue() : llvm::StringRef();
    };

    if (n == "eco.hash") {
        // Each kind gives a number in [1, 2^32). For a `Hashed` it is the stored hash, and `ValueHash.hash` too
        // answers from a stored hash if the object has one.
        llvm::StringRef k = kindAttr();
        mlir::Value v = op->getOperand(0);
        SsaKind vk = kindOf(v, op);
        bool inl = hashInlineEnabled();
        push(v);
        if (k == "int") {
            convertTop(vk, SsaKind::I64, op);
            cb.invokeStatic(ValueHashC, "hashInt", "(J)J");
        } else if (k == "float") {
            convertTop(vk, SsaKind::F64, op);
            cb.invokeStatic(ValueHashC, "hashFloat", "(D)J");
        } else if (k == "char") {
            convertTop(vk, SsaKind::I32, op);
            cb.invokeStatic(ValueHashC, "hashChar", "(I)J");
        } else if (k == "bool" && inl && vk != SsaKind::Ref) {
            cb.invokeStatic(HashOpsC, "hashBool", "(I)J");
        } else if (k == "string") {
            box(vk);
            cb.invokeStatic(HashOpsC, "hashString", ObjToJ);
        } else if (k == "hashed" && inl) {
            box(vk);
            cb.invokeStatic(HashOpsC, "hashHashed", ObjToJ);
        } else if (k == "bool" || k == "value" || k == "hashed") {
            box(vk);
            cb.invokeStatic(ValueHashC, "hash", ObjToJ);
        } else {
            return fail(op, "eco.hash of kind '" + k.str() + "'");
        }
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.hash.mix") {
        if (op->getNumOperands() != 2) {
            return fail(op, "eco.hash.mix without a state and a value");
        }
        llvm::StringRef k = kindAttr();
        mlir::Value state = op->getOperand(0), v = op->getOperand(1);
        SsaKind vk = kindOf(v, op);
        push(state);
        convertTop(kindOf(state, op), SsaKind::I64, op);
        if (k == "marker") {
            auto m = op->getAttrOfType<mlir::IntegerAttr>("marker");
            if (!m) {
                return fail(op, "eco.hash.mix of kind 'marker' without a marker");
            }
            cb.iconst(static_cast<i32>(static_cast<uint32_t>(m.getInt())));
            cb.invokeStatic(HashOpsC, "mixMarker", "(JI)J");
        } else if (k == "int") {
            push(v);
            convertTop(vk, SsaKind::I64, op);
            cb.invokeStatic(HashOpsC, "mixInt", "(JJ)J");
        } else if (k == "float") {
            push(v);
            convertTop(vk, SsaKind::F64, op);
            cb.invokeStatic(HashOpsC, "mixFloat", "(JD)J");
        } else if (k == "char") {
            push(v);
            convertTop(vk, SsaKind::I32, op);
            cb.invokeStatic(HashOpsC, "mixChar", "(JI)J");
        } else if (k == "bool" && vk != SsaKind::Ref) {
            push(v);
            cb.invokeStatic(HashOpsC, "mixBool", "(JI)J");
        } else if (k == "boolword" || k == "bool") {
            pushBoxed(v);
            cb.invokeStatic(HashOpsC, "mixBoolWord", "(JLjava/lang/Object;)J");
        } else if (k == "string") {
            pushBoxed(v);
            cb.invokeStatic(HashOpsC, "mixString", "(JLjava/lang/Object;)J");
        } else if (k == "hashed" && hashInlineEnabled()) {
            pushBoxed(v);
            cb.invokeStatic(HashOpsC, "mixHashed", "(JLjava/lang/Object;)J");
        } else if (k == "hashed") {
            // The walker's step for a `Hashed` looks at neither the items left nor the nesting depth, the two things
            // that limit a walk, so any numbers would do here. Only the state, the low half of the result, is wanted.
            cb.lconst(1);
            pushBoxed(v);
            cb.iconst(0);
            cb.invokeStatic(HashOpsC, "walk", "(JJLjava/lang/Object;I)J");
            cb.lconst(0xFFFFFFFFLL);
            cb.op(Op::LAnd);
        } else {
            return fail(op, "eco.hash.mix of kind '" + k.str() + "'");
        }
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.hash.finish") {
        push(op->getOperand(0));
        convertTop(kindOf(op->getOperand(0), op), SsaKind::I64, op);
        cb.invokeStatic(HashOpsC, "finish", "(J)J");
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.hash.walk") {
        // A Java method returns one value, so `walk` packs two into a long: the state in the low half, and in the
        // high half what is left of the walker's budget of items. An item is an element of a list or array, a field
        // of a record or constructor, an entry of a Dict or SeqDict, or a member of a JSON object. That number can
        // fall below zero, because a record or constructor uses one up after a field that may have taken the last, so
        // its shift is arithmetic.
        auto depth = op->getAttrOfType<mlir::IntegerAttr>("depth");
        if (op->getNumOperands() != 3 || op->getNumResults() != 2 || !depth) {
            return fail(op, "eco.hash.walk without (state, items, value), a depth and two results");
        }
        push(op->getOperand(0));
        convertTop(kindOf(op->getOperand(0), op), SsaKind::I64, op);
        push(op->getOperand(1));
        convertTop(kindOf(op->getOperand(1), op), SsaKind::I64, op);
        pushBoxed(op->getOperand(2));
        cb.iconst(static_cast<i32>(depth.getInt()));
        cb.invokeStatic(HashOpsC, "walk", "(JJLjava/lang/Object;I)J");
        Local packed = cb.newLocal(JType::Long);
        cb.store(packed);
        cb.load(packed);
        cb.lconst(0xFFFFFFFFLL);
        cb.op(Op::LAnd);
        pop(op->getResult(0));
        cb.load(packed);
        cb.iconst(32);
        cb.op(Op::LShr);
        pop(op->getResult(1));
        return true;
    }
    if (n == "eco.hashed.value") {
        mlir::Value r = op->getResult(0);
        push(op->getOperand(0));
        switch (kindOf(r, op)) {
        case SsaKind::I64:
            cb.invokeStatic(FnvC, "value$O_J", "(Ljava/lang/Object;)J");
            break;
        case SsaKind::F64:
            cb.invokeStatic(FnvC, "value$O_D", "(Ljava/lang/Object;)D");
            break;
        case SsaKind::I32:
            cb.invokeStatic(FnvC, "value$O_C", "(Ljava/lang/Object;)I");
            break;
        case SsaKind::Ref:
            cb.invokeStatic(HashOpsC, "value", "(Ljava/lang/Object;)Ljava/lang/Object;");
            break;
        default:
            return fail(op, "eco.hashed.value: result must be !eco.value, i64, f64 or i32");
        }
        pop(r);
        return true;
    }
    if (n == "eco.hashed.view") {
        // The object normally has a hash slot, a field that keeps its own hash. The op's second operand is what
        // native code stores in the slot, where 0 means "not computed yet". It is not used here: `HashOps.view`
        // computes the hash at once, stores it in the slot, and returns a `Hashed` of the object. The slot stays with
        // the object, so hashing that object again needs no walk, but a walk of a value that contains it still visits
        // its fields. An object without a slot, such as a constructor with more than `shapes::MaxTypedArity` fields,
        // is walked and wrapped.
        pushBoxed(op->getOperand(0));
        cb.invokeStatic(HashOpsC, "view", "(Ljava/lang/Object;)Ljava/lang/Object;");
        pop(op->getResult(0));
        return true;
    }
    handled = false;
    return true;
}

} // namespace eco::jvm
