//===- EcoToJvmCall.cpp - Direct calls and closures ---------------------------===//
//
// eco.call (R1 §8.1): always direct in compiler output; an invokestatic
// through the symbol map, after checking the call's operand and result types
// against the callee's declaration (the check the native path lacks).
// func.call (hand-written fixtures) is the same direct call. An indirect
// eco.call (no callee; the closure first) is a saturated Closure.apply.
//
// Closures (D5; R1 §8.2-8.4; runtime/src/codegen/Passes/EcoToLLVMClosures.cpp):
//
//   * eco.papCreate -> Closure.create(handle of the target's generic entry,
//     arity, boxed captures). `arity` counts captures plus remaining
//     parameters and must equal the target's parameter count. Every slot in
//     self_capture_indices is then patched to the closure itself.
//   * eco.papCreateGroup -> every sibling is created first (its own captures
//     in slots 0..capture_counts[i]-1), then each cross edge (producer,
//     consumer, slot) is patched, as eco_alloc_closure_group_l does.
//   * eco.papExtend -> Closure.apply (apply1..4 for up to four arguments),
//     which decides under-, exact and over-saturation from the closure alone;
//     arguments are boxed by their SSA type and the result unboxed to the op's
//     result type. remaining_arity, _fast_evaluator, _capture_abi, _call_kind
//     and _stage_hint are optimisation hints and are not needed for
//     correctness (D5).
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <optional>

namespace eco::jvm {

bool FunctionConverter::lowerCallOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    if (n == "eco.call" || n == "func.call") {
        return lowerCall(op);
    }
    if (n == "eco.papCreate") {
        return lowerPapCreate(op);
    }
    if (n == "eco.papCreateGroup") {
        return lowerPapCreateGroup(op);
    }
    if (n == "eco.papExtend") {
        return lowerPapExtend(op);
    }
    handled = false;
    return true;
}

bool FunctionConverter::lowerCall(mlir::Operation *op) {
    auto callee = op->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
    if (!callee) {
        // An indirect eco.call: a saturated application of the closure in operand 0
        // (EcoToLLVMClosures.cpp CallOpLowering: remaining_arity must equal the number of new
        // arguments). Closure.apply handles it exactly as eco.papExtend.
        auto ra = op->getAttrOfType<mlir::IntegerAttr>("remaining_arity");
        if (op->getName().getStringRef() != "eco.call" || !ra || op->getNumOperands() < 1 ||
            ra.getInt() != static_cast<int64_t>(op->getNumOperands() - 1) || op->getNumResults() != 1) {
            return fail(op, "indirect call without a remaining_arity equal to its new arguments and one result");
        }
        return lowerPapExtend(op);
    }
    const FuncSym *f = syms.lookup(callee.getValue());
    if (!f) {
        return fail(op, "call to undefined function @" + callee.getValue().str());
    }
    auto ins = f->type.getInputs();
    auto outs = f->type.getResults();
    auto sig = [&]() {
        std::string s = "(";
        for (auto [i, t] : llvm::enumerate(ins)) {
            s += (i ? ", " : "") + typeStr(t);
        }
        s += ") -> (";
        for (auto [i, t] : llvm::enumerate(outs)) {
            s += (i ? ", " : "") + typeStr(t);
        }
        return s + ")";
    };
    auto callSig = [&]() {
        std::string s = "(";
        for (auto [i, v] : llvm::enumerate(op->getOperands())) {
            s += (i ? ", " : "") + typeStr(v.getType());
        }
        s += ") -> (";
        for (auto [i, v] : llvm::enumerate(op->getResults())) {
            s += (i ? ", " : "") + typeStr(v.getType());
        }
        return s + ")";
    };
    bool match = ins.size() == op->getNumOperands() && outs.size() == op->getNumResults();
    for (size_t i = 0; match && i < ins.size(); ++i) {
        match = ins[i] == op->getOperand(static_cast<unsigned>(i)).getType();
    }
    for (size_t i = 0; match && i < outs.size(); ++i) {
        match = outs[i] == op->getResult(static_cast<unsigned>(i)).getType();
    }
    if (!match) {
        return fail(op, "call to @" + f->name + " with types " + callSig() + " does not match its declaration " +
                            sig());
    }
    if (f->wide) {
        pushObjectArray(op->getOperands());
    } else {
        for (mlir::Value v : op->getOperands()) {
            push(v);
        }
    }
    cb.invokeStatic(f->owner, f->method, f->desc);
    if (op->getNumResults() == 1) {
        pop(op->getResult(0));
    }
    return true;
}

