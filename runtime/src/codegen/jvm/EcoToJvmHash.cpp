//===- EcoToJvmHash.cpp - The value-hash ops -------------------------------------===//
//
// eco.hash, eco.hash.mix, eco.hash.finish, eco.hash.walk, eco.hashed.value and eco.hashed.view
// (EcoArithOps.td; JVM phase 5 H10, research RC §4). Natively they lower inline
// (Passes/EcoToLLVMArith.cpp: HashOpLowering 1090-1143, HashMixOpLowering 1151-1208,
// HashWalkOpLowering 1214-1240, HashedValueOpLowering 1247-1281, HashedViewOpLowering 1287-1314,
// HashFinishOpLowering 1319-1330); on the JVM each is one invokestatic of a small typed helper
// that HotSpot inlines: the kernel class eco.kernel.eco.HashOps, or eco.kernel.eco.ValueHash for
// the kinds that were already its entry points. Each helper is the walker's step (CGEN_095), so a
// typed chain, the walker and a hash slot give the same number.
//
//   * A running state is an i64 holding a u32 (every helper's result is zero-extended).
//   * eco.hash.walk has two results: the helper returns them packed as eco_hash_walk does (items
//     in bits 32-63, signed; state in bits 0-31), unpacked here with a mask and an arithmetic
//     shift.
//   * eco.hashed.view returns the Hash.Hashed of a fresh hash_slot construct (a generated
//     <Layout>$H object, EcoToJvmShapes.cpp): HashOps.view fills the object's slot from one walk
//     and wraps it; the slot stays with the object, so a later Hash.hashed of it (FNV.hashed) or a
//     top-level hash reads it. The hash operand (always 0 from the compiler: "not computed yet")
//     is not stored; the slot is filled with the real hash at once instead.
//   * ECO_HASH_INLINE=0 in the environment at lowering time (as natively, valuehash::
//     inlineEnabled) sends eco.hash of a Bool or a Hashed, and eco.hash.mix of a Hashed, through
//     the walker (ValueHash.hash / HashOps.walk) instead of the typed step: the reference that the
//     HashedIdentity tests compare the inline steps with.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <cstdlib>
#include <cstring>

namespace eco::jvm {

namespace {

constexpr const char *HashOpsC = "eco/kernel/eco/HashOps";
constexpr const char *ValueHashC = "eco/kernel/eco/ValueHash";
constexpr const char *FnvC = "eco/kernel/eco/FNV";
constexpr const char *ObjToJ = "(Ljava/lang/Object;)J";

// valuehash::inlineEnabled (EcoToLLVMArith.cpp:1071): false when ECO_HASH_INLINE is "0".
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
        // HashOpLowering: Int, Float, Char: ValueHash.hashInt/hashFloat/hashChar (eco_hash_i64 & co.,
        // bit-exact with the inline code); Bool: HashOps.hashBool; String: HashOps.hashString
        // (eco_hash_string); a Hashed: its stored hash; anything else ValueHash.hash (eco_hash_value,
        // which answers a top-level hash slot). Result in [1, 2^32).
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
        // HashMixOpLowering: the walker's step for one field, from the running state (operand 0).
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
            // The walker's own step (eco_hash_walk with items 1, depth 0), its state half.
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
        // HashWalkOpLowering: eco_hash_walk(state, items, value, depth), packed; state = & 0xFFFFFFFF,
        // items = >> 32 (arithmetic: items may be negative).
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
        // HashedValueOpLowering: the value, boxed for an !eco.value result (Hashed.value), raw for a
        // Hashed Int, Float or Char (the FNV.value twins, which read the raw slot).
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
        // HashedViewOpLowering: the Hash.Hashed of the fresh hash-slotted object (operand 0).
        pushBoxed(op->getOperand(0));
        cb.invokeStatic(HashOpsC, "view", "(Ljava/lang/Object;)Ljava/lang/Object;");
        pop(op->getResult(0));
        return true;
    }
    handled = false;
    return true;
}

} // namespace eco::jvm
