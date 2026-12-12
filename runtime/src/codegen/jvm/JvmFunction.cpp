//===- JvmFunction.cpp - Lowering one eco function: values and control flow -===//
//
// Control flow follows R1 §5 (design_docs/jvm-backend/research/R1-dialect.md):
// bodies are single blocks; eco.case, scf.while and scf.if nest regions; the
// only terminators are eco.return (function level), eco.yield, scf.condition
// and scf.yield. Every branch happens with an empty operand stack (D6).
//
//===----------------------------------------------------------------------===//

#include "JvmFunction.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/Block.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Region.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <map>
#include <set>

namespace eco::jvm {

FunctionLowerer::FunctionLowerer(const SymbolMap &syms, ClassWriter &cw, const FuncSym &fn)
    : syms(syms), cw(cw), fn(fn), cb(cw, Acc::Public | Acc::Static, fn.method, fn.desc) {}

// ========== Values ==========

SsaKind FunctionLowerer::kindOf(mlir::Value v, mlir::Operation *where) {
    auto k = ssaKind(v.getType());
    if (!k) {
        fail(where, "value of type " + typeStr(v.getType()) + " is not supported by the JVM backend");
        return SsaKind::Ref;
    }
    return *k;
}

Local FunctionLowerer::local(mlir::Value v) {
    auto it = locals.find(v);
    if (it != locals.end()) {
        return it->second;
    }
    mlir::Operation *where = v.getDefiningOp();
    if (!where) {
        where = v.getParentBlock() ? v.getParentBlock()->getParentOp() : nullptr;
    }
    Local l = cb.newLocal(jtypeOf(kindOf(v, where)));
    locals[v] = l;
    return l;
}

void FunctionLowerer::bindLocal(mlir::Value v, Local l) { locals[v] = l; }

void FunctionLowerer::push(mlir::Value v) {
    mlir::Operation *def = v.getDefiningOp();
    if (def && isRemat(def)) {
        emitConstant(def);
    } else if (def && sunk.contains(def)) {
        emitProjection(def);
    } else if (auto it = wide_params.find(v); it != wide_params.end()) {
        cb.load(cb.param(0));
        cb.iconst(static_cast<i32>(it->second));
        cb.op(Op::AALoad);
        unbox(fn.params[it->second]);
    } else if (!forwarded.contains(v)) {
        cb.load(local(v));
    }
    // A forwarded value is already on the stack: its producer left it there.
}

void FunctionLowerer::pop(mlir::Value v) {
    if (!forwarded.contains(v)) {
        cb.store(local(v));
    }
}

void FunctionLowerer::callRt(const char *name, const char *desc) { cb.invokeStatic(rt::Rt, name, desc); }

void FunctionLowerer::box(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        callRt("boxInt", "(J)Ljava/lang/Object;");
        break;
    case SsaKind::F64:
        callRt("boxFloat", "(D)Ljava/lang/Object;");
        break;
    case SsaKind::I32:
        // An i32 reaching the heap is a Char (JvmTypes.h).
        callRt("boxChar", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::I1:
        callRt("boxBool", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::Ref:
        break;
    }
}

void FunctionLowerer::unbox(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        callRt("unboxInt", "(Ljava/lang/Object;)J");
        break;
    case SsaKind::F64:
        callRt("unboxFloat", "(Ljava/lang/Object;)D");
        break;
    case SsaKind::I32:
        callRt("unboxChar", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::I1:
        callRt("unboxBool", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::Ref:
        break;
    }
}

void FunctionLowerer::pushBoxed(mlir::Value v) {
    push(v);
    box(kindOf(v, v.getDefiningOp()));
}

void FunctionLowerer::pushObjectArray(mlir::ValueRange vals) {
    cb.iconst(static_cast<i32>(vals.size()));
    cb.anewarray(rt::Object);
    for (auto [i, v] : llvm::enumerate(vals)) {
        cb.dup();
        cb.iconst(static_cast<i32>(i));
        pushBoxed(v);
        cb.op(Op::AAStore);
    }
}

void FunctionLowerer::condToBool(mlir::Value dest, llvm::function_ref<void(Label)> branch) {
    Label t = cb.newLabel(), end = cb.newLabel();
    branch(t);
    cb.iconst(0);
    pop(dest);
    cb.goTo(end);
    cb.bind(t);
    cb.iconst(1);
    pop(dest);
    cb.bind(end);
}

// ========== Errors ==========

bool FunctionLowerer::fail(mlir::Operation *op, const std::string &msg) {
    if (error.empty()) {
        std::string where = op ? " ('" + op->getName().getStringRef().str() + "')" : "";
        error = msg + where + " in @" + fn.name;
    }
    return false;
}

bool FunctionLowerer::unsupported(mlir::Operation *op) {
    if (!error.empty()) {
        return false;
    }
    std::string name = op->getName().getStringRef().str();
    error = "unsupported op '" + name + "' in @" + fn.name;
    std::string hint = profileHintFor(name);
    if (!hint.empty()) {
        error += " (JVM profile: " + hint + ")";
    }
    return false;
}

std::string profileHintFor(llvm::StringRef n) {
    if (n == "eco.tag_word" || n == "eco.untag" || n == "eco.word_tag") {
        return "repr.taggedUnions=false";
    }
    if (n == "eco.is_word" || n == "eco.constant.spare") {
        return "repr.nullableMaybe=false";
    }
    if (n.starts_with("eco.hash") || n.starts_with("eco.hashed")) {
        return "hashIntrinsic=false, hashedSpine=false";
    }
    if ((n.starts_with("eco.span.") && n != "eco.span.length") || n == "eco.string.shape" || n == "eco.string.width" ||
        n == "eco.string.rest_view" || n == "eco.string.flat" || n.starts_with("eco.string.utf8")) {
        return "spanIntrinsics=false";
    }
    if (n.starts_with("eco.bytes.")) {
        return "bytesFusion.enabled=false";
    }
    if (n == "eco.array.map" || n == "eco.array.indexed_map" || n == "eco.array.initialize" ||
        n == "eco.array.foldl" || n == "eco.array.foldr") {
        return "arrayTemplates=false";
    }
    if (n.starts_with("eco.list.") && n != "eco.list.append") {
        return "chunk-internal list ops are never compiler output";
    }
    if (n.starts_with("eco.string.") ) {
        return "string templates (no switch known)";
    }
    if (n == "eco.joinpoint" || n == "eco.jump" || n.starts_with("cf.")) {
        return "not emitted by the compiler";
    }
    if (n == "eco.incref" || n == "eco.decref" || n == "eco.decref_shallow" || n == "eco.free" ||
        n == "eco.reset" || n == "eco.reset_ref" || n.starts_with("eco.allocate")) {
        return "reference counting and allocation ops are never compiler output";
    }
    if (n == "eco.project.closure" || n == "eco.make.closure" || n == "eco.make.closure_env") {
        return "closure-environment ops are not compiler output under the profile";
    }
    return "";
}

// ========== Structure ==========

namespace {

// True when the lowering of `op` (one result) ends by popping that result into its local, with
// no label or branch after computing it, so the value may instead stay on the stack. Compares
// materialise their i1 through branches; region ops, select and closures with self-captures do
// more work after the store.
bool endsWithPop(mlir::Operation *op) {
    if (op->getNumResults() != 1 || op->getNumRegions() != 0) {
        return false;
    }
    llvm::StringRef n = op->getName().getStringRef();
    if (n.ends_with(".eq") || n.ends_with(".ne") || n.ends_with(".lt") || n.ends_with(".le") ||
        n.ends_with(".gt") || n.ends_with(".ge") || n == "arith.cmpi" || n == "arith.cmpf" || n == "arith.select" ||
        n == "eco.expect") {
        return false;
    }
    if (n == "eco.papCreate" && op->hasAttr("self_capture_indices")) {
        return false;
    }
    return true;
}

// The operand that the lowering of `op` pushes as its very first stack action, or -1 when it
// pushes something else first (an array, a tag, a method handle), pushes the operand more than
// once, or not at all.
int firstPushedOperand(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    if (op->getNumOperands() == 0) {
        return -1;
    }
    if (n == "eco.int.shl" || n == "eco.int.shr" || n == "eco.int.shru") {
        return 1;
    }
    if (n == "eco.dbg") {
        return op->getNumOperands() == 2 ? 1 : -1;
    }
    if (n == "eco.construct.record" || n == "eco.construct.custom" || n == "eco.make.custom" ||
        n == "eco.papCreate" || n == "eco.papCreateGroup") {
        return -1;
    }
    if (n == "arith.cmpf" || n == "eco.list.filter_map") {
        // Pushes an operand twice, or something else first.
        return -1;
    }
    if (n == "eco.call") {
        // A wide callee takes one Object[] (pushed first).
        return -2;
    }
    if (n == "eco.case") {
        auto kind = op->getAttrOfType<mlir::StringAttr>("case_kind");
        if (op->getNumRegions() < 2 || !kind || kind.getValue() == "str") {
            return -1;
        }
        if (op->getOperand(0).getType().isInteger(64) && op->getNumRegions() != 2) {
            return -1;
        }
        return 0;
    }
    if (n == "scf.condition") {
        return op->getNumOperands() > 1 ? 1 : 0;
    }
    if (n.starts_with("eco.") || n.starts_with("arith.") || n.starts_with("scf.")) {
        return 0;
    }
    return -1;
}

} // namespace

bool FunctionLowerer::isRemat(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    if (n == "eco.constant" || n == "eco.constant.null_cons") {
        return true;
    }
    if (n == "eco.string_literal") {
        auto v = op->getAttrOfType<mlir::StringAttr>("value");
        return v && modifiedUtf8Length(v.getValue()).has_value();
    }
    if (n == "arith.constant") {
        mlir::Type t = op->getResult(0).getType();
        mlir::Attribute a = op->getAttr("value");
        if (t.isF64()) {
            return llvm::isa_and_nonnull<mlir::FloatAttr>(a);
        }
        return (t.isInteger(64) || t.isInteger(32) || t.isInteger(1)) && llvm::isa_and_nonnull<mlir::IntegerAttr>(a);
    }
    return false;
}

void FunctionLowerer::computeForwarding(mlir::Block &block) {
    // Projections used once in this block are emitted at that use.
    for (mlir::Operation &op : block.getOperations()) {
        if (isProjection(&op) && op.getNumResults() == 1 && op.getResult(0).hasOneUse() &&
            op.getResult(0).user_begin()->getBlock() == &block) {
            sunk.insert(&op);
        }
    }
    // The emitting ops of the block in order (rematerialised constants and sunk projections emit
    // nothing where they stand).
    std::vector<mlir::Operation *> ops;
    for (mlir::Operation &op : block.getOperations()) {
        if (!isRemat(&op) && !sunk.contains(&op)) {
            ops.push_back(&op);
        }
    }
    for (size_t i = 0; i + 1 < ops.size(); ++i) {
        mlir::Operation *def = ops[i];
        mlir::Operation *user = ops[i + 1];
        if (!endsWithPop(def)) {
            continue;
        }
        mlir::Value v = def->getResult(0);
        if (!v.hasOneUse() || *v.user_begin() != user) {
            continue;
        }
        int k = firstPushedOperand(user);
        if (k == -2) {
            // eco.call: operand 0 first, unless the callee is wide.
            auto callee = user->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
            const FuncSym *f = callee ? syms.lookup(callee.getValue()) : nullptr;
            k = (f && !f->wide) ? 0 : -1;
        }
        if (k >= 0 && static_cast<unsigned>(k) < user->getNumOperands() && user->getOperand(k) == v) {
            forwarded.insert(v);
        }
    }
}

// Linear-scan assignment of locals (JvmFunction.h). Ops are numbered in the order the lowering
// emits them (pre-order: an op, then its regions' ops); each value that needs a local gets the
// interval from its first reference (its definition; results of region ops and their regions'
// block arguments are defined at the region op) to its last reference, where the stores of
// eco.yield, scf.yield and scf.condition into the values they define count as references. A value
// referenced inside an scf.while that it was defined before lives to the end of the loop (the next
// iteration reads it again). Two values share a local only when one's interval ends strictly before
// the other's begins; the lowest free slot of the type is taken first, which keeps slot indices
// small (no `wide` loads and stores) and the default-initialising prologue short.
void FunctionLowerer::allocateLocals(mlir::Block &entry) {
    llvm::DenseMap<mlir::Operation *, unsigned> pos;
    llvm::DenseMap<mlir::Operation *, unsigned> loop_end;
    unsigned next = 0;
    std::function<void(mlir::Operation *)> number = [&](mlir::Operation *op) {
        pos[op] = next++;
        for (mlir::Region &r : op->getRegions()) {
            for (mlir::Block &b : r) {
                for (mlir::Operation &o : b) {
                    number(&o);
                }
            }
        }
        llvm::StringRef on = op->getName().getStringRef();
        if (on == "scf.while" || on == "eco.list.filter_map") {
            loop_end[op] = next - 1;
        }
    };
    for (mlir::Operation &o : entry) {
        number(&o);
    }

    // While results share the locals of the after region's arguments (lowerWhile).
    llvm::DenseMap<mlir::Value, mlir::Value> alias;
    for (auto &[op, end] : loop_end) {
        (void)end;
        if (op->getName().getStringRef() == "scf.while" && op->getNumRegions() == 2 &&
            op->getRegion(1).hasOneBlock()) {
            mlir::Block &after = op->getRegion(1).front();
            for (auto [r, a] : llvm::zip(op->getResults(), after.getArguments())) {
                if (r.getType() == a.getType()) {
                    alias[r] = a;
                }
            }
        }
    }

    struct Interval {
        mlir::Value value; // Representative value.
        unsigned start;    // First reference.
        unsigned end;      // Last reference (loop-extended).
    };
    std::vector<Interval> ivs;
    llvm::DenseMap<mlir::Value, size_t> iv_index;
    std::vector<mlir::Operation *> loops; // Enclosing scf.while ops of the current position.

    auto needsLocal = [&](mlir::Value v) {
        if (forwarded.contains(v) || wide_params.count(v)) {
            return false;
        }
        if (auto arg = llvm::dyn_cast<mlir::BlockArgument>(v); arg && arg.getOwner() == &entry) {
            return false; // A parameter: its own slot.
        }
        mlir::Operation *def = v.getDefiningOp();
        return !(def && (isRemat(def) || sunk.contains(def)));
    };
    auto ref = [&](mlir::Value v, unsigned p) {
        if (!needsLocal(v)) {
            return;
        }
        if (auto it = alias.find(v); it != alias.end()) {
            v = it->second;
        }
        auto [it, inserted] = iv_index.try_emplace(v, ivs.size());
        if (inserted) {
            ivs.push_back(Interval{v, p, p});
        }
        Interval &iv = ivs[it->second];
        iv.end = std::max(iv.end, p);
        for (mlir::Operation *l : loops) {
            if (iv.start < pos[l]) {
                iv.end = std::max(iv.end, loop_end[l]);
            }
        }
    };
    std::function<void(mlir::Value, unsigned)> use = [&](mlir::Value v, unsigned p) {
        mlir::Operation *def = v.getDefiningOp();
        if (def && sunk.contains(def)) {
            // A sunk projection reads its container where it is used.
            for (mlir::Value x : def->getOperands()) {
                use(x, p);
            }
            return;
        }
        ref(v, p);
    };
    std::function<void(mlir::Operation *)> scan = [&](mlir::Operation *op) {
        unsigned p = pos[op];
        llvm::StringRef n = op->getName().getStringRef();
        if (!isRemat(op) && !sunk.contains(op)) {
            for (mlir::Value r : op->getResults()) {
                ref(r, p);
            }
            for (mlir::Region &rg : op->getRegions()) {
                for (mlir::Block &b : rg) {
                    for (mlir::BlockArgument a : b.getArguments()) {
                        ref(a, p);
                    }
                }
            }
            // eco.list.filter_map reads its callback in every iteration of its inline loop.
            unsigned operand_pos = n == "eco.list.filter_map" ? loop_end[op] : p;
            for (mlir::Value x : op->getOperands()) {
                use(x, operand_pos);
            }
            // Terminators store into the values their parent defines.
            mlir::Operation *parent = op->getParentOp();
            if (n == "eco.yield" || (n == "scf.yield" && parent && parent->getName().getStringRef() == "scf.if")) {
                for (mlir::Value r : parent->getResults()) {
                    ref(r, p);
                }
            } else if (n == "scf.yield" && parent && parent->getNumRegions() == 2) {
                for (mlir::BlockArgument a : parent->getRegion(0).front().getArguments()) {
                    ref(a, p);
                }
            } else if (n == "scf.condition" && parent && parent->getNumRegions() == 2 &&
                       parent->getRegion(1).hasOneBlock()) {
                for (mlir::BlockArgument a : parent->getRegion(1).front().getArguments()) {
                    ref(a, p);
                }
            }
        }
        bool is_loop = n == "scf.while" || n == "eco.list.filter_map";
        if (is_loop) {
            loops.push_back(op);
        }
        for (mlir::Region &r : op->getRegions()) {
            for (mlir::Block &b : r) {
                for (mlir::Operation &o : b) {
                    scan(&o);
                }
            }
        }
        if (is_loop) {
            loops.pop_back();
        }
    };
    for (mlir::Operation &o : entry) {
        scan(&o);
    }

    // Linear scan. Intervals were created in order of their start.
    struct Active {
        unsigned end;
        Local local;
    };
    std::vector<Active> active;
    std::map<JType, std::map<u16, Local>> free_slots;
    for (const Interval &iv : ivs) {
        for (size_t i = 0; i < active.size();) {
            if (active[i].end < iv.start) {
                free_slots[active[i].local.type].emplace(active[i].local.slot, active[i].local);
                active[i] = active.back();
                active.pop_back();
            } else {
                ++i;
            }
        }
        JType t = jtypeOf(kindOf(iv.value, iv.value.getDefiningOp()));
        auto &pool = free_slots[t];
        Local l;
        if (!pool.empty()) {
            l = pool.begin()->second;
            pool.erase(pool.begin());
        } else {
            l = cb.newLocal(t);
        }
        locals[iv.value] = l;
        active.push_back(Active{iv.end, l});
    }
    for (auto &[r, a] : alias) {
        if (auto it = locals.find(a); it != locals.end()) {
            locals[r] = it->second;
        }
    }
}

bool FunctionLowerer::lowerBlock(mlir::Block &block, mlir::Operation *&term) {
    term = nullptr;
    for (mlir::Operation &op : block.getOperations()) {
        if (op.hasTrait<mlir::OpTrait::IsTerminator>()) {
            term = &op;
            break;
        }
        if (!lowerOp(&op)) {
            return false;
        }
        if (cb.hasError()) {
            return fail(&op, cb.error()->message);
        }
    }
    if (!term) {
        return fail(block.getParentOp(), "block without a terminator");
    }
    return true;
}

bool FunctionLowerer::lowerOp(mlir::Operation *op) {
    if (isRemat(op) || sunk.contains(op)) {
        // Emitted at each use (push).
        return true;
    }
    llvm::StringRef n = op->getName().getStringRef();
    if (n == "eco.case") {
        return lowerCase(op);
    }
    if (n == "scf.while") {
        return lowerWhile(op);
    }
    if (n == "scf.if") {
        return lowerIf(op);
    }
    bool handled = false;
    bool ok = lowerScalarOp(op, handled);
    if (!handled) {
        ok = lowerArithOp(op, handled);
    }
    if (!handled) {
        ok = lowerHeapOp(op, handled);
    }
    if (!handled) {
        ok = lowerCallOp(op, handled);
    }
    if (!handled) {
        ok = lowerListOp(op, handled);
    }
    if (!handled) {
        return unsupported(op);
    }
    return ok;
}

std::string FunctionLowerer::run() {
    mlir::func::FuncOp f = fn.op;
    mlir::Block &entry = f.getBody().front();
    if (!f.getBody().hasOneBlock()) {
        return "@" + fn.name + " has more than one block; the JVM backend needs structured control flow";
    }
    // Parameters.
    if (entry.getNumArguments() != fn.params.size()) {
        return "@" + fn.name + ": entry block arguments do not match the signature";
    }
    if (fn.wide) {
        // (Object[] args): each use of argument i reads args[i] (push), with no local.
        for (auto [i, arg] : llvm::enumerate(entry.getArguments())) {
            wide_params[arg] = static_cast<unsigned>(i);
        }
    } else {
        for (auto [i, arg] : llvm::enumerate(entry.getArguments())) {
            bindLocal(arg, cb.param(i));
        }
    }
    f->walk([&](mlir::Block *b) { computeForwarding(*b); });
    allocateLocals(entry);
    if (!error.empty()) {
        return error;
    }
    // CAF memo (CGEN_068): return the cached value when set; the body's eco.return stores it.
    // As natively, nothing guards re-entry: a thunk that refers to itself recomputes.
    if (fn.caf) {
        Label compute = cb.newLabel();
        cb.getStatic(fn.owner, fn.caf_field, rt::ObjDesc);
        cb.ifNull(compute);
        cb.getStatic(fn.owner, fn.caf_field, rt::ObjDesc);
        cb.returnValue();
        cb.bind(compute);
    }
    mlir::Operation *term = nullptr;
    if (lowerBlock(entry, term)) {
        lowerReturn(term);
    }
    if (!error.empty()) {
        return error;
    }
    Result<MethodInfo> m = cb.finish();
    if (!m) {
        return "@" + fn.name + ": " + m.error().message;
    }
    code_length = m->code_length;
    if (Status s = cw.addMethod(std::move(*m)); !s) {
        return "@" + fn.name + ": " + s.error().message;
    }
    return "";
}

bool FunctionLowerer::lowerReturn(mlir::Operation *op) {
    if (op->getName().getStringRef() == "eco.crash") {
        push(op->getOperand(0));
        cb.invokeStatic(rt::Rt, "crash", "(Ljava/lang/Object;)Ljava/lang/Error;");
        cb.athrow();
        return true;
    }
    if (op->getName().getStringRef() != "eco.return") {
        return fail(op, "function body ends in an unexpected terminator");
    }
    auto results = fn.type.getResults();
    if (op->getNumOperands() != results.size()) {
        return fail(op, "returns " + std::to_string(op->getNumOperands()) + " values; the function declares " +
                            std::to_string(results.size()));
    }
    for (auto [v, t] : llvm::zip(op->getOperands(), results)) {
        if (v.getType() != t) {
            return fail(op, "returns " + typeStr(v.getType()) + " where the function declares " + typeStr(t));
        }
    }
    if (results.empty()) {
        cb.returnValue();
        return true;
    }
    push(op->getOperand(0));
    if (fn.caf) {
        cb.dup();
        cb.putStatic(fn.owner, fn.caf_field, rt::ObjDesc);
    }
    cb.returnValue();
    return true;
}

bool FunctionLowerer::storeYield(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests) {
    if (vals.size() != dests.size()) {
        return fail(term, "yields " + std::to_string(vals.size()) + " values for " + std::to_string(dests.size()) +
                              " results");
    }
    // No yield operand is ever one of its destinations (each destination is a fresh SSA value
    // defined by the region's parent op or a block argument of another region), so the stores
    // can be sequential.
    for (auto [v, d] : llvm::zip(vals, dests)) {
        SsaKind kv = kindOf(v, term), kd = kindOf(d, term);
        if (kv != kd) {
            return fail(term, "yields " + typeStr(v.getType()) + " for a result of type " + typeStr(d.getType()));
        }
        push(v);
        pop(d);
    }
    return true;
}

bool FunctionLowerer::lowerYieldRegion(mlir::Region &region, llvm::StringRef terminator_name,
                                       mlir::ValueRange dests) {
    if (!region.hasOneBlock()) {
        return fail(region.getParentOp(), "region without exactly one block");
    }
    mlir::Block &b = region.front();
    if (b.getNumArguments() != 0) {
        return fail(region.getParentOp(), "region block with arguments");
    }
    mlir::Operation *term = nullptr;
    if (!lowerBlock(b, term)) {
        return false;
    }
    if (term->getName().getStringRef() == "eco.crash") {
        push(term->getOperand(0));
        cb.invokeStatic(rt::Rt, "crash", "(Ljava/lang/Object;)Ljava/lang/Error;");
        cb.athrow();
        return true;
    }
    if (term->getName().getStringRef() != terminator_name) {
        return fail(term, "region ends in '" + term->getName().getStringRef().str() + "', expected '" +
                              terminator_name.str() + "'");
    }
    return storeYield(term, term->getOperands(), dests);
}

// eco.case (R1 §5.1): one region per tag, the last region is the default; ctor cases compare
// Rt.getTag (Custom tag, True 1, False 0, NullCons tag, Empty 0xFFFD) or an i1 directly; str cases
// compare the scrutinee with string_patterns by string equality.
bool FunctionLowerer::lowerCase(mlir::Operation *op) {
    auto tags_attr = op->getAttrOfType<mlir::DenseI64ArrayAttr>("tags");
    auto kind_attr = op->getAttrOfType<mlir::StringAttr>("case_kind");
    if (!tags_attr || !kind_attr) {
        return fail(op, "eco.case without tags or case_kind");
    }
    llvm::ArrayRef<int64_t> tags = tags_attr.asArrayRef();
    llvm::StringRef kind = kind_attr.getValue();
    size_t n = op->getNumRegions();
    if (n == 0 || tags.size() != n) {
        return fail(op, "eco.case with " + std::to_string(n) + " regions and " + std::to_string(tags.size()) +
                            " tags");
    }
    mlir::Value scrut = op->getOperand(0);
    SsaKind sk = kindOf(scrut, op);
    std::vector<Label> region_labels;
    for (size_t i = 0; i < n; ++i) {
        region_labels.push_back(cb.newLabel());
    }
    Label end = cb.newLabel();

    if (n > 1) {
        if (kind == "str") {
            auto pats = op->getAttrOfType<mlir::ArrayAttr>("string_patterns");
            if (!pats || pats.size() != n - 1 || sk != SsaKind::Ref) {
                return fail(op, "string case needs an !eco.value scrutinee and " + std::to_string(n - 1) +
                                    " string_patterns");
            }
            for (size_t i = 0; i + 1 < n; ++i) {
                auto s = llvm::dyn_cast<mlir::StringAttr>(pats[i]);
                if (!s) {
                    return fail(op, "string_patterns entry is not a string");
                }
                push(scrut);
                cb.ldcString(s.getValue());
                callRt("stringEq", "(Ljava/lang/Object;Ljava/lang/Object;)I");
                cb.ifZero(Cond::Ne, region_labels[i]);
            }
            cb.goTo(region_labels[n - 1]);
        } else if (sk == SsaKind::I64) {
            if (kind != "int") {
                return fail(op, "case_kind '" + kind.str() + "' on an i64 scrutinee");
            }
            for (size_t i = 0; i + 1 < n; ++i) {
                push(scrut);
                cb.lconst(tags[i]);
                cb.op(Op::LCmp);
                cb.ifZero(Cond::Eq, region_labels[i]);
            }
            cb.goTo(region_labels[n - 1]);
        } else {
            // An int key: get_tag of a value, an i1 or an i32 (chr).
            if (sk == SsaKind::Ref) {
                if (kind != "ctor") {
                    return fail(op, "case_kind '" + kind.str() + "' on an !eco.value scrutinee");
                }
            } else if (sk == SsaKind::I1) {
                if (kind != "bool" && kind != "ctor") {
                    return fail(op, "case_kind '" + kind.str() + "' on an i1 scrutinee");
                }
            } else if (sk == SsaKind::I32) {
                if (kind != "chr" && kind != "int" && kind != "ctor") {
                    return fail(op, "case_kind '" + kind.str() + "' on an i32 scrutinee");
                }
            } else {
                return fail(op, "eco.case on a scrutinee of type " + typeStr(scrut.getType()));
            }
            for (size_t i = 0; i + 1 < n; ++i) {
                if (tags[i] < INT32_MIN || tags[i] > INT32_MAX) {
                    return fail(op, "case tag " + std::to_string(tags[i]) + " does not fit 32 bits");
                }
            }
            push(scrut);
            if (sk == SsaKind::Ref) {
                callRt("getTag", "(Ljava/lang/Object;)I");
            }
            if (n == 2) {
                // Region 0 on a match, else the default: branch to the default on a mismatch.
                i32 t0 = static_cast<i32>(tags[0]);
                if (t0 == 0) {
                    cb.ifZero(Cond::Ne, region_labels[1]);
                } else if (t0 == 1 && sk == SsaKind::I1) {
                    cb.ifZero(Cond::Eq, region_labels[1]);
                } else {
                    cb.iconst(t0);
                    cb.ifICmp(Cond::Ne, region_labels[1]);
                }
            } else {
                // The first region with a tag wins; a later duplicate is unreachable.
                std::vector<std::pair<i32, Label>> cases;
                std::set<i32> seen;
                for (size_t i = 0; i + 1 < n; ++i) {
                    i32 t = static_cast<i32>(tags[i]);
                    if (seen.insert(t).second) {
                        cases.emplace_back(t, region_labels[i]);
                    }
                }
                cb.intSwitch(std::move(cases), region_labels[n - 1]);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        cb.bind(region_labels[i]);
        if (!lowerYieldRegion(op->getRegion(static_cast<unsigned>(i)), "eco.yield", op->getResults())) {
            return false;
        }
        if (i + 1 < n && cb.reachable()) {
            cb.goTo(end);
        }
    }
    cb.bind(end);
    return true;
}

// scf.while (MLIR SCF semantics): the before region takes the loop-carried values, computes a
// condition and forwards scf.condition's other operands; if the condition holds they become the
// after region's arguments, whose scf.yield gives the next loop-carried values; otherwise they
// are the op's results.
bool FunctionLowerer::lowerWhile(mlir::Operation *op) {
    if (op->getNumRegions() != 2 || !op->getRegion(0).hasOneBlock() || !op->getRegion(1).hasOneBlock()) {
        return fail(op, "scf.while without single-block before and after regions");
    }
    mlir::Block &before = op->getRegion(0).front();
    mlir::Block &after = op->getRegion(1).front();
    if (before.getNumArguments() != op->getNumOperands()) {
        return fail(op, "scf.while operands do not match the before region's arguments");
    }
    if (after.getNumArguments() != op->getNumResults()) {
        return fail(op, "scf.while results do not match the after region's arguments");
    }
    // Initial values.
    if (!storeYield(op, op->getOperands(), before.getArguments())) {
        return false;
    }
    // The op's results and the after region's arguments both receive scf.condition's operands and
    // are never written elsewhere, so they share locals.
    for (auto [r, a] : llvm::zip(op->getResults(), after.getArguments())) {
        if (r.getType() != a.getType()) {
            return fail(op, "scf.while result type " + typeStr(r.getType()) + " differs from after argument " +
                                typeStr(a.getType()));
        }
        bindLocal(r, local(a));
    }
    Label head = cb.newLabel(), exit = cb.newLabel();
    cb.bind(head);
    mlir::Operation *term = nullptr;
    if (!lowerBlock(before, term)) {
        return false;
    }
    if (term->getName().getStringRef() != "scf.condition" || term->getNumOperands() < 1) {
        return fail(term, "the before region of scf.while must end in scf.condition");
    }
    mlir::Value cond = term->getOperand(0);
    if (!storeYield(term, term->getOperands().drop_front(), after.getArguments())) {
        return false;
    }
    push(cond);
    cb.ifZero(Cond::Eq, exit);
    term = nullptr;
    if (!lowerBlock(after, term)) {
        return false;
    }
    if (term->getName().getStringRef() != "scf.yield") {
        return fail(term, "the after region of scf.while must end in scf.yield");
    }
    if (!storeYield(term, term->getOperands(), before.getArguments())) {
        return false;
    }
    cb.goTo(head);
    cb.bind(exit);
    return true;
}

// scf.if: then region when the i1 condition is 1, else region otherwise (an absent else region
// yields nothing).
bool FunctionLowerer::lowerIf(mlir::Operation *op) {
    if (op->getNumRegions() != 2) {
        return fail(op, "scf.if without two regions");
    }
    Label els = cb.newLabel(), end = cb.newLabel();
    push(op->getOperand(0));
    cb.ifZero(Cond::Eq, els);
    if (!lowerYieldRegion(op->getRegion(0), "scf.yield", op->getResults())) {
        return false;
    }
    if (cb.reachable()) {
        cb.goTo(end);
    }
    cb.bind(els);
    if (!op->getRegion(1).empty()) {
        if (!lowerYieldRegion(op->getRegion(1), "scf.yield", op->getResults())) {
            return false;
        }
    } else if (op->getNumResults() != 0) {
        return fail(op, "scf.if with results but no else region");
    }
    cb.bind(end);
    return true;
}

// ========== Closure entries ==========

std::string emitClosureEntry(ClassWriter &cw, const FuncSym &f) {
    if (f.results.size() != 1) {
        return "@" + f.name + " is a closure target without a result";
    }
    CodeBuilder cb(cw, Acc::Public | Acc::Static, f.entry_method, rt::EntryDesc);
    if (f.wide) {
        cb.load(cb.param(0));
    } else {
        for (size_t i = 0; i < f.params.size(); ++i) {
            cb.load(cb.param(0));
            cb.iconst(static_cast<i32>(i));
            cb.op(Op::AALoad);
            switch (f.params[i]) {
            case SsaKind::I64:
                cb.invokeStatic(rt::Rt, "unboxInt", "(Ljava/lang/Object;)J");
                break;
            case SsaKind::F64:
                cb.invokeStatic(rt::Rt, "unboxFloat", "(Ljava/lang/Object;)D");
                break;
            case SsaKind::I32:
                cb.invokeStatic(rt::Rt, "unboxChar", "(Ljava/lang/Object;)I");
                break;
            case SsaKind::I1:
                cb.invokeStatic(rt::Rt, "unboxBool", "(Ljava/lang/Object;)I");
                break;
            case SsaKind::Ref:
                break;
            }
        }
    }
    cb.invokeStatic(f.owner, f.method, f.desc);
    switch (f.results[0]) {
    case SsaKind::I64:
        cb.invokeStatic(rt::Rt, "boxInt", "(J)Ljava/lang/Object;");
        break;
    case SsaKind::F64:
        cb.invokeStatic(rt::Rt, "boxFloat", "(D)Ljava/lang/Object;");
        break;
    case SsaKind::I32:
        cb.invokeStatic(rt::Rt, "boxChar", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::I1:
        cb.invokeStatic(rt::Rt, "boxBool", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::Ref:
        break;
    }
    cb.returnValue();
    Result<MethodInfo> m = cb.finish();
    if (!m) {
        return "closure entry of @" + f.name + ": " + m.error().message;
    }
    if (Status s = cw.addMethod(std::move(*m)); !s) {
        return "closure entry of @" + f.name + ": " + s.error().message;
    }
    if (!f.intern) {
        return "";
    }
    // The shared capture-free closure: made on first use, as eco_intern_closure0 does.
    if (Status s = cw.addField(Acc::Private | Acc::Static, f.intern_field, rt::ObjDesc); !s) {
        return "closure of @" + f.name + ": " + s.error().message;
    }
    CodeBuilder ib(cw, Acc::Public | Acc::Static, f.intern_method, "()Ljava/lang/Object;");
    Label have = ib.newLabel();
    ib.getStatic(f.entry_owner, f.intern_field, rt::ObjDesc);
    ib.ifNonNull(have);
    ib.ldcMethodHandle(RefKind::InvokeStatic, f.entry_owner, f.entry_method, rt::EntryDesc);
    ib.iconst(static_cast<i32>(f.params.size()));
    ib.iconst(0);
    ib.anewarray(rt::Object);
    ib.invokeStatic(rt::Closure, "create", "(Ljava/lang/invoke/MethodHandle;I[Ljava/lang/Object;)Ljava/lang/Object;");
    ib.putStatic(f.entry_owner, f.intern_field, rt::ObjDesc);
    ib.bind(have);
    ib.getStatic(f.entry_owner, f.intern_field, rt::ObjDesc);
    ib.returnValue();
    Result<MethodInfo> im = ib.finish();
    if (!im) {
        return "closure of @" + f.name + ": " + im.error().message;
    }
    if (Status s = cw.addMethod(std::move(*im)); !s) {
        return "closure of @" + f.name + ": " + s.error().message;
    }
    return "";
}

} // namespace eco::jvm