namespace {

// The integers of an I64ArrayAttr (ArrayAttr of IntegerAttr) or DenseI64ArrayAttr named `name`.
std::optional<std::vector<int64_t>> i64Array(mlir::Operation *op, llvm::StringRef name) {
    mlir::Attribute a = op->getAttr(name);
    if (auto d = llvm::dyn_cast_or_null<mlir::DenseI64ArrayAttr>(a)) {
        return std::vector<int64_t>(d.asArrayRef().begin(), d.asArrayRef().end());
    }
    if (auto arr = llvm::dyn_cast_or_null<mlir::ArrayAttr>(a)) {
        std::vector<int64_t> v;
        for (mlir::Attribute e : arr) {
            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
            if (!i) {
                return std::nullopt;
            }
            v.push_back(i.getInt());
        }
        return v;
    }
    return std::nullopt;
}

// The FuncSym of a closure target attribute, or nullptr.
const FuncSym *targetOf(const SymbolMap &syms, mlir::Attribute a) {
    auto ref = llvm::dyn_cast_or_null<mlir::FlatSymbolRefAttr>(a);
    return ref ? syms.lookup(ref.getValue()) : nullptr;
}

} // namespace

bool FunctionConverter::lowerPapCreate(mlir::Operation *op) {
    // A closure used only as the callback of list templates that call their callee directly is never
    // read (EcoToJvmList.cpp): it is not built.
    if (op->getNumResults() == 1 && onlyDirectCallback(op->getResult(0))) {
        return true;
    }
    const FuncSym *f = targetOf(syms, op->getAttr("function"));
    auto arity = op->getAttrOfType<mlir::IntegerAttr>("arity");
    auto num_captured = op->getAttrOfType<mlir::IntegerAttr>("num_captured");
    if (!f || !arity || !num_captured) {
        return fail(op, "eco.papCreate without a known function, arity or num_captured");
    }
    if (static_cast<size_t>(arity.getInt()) != f->params.size()) {
        return fail(op, "closure arity " + std::to_string(arity.getInt()) + " differs from the " +
                            std::to_string(f->params.size()) + " parameters of @" + f->name);
    }
    if (static_cast<size_t>(num_captured.getInt()) != op->getNumOperands()) {
        return fail(op, "num_captured differs from the number of captured operands");
    }
    if (!f->needs_entry) {
        return fail(op, "internal: closure target @" + f->name + " has no generic entry");
    }
    mlir::Value r = op->getResult(0);
    if (num_captured.getInt() == 0 && !op->hasAttr("self_capture_indices") && arity.getInt() <= 20) {
        // The shared closure (HEAP_033; JvmSymbols.h).
        cb.invokeStatic(f->entry_owner, f->intern_method, "()Ljava/lang/Object;");
        pop(r);
        return true;
    }
    cb.ldcMethodHandle(RefKind::InvokeStatic, f->entry_owner, f->entry_method, rt::EntryDesc);
    cb.iconst(static_cast<i32>(arity.getInt()));
    pushObjectArray(op->getOperands());
    cb.invokeStatic(rt::Closure, "create", "(Ljava/lang/invoke/MethodHandle;I[Ljava/lang/Object;)Ljava/lang/Object;");
    pop(r);
    if (auto self = op->getAttrOfType<mlir::DenseI64ArrayAttr>("self_capture_indices")) {
        for (int64_t idx : self.asArrayRef()) {
            if (idx < 0 || idx >= num_captured.getInt()) {
                return fail(op, "self_capture_indices entry " + std::to_string(idx) + " is not a capture slot");
            }
            push(r);
            cb.iconst(static_cast<i32>(idx));
            push(r);
            cb.invokeStatic(rt::Closure, "patchSelf", "(Ljava/lang/Object;ILjava/lang/Object;)V");
        }
    }
    return true;
}

bool FunctionConverter::lowerPapCreateGroup(mlir::Operation *op) {
    auto functions = op->getAttrOfType<mlir::ArrayAttr>("functions");
    auto arities_a = i64Array(op, "arities");
    auto num_captured_a = i64Array(op, "num_captured");
    auto capture_counts_a = i64Array(op, "capture_counts");
    auto cross_edges_a = i64Array(op, "cross_edges");
    if (!functions || !arities_a || !num_captured_a || !capture_counts_a || !cross_edges_a) {
        return fail(op, "eco.papCreateGroup without functions, arities, num_captured, capture_counts or cross_edges");
    }
    const std::vector<int64_t> &arities = *arities_a, &num_captured = *num_captured_a,
                               &capture_counts = *capture_counts_a, &e = *cross_edges_a;
    size_t n = functions.size();
    if (static_cast<size_t>(arities.size()) != n || static_cast<size_t>(num_captured.size()) != n ||
        static_cast<size_t>(capture_counts.size()) != n || op->getNumResults() != n ||
        e.size() % 3 != 0) {
        return fail(op, "eco.papCreateGroup attribute lengths disagree");
    }
    size_t operand = 0;
    for (size_t i = 0; i < n; ++i) {
        const FuncSym *f = targetOf(syms, functions[i]);
        if (!f || !f->needs_entry) {
            return fail(op, "eco.papCreateGroup sibling " + std::to_string(i) + " has no known target");
        }
        int64_t arity = arities[i], nc = num_captured[i], cc = capture_counts[i];
        if (static_cast<size_t>(arity) != f->params.size()) {
            return fail(op, "closure arity " + std::to_string(arity) + " differs from the " +
                                std::to_string(f->params.size()) + " parameters of @" + f->name);
        }
        if (cc > nc || nc > arity || operand + static_cast<size_t>(cc) > op->getNumOperands()) {
            return fail(op, "eco.papCreateGroup sibling " + std::to_string(i) + " has inconsistent capture counts");
        }
        cb.ldcMethodHandle(RefKind::InvokeStatic, f->entry_owner, f->entry_method, rt::EntryDesc);
        cb.iconst(static_cast<i32>(arity));
        cb.iconst(static_cast<i32>(nc));
        cb.anewarray(rt::Object);
        for (int64_t k = 0; k < cc; ++k) {
            cb.dup();
            cb.iconst(static_cast<i32>(k));
            pushBoxed(op->getOperand(static_cast<unsigned>(operand++)));
            cb.op(Op::AAStore);
        }
        cb.invokeStatic(rt::Closure, "create",
                        "(Ljava/lang/invoke/MethodHandle;I[Ljava/lang/Object;)Ljava/lang/Object;");
        pop(op->getResult(static_cast<unsigned>(i)));
    }
    if (operand != op->getNumOperands()) {
        return fail(op, "eco.papCreateGroup has more operands than capture_counts accounts for");
    }
    for (size_t k = 0; k < e.size(); k += 3) {
        int64_t producer = e[k], consumer = e[k + 1], slot = e[k + 2];
        if (producer < 0 || static_cast<size_t>(producer) >= n || consumer < 0 || static_cast<size_t>(consumer) >= n ||
            slot < capture_counts[consumer] || slot >= num_captured[consumer]) {
            return fail(op, "eco.papCreateGroup cross edge out of range");
        }
        push(op->getResult(static_cast<unsigned>(consumer)));
        cb.iconst(static_cast<i32>(slot));
        push(op->getResult(static_cast<unsigned>(producer)));
        cb.invokeStatic(rt::Closure, "patchSelf", "(Ljava/lang/Object;ILjava/lang/Object;)V");
    }
    return true;
}

bool FunctionConverter::lowerPapExtend(mlir::Operation *op) {
    mlir::Value closure = op->getOperand(0);
    auto args = op->getOperands().drop_front();
    push(closure);
    static const char *applyN[] = {
        nullptr,
        "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;",
        "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;",
        "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;",
        "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)"
        "Ljava/lang/Object;",
    };
    if (args.size() >= 1 && args.size() <= 4) {
        for (mlir::Value v : args) {
            pushBoxed(v);
        }
        std::string name = "apply" + std::to_string(args.size());
        cb.invokeStatic(rt::Closure, name, applyN[args.size()]);
    } else {
        pushObjectArray(args);
        cb.invokeStatic(rt::Closure, "apply", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
    }
    mlir::Value r = op->getResult(0);
    unbox(kindOf(r, op));
    pop(r);
    return true;
}

} // namespace eco::jvm
