//===- EcoToJvmFunction.cpp - converting one eco function: values, control flow ===//
//
// Control flow follows R1 §5 (design_docs/jvm-backend/research/R1-dialect.md):
// bodies are single blocks; eco.case, scf.while and scf.if nest regions; the
// only terminators are eco.return (function level), eco.yield, scf.condition
// and scf.yield. Every branch happens with an empty operand stack (D6).
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "Passes/EcoCaseDispatch.h"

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

FunctionConverter::FunctionConverter(const SymbolMap &syms, ClassBuilder &cw, const FuncSym &fn)
    : syms(syms), cw(cw), fn(fn), cb_owner(cw.method(Acc::Public | Acc::Static, fn.method, fn.desc)), cb(*cb_owner) {}

// ========== Values ==========

SsaKind FunctionConverter::kindOf(mlir::Value v, mlir::Operation *where) {
    auto k = ssaKind(v.getType());
    if (!k) {
        std::string t = typeStr(v.getType());
        std::string hint = t.find("eco.span") != std::string::npos
                               ? " (JVM profile: spanIntrinsics=false, bytesFusion.enabled=false, bytesFusion.decode=false)"
                               : "";
        fail(where, "value of type " + t + " is not supported by the JVM backend" + hint);
        return SsaKind::Ref;
    }
    return *k;
}

Local FunctionConverter::local(mlir::Value v) {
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

void FunctionConverter::bindLocal(mlir::Value v, Local l) { locals[v] = l; }

void FunctionConverter::push(mlir::Value v) { cb.load(local(v)); }

void FunctionConverter::pop(mlir::Value v) { cb.store(local(v)); }

void FunctionConverter::callRt(const char *name, const char *desc) { cb.invokeStatic(rt::Rt, name, desc); }

void FunctionConverter::box(SsaKind k) {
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

void FunctionConverter::unbox(SsaKind k) {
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

void FunctionConverter::pushBoxed(mlir::Value v) {
    push(v);
    box(kindOf(v, v.getDefiningOp()));
}

void FunctionConverter::pushObjectArray(mlir::ValueRange vals) {
    cb.iconst(static_cast<i32>(vals.size()));
    cb.anewarray(rt::Object);
    for (auto [i, v] : llvm::enumerate(vals)) {
        cb.dup();
        cb.iconst(static_cast<i32>(i));
        pushBoxed(v);
        cb.op(Op::AAStore);
    }
}

void FunctionConverter::condToBool(mlir::Value dest, llvm::function_ref<void(Label)> branch) {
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

bool FunctionConverter::fail(mlir::Operation *op, const std::string &msg) {
    if (error.empty()) {
        std::string where = op ? " ('" + op->getName().getStringRef().str() + "')" : "";
        error = msg + where + " in @" + fn.name;
    }
    return false;
}

bool FunctionConverter::unsupported(mlir::Operation *op) {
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
    if ((n.starts_with("eco.hash") && n != "eco.hash") || n.starts_with("eco.hashed")) {
        return "hashIntrinsic=false, hashedSpine=false";
    }
    if ((n.starts_with("eco.span.") && n != "eco.span.length") || n == "eco.string.shape" || n == "eco.string.width" ||
        n == "eco.string.rest_view" || n == "eco.string.flat" || n.starts_with("eco.string.utf8")) {
        return "spanIntrinsics=false, bytesFusion.enabled=false, bytesFusion.decode=false";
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
    if (n.starts_with("cf.")) {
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

bool FunctionConverter::isRemat(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    if (n == "eco.constant" || n == "eco.constant.null_cons") {
        return true;
    }
    if (n == "eco.string_literal") {
        auto v = op->getAttrOfType<mlir::StringAttr>("value");
        return v && stringLiteralText(v.getValue()).has_value();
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

bool FunctionConverter::lowerBlock(mlir::Block &block, mlir::Operation *&term) {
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

bool FunctionConverter::lowerOp(mlir::Operation *op) {
    if (isRemat(op)) {
        // A constant is defined once, here; jvm-stackify re-emits it at each use.
        cb.mark("jvm.remat");
        emitConstant(op);
        cb.mark(nullptr);
        pop(op->getResult(0));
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
    if (n == "scf.for") {
        return lowerFor(op);
    }
    if (n == "eco.joinpoint") {
        return lowerJoinpoint(op);
    }
    if (n == "eco.load_global" || n == "eco.store_global") {
        // A non-CAF eco.global: a static field of the globals class (JvmSymbols.h).
        auto g = op->getAttrOfType<mlir::FlatSymbolRefAttr>("global");
        auto it = g ? syms.globals.find(g.getValue().str()) : syms.globals.end();
        if (it == syms.globals.end()) {
            return fail(op, "access to an undeclared global" +
                                (g ? " @" + g.getValue().str() : std::string()) +
                                " (CAF memo slots are not accessible as globals on the JVM)");
        }
        if (n == "eco.load_global") {
            cb.getStatic(syms.globals_class, it->second, rt::ObjDesc);
            pop(op->getResult(0));
        } else {
            pushBoxed(op->getOperand(0));
            cb.putStatic(syms.globals_class, it->second, rt::ObjDesc);
        }
        return true;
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

std::string FunctionConverter::run() {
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
        // (Object[] args): argument i is args[i], unboxed, read once at entry; jvm-stackify reads it
        // again at each use (jvm.remat) instead of giving it a local.
        for (auto [i, arg] : llvm::enumerate(entry.getArguments())) {
            cb.mark("jvm.remat");
            cb.load(cb.param(0));
            cb.iconst(static_cast<i32>(i));
            cb.op(Op::AALoad);
            unbox(fn.params[i]);
            cb.mark(nullptr);
            pop(arg);
        }
    } else {
        for (auto [i, arg] : llvm::enumerate(entry.getArguments())) {
            bindLocal(arg, cb.param(i));
        }
    }
    // A projection used once in its block may be evaluated at that use (jvm.sink).
    f->walk([&](mlir::Operation *op) {
        if (isProjection(op) && op->getNumResults() == 1 && op->getResult(0).hasOneUse() &&
            op->getResult(0).user_begin()->getBlock() == op->getBlock()) {
            sinkable.insert(op);
        }
    });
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
        bool handled = false;
        if (lowerLeavingTerminator(term, handled) && !handled) {
            lowerReturn(term);
        }
    }
    if (!error.empty()) {
        return error;
    }
    Result<MethodInfo> m = cb.finish();
    if (!m) {
        return "@" + fn.name + ": " + m.error().message;
    }
    if (Status s = cw.addMethod(std::move(*m)); !s) {
        return "@" + fn.name + ": " + s.error().message;
    }
    return "";
}

bool FunctionConverter::lowerReturn(mlir::Operation *op) {
    if (op->getName().getStringRef() == "eco.crash") {
        push(op->getOperand(0));
        cb.invokeStatic(rt::Rt, "crash", "(Ljava/lang/Object;)Ljava/lang/Error;");
        cb.athrow();
        return true;
    }
    if (op->getName().getStringRef() != "eco.return" && op->getName().getStringRef() != "func.return") {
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

bool FunctionConverter::storeYield(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests) {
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

bool FunctionConverter::storeParallel(mlir::Operation *term, mlir::ValueRange vals, mlir::ValueRange dests) {
    if (vals.size() != dests.size()) {
        return fail(term, "passes " + std::to_string(vals.size()) + " values for " + std::to_string(dests.size()) +
                              " arguments");
    }
    for (auto [v, d] : llvm::zip(vals, dests)) {
        if (kindOf(v, term) != kindOf(d, term)) {
            return fail(term, "passes " + typeStr(v.getType()) + " for an argument of type " + typeStr(d.getType()));
        }
        push(v);
    }
    for (size_t i = dests.size(); i-- > 0;) {
        pop(dests[i]);
    }
    return true;
}

bool FunctionConverter::lowerLeavingTerminator(mlir::Operation *term, bool &handled) {
    handled = true;
    llvm::StringRef n = term->getName().getStringRef();
    if (n == "eco.crash") {
        push(term->getOperand(0));
        cb.invokeStatic(rt::Rt, "crash", "(Ljava/lang/Object;)Ljava/lang/Error;");
        cb.athrow();
        return true;
    }
    if (n == "eco.jump") {
        return lowerJump(term);
    }
    if (n != "eco.return" && n != "func.return") {
        handled = false;
        return true;
    }
    mlir::Operation *parent = term->getParentOp();
    llvm::StringRef pn = parent ? parent->getName().getStringRef() : "";
    if (pn == "eco.joinpoint") {
        // EcoToLLVMControlFlow.cpp lowerJoinpointRegion: an eco.return directly in a joinpoint's body or
        // continuation branches to the code after the joinpoint; its operands are dropped.
        auto id = parent->getAttrOfType<mlir::IntegerAttr>("id");
        auto it = id ? joinpoints.find(id.getInt()) : joinpoints.end();
        if (it == joinpoints.end()) {
            return fail(term, "return inside a joinpoint that is not being lowered");
        }
        cb.goTo(it->second.exit);
        return true;
    }
    if (pn == "func.func") {
        return lowerReturn(term);
    }
    return fail(term, "return inside '" + pn.str() + "', which the JVM backend does not support");
}

bool FunctionConverter::lowerJump(mlir::Operation *op) {
    auto target = op->getAttrOfType<mlir::IntegerAttr>("target");
    auto it = target ? joinpoints.find(target.getInt()) : joinpoints.end();
    if (it == joinpoints.end()) {
        return fail(op, "jump to a joinpoint that does not enclose it");
    }
    if (!storeParallel(op, op->getOperands(), it->second.block->getArguments())) {
        return false;
    }
    cb.goTo(it->second.body);
    return true;
}

// eco.joinpoint (EcoToLLVMControlFlow.cpp JoinpointOpLowering, the general lowering): the
// continuation runs first; a jump to the joinpoint's id passes its operands to the body's arguments
// and branches to the body, which may jump to it again (a loop) or to an enclosing joinpoint; an
// eco.return directly in either region continues after the joinpoint. EcoControlFlowToSCF's
// rewrite of a loop-shaped joinpoint (scf_candidate + scf_case_loop, set by JoinpointNormalization)
// into an scf.while is not reproduced: it is never compiler output and no fixture relies on it.
bool FunctionConverter::lowerJoinpoint(mlir::Operation *op) {
    auto id = op->getAttrOfType<mlir::IntegerAttr>("id");
    if (!id || op->getNumRegions() != 2 || !op->getRegion(0).hasOneBlock()) {
        return fail(op, "eco.joinpoint without an id or a single-block body");
    }
    if (!op->getRegion(1).empty() && !op->getRegion(1).hasOneBlock()) {
        return fail(op, "eco.joinpoint with a multi-block continuation");
    }
    if (joinpoints.count(id.getInt())) {
        return fail(op, "eco.joinpoint id " + std::to_string(id.getInt()) + " used twice in the function");
    }
    JoinpointLabels jl{cb.newLabel(), cb.newLabel(), &op->getRegion(0).front()};
    joinpoints[id.getInt()] = jl;
    auto lowerPart = [&](mlir::Block &b) {
        mlir::Operation *term = nullptr;
        if (!lowerBlock(b, term)) {
            return false;
        }
        bool handled = false;
        if (!lowerLeavingTerminator(term, handled)) {
            return false;
        }
        if (!handled) {
            return fail(term, "a joinpoint region ends in '" + term->getName().getStringRef().str() + "'");
        }
        return true;
    };
    if (!op->getRegion(1).empty()) {
        if (!lowerPart(op->getRegion(1).front())) {
            return false;
        }
    } else {
        cb.goTo(jl.exit);
    }
    cb.bind(jl.body);
    if (!lowerPart(*jl.block)) {
        return false;
    }
    cb.bind(jl.exit);
    joinpoints.erase(id.getInt());
    return true;
}

bool FunctionConverter::lowerYieldRegion(mlir::Region &region, llvm::StringRef terminator_name,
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
    if (term->getName().getStringRef() != terminator_name) {
        bool handled = false;
        if (!lowerLeavingTerminator(term, handled)) {
            return false;
        }
        if (handled) {
            return true;
        }
        return fail(term, "region ends in '" + term->getName().getStringRef().str() + "', expected '" +
                              terminator_name.str() + "'");
    }
    return storeYield(term, term->getOperands(), dests);
}

// eco.case (E3: the native lowering is the reference). One region per tag; the dispatch key is
// the constructor tag (Rt.getTag: Custom tag, True 1, False 0, NullCons tag, Empty 0xFFFD), an i1
// as 0/1, or for case_kind int / chr the scrutinee's number; a str case compares the scrutinee with
// string_patterns in order by string equality and takes the last region when none matches.
//
// Natively an int, chr or constructor case is dispatched by one of two rules, depending on which
// pass lowers it:
//
//   * EcoControlFlowToSCF.cpp CaseToScfIfPattern (two regions, every region ending in eco.yield, no
//     eco.joinpoint ancestor, no str case nested inside, no aggregate result): region 1 when the key
//     equals tags[1], else region 0. An i1 key is the condition itself when tags[1] is 1, and its
//     negation for any other tags[1].
//   * every other case (CaseToScfIndexSwitchPattern, CaseToScfIfChainPattern, and
//     EcoToLLVMControlFlow.cpp CaseOpLowering for what the SCF pass leaves): region i for the first
//     i < n-1 whose tag equals the key, else the last region.
//
// The two agree whenever the key equals one of the two tags of a two-way case; they differ for a
// key matching neither (case_char_high_codepoints_jit.mlir pins it), so both are reproduced.
bool FunctionConverter::pushCaseKey(mlir::Operation *op, llvm::StringRef kind, SsaKind sk, bool &is_long) {
    mlir::Value scrut = op->getOperand(0);
    is_long = false;
    if (sk == SsaKind::I1) {
        // An i1 scrutinee: the Bool as 0/1 (CaseOpLowering zero-extends it to the i32 tag).
        push(scrut);
        return true;
    }
    if (kind == "int") {
        // lowerIntegerOrCharCase: an i64 as it is, an i32 zero-extended, a boxed Int unboxed.
        is_long = true;
        push(scrut);
        if (sk == SsaKind::Ref) {
            unbox(SsaKind::I64);
        } else if (sk == SsaKind::I32) {
            cb.op(Op::I2L);
            cb.lconst(0xFFFFFFFFLL);
            cb.op(Op::LAnd);
        } else if (sk != SsaKind::I64) {
            return fail(op, "int case on a scrutinee of type " + typeStr(scrut.getType()));
        }
        return true;
    }
    if (kind == "chr") {
        // lowerIntegerOrCharCase: an i32 as it is, an i64 truncated, a boxed Char unboxed.
        push(scrut);
        if (sk == SsaKind::Ref) {
            unbox(SsaKind::I32);
        } else if (sk == SsaKind::I64) {
            cb.op(Op::L2I);
        } else if (sk != SsaKind::I32) {
            return fail(op, "chr case on a scrutinee of type " + typeStr(scrut.getType()));
        }
        return true;
    }
    if (sk != SsaKind::Ref) {
        return fail(op, "case_kind '" + kind.str() + "' on a scrutinee of type " + typeStr(scrut.getType()));
    }
    push(scrut);
    callRt("getTag", "(Ljava/lang/Object;)I");
    return true;
}

namespace {

// Whether natively EcoControlFlowToSCF's CaseToScfIfPattern lowers this case (see lowerCase): the
// rule is shared with that pass (Passes/EcoCaseDispatch.h), so the two cannot drift.
bool loweredAsScfIf(mlir::Operation *op, llvm::StringRef kind) {
    (void)kind;
    auto c = llvm::dyn_cast<::eco::CaseOp>(op);
    return c && ::eco::caseLowersToScfIf(c, [](::eco::CaseOp n) { return ::eco::computeContainsNestedStringCase(n); });
}

} // namespace

bool FunctionConverter::lowerCase(mlir::Operation *op) {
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

    if (n > 1 && kind == "str") {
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
    } else if (n > 1) {
        bool is_long = false;
        bool scf_if = loweredAsScfIf(op, kind);
        if (!is_long && !(kind == "int" && sk != SsaKind::I1)) {
            // Int keys are compared as i32 (get_tag, a chr code point, an i1).
            for (size_t i = 0; i < n; ++i) {
                if (tags[i] < INT32_MIN || tags[i] > INT32_MAX) {
                    return fail(op, "case tag " + std::to_string(tags[i]) + " does not fit 32 bits");
                }
            }
        }
        if (kind == "int" && sk != SsaKind::I1 && n > 2) {
            // A long key compared with each tag in turn (the key is pushed again for every tag).
            for (size_t i = 0; i + 1 < n; ++i) {
                if (!pushCaseKey(op, kind, sk, is_long)) {
                    return false;
                }
                cb.lconst(tags[i]);
                cb.op(Op::LCmp);
                cb.ifZero(Cond::Eq, region_labels[i]);
            }
            cb.goTo(region_labels[n - 1]);
        } else {
            if (!pushCaseKey(op, kind, sk, is_long)) {
                return false;
            }
            if (n == 2 && scf_if && sk == SsaKind::I1) {
                // Region 1 when the i1 is 1 (tags[1] == 1) or 0 (any other tags[1]); region 0 follows.
                cb.ifZero(tags[1] == 1 ? Cond::Ne : Cond::Eq, region_labels[1]);
            } else if (n == 2 && scf_if) {
                // Region 1 when the key equals tags[1]; region 0 follows.
                if (is_long) {
                    cb.lconst(tags[1]);
                    cb.op(Op::LCmp);
                    cb.ifZero(Cond::Eq, region_labels[1]);
                } else {
                    cb.iconst(static_cast<i32>(tags[1]));
                    cb.ifICmp(Cond::Eq, region_labels[1]);
                }
            } else if (n == 2) {
                // Region 0 when the key equals tags[0], else region 1.
                if (is_long) {
                    cb.lconst(tags[0]);
                    cb.op(Op::LCmp);
                    cb.ifZero(Cond::Ne, region_labels[1]);
                } else if (tags[0] == 0) {
                    cb.ifZero(Cond::Ne, region_labels[1]);
                } else {
                    cb.iconst(static_cast<i32>(tags[0]));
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
bool FunctionConverter::lowerWhile(mlir::Operation *op) {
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

// scf.for (MLIR SCF semantics): the induction variable starts at the lower bound and the body runs
// while it is below the upper bound (signed, or unsigned with `unsignedCmp`), stepping by `step`; the
// body's scf.yield gives the next iteration arguments, and the op's results are the last ones (the
// initial values when the body never runs). The bounds and step are read once, before the loop, as
// MLIR defines them to be loop-invariant; the step is positive (MLIR verifies a constant one).
bool FunctionConverter::lowerFor(mlir::Operation *op) {
    if (op->getNumRegions() != 1 || !op->getRegion(0).hasOneBlock() || op->getNumOperands() < 3) {
        return fail(op, "scf.for without a single-block body");
    }
    mlir::Block &body = op->getRegion(0).front();
    if (body.getNumArguments() != op->getNumResults() + 1 || op->getNumOperands() != op->getNumResults() + 3) {
        return fail(op, "scf.for operands, results and body arguments do not match");
    }
    mlir::Value iv = body.getArgument(0);
    SsaKind k = kindOf(iv, op);
    if (k != SsaKind::I64 && k != SsaKind::I32) {
        return fail(op, "scf.for over " + typeStr(iv.getType()) + " (only i64 and i32 induction variables)");
    }
    bool is_unsigned = op->hasAttr("unsignedCmp");
    auto iter_args = body.getArguments().drop_front();
    for (auto [r, a] : llvm::zip(op->getResults(), iter_args)) {
        if (r.getType() != a.getType()) {
            return fail(op, "scf.for result type " + typeStr(r.getType()) + " differs from its iteration argument " +
                                typeStr(a.getType()));
        }
        bindLocal(r, local(a));
    }
    // Upper bound and step in locals of their own, so they are read once.
    Local ub = cb.newLocal(jtypeOf(k)), step = cb.newLocal(jtypeOf(k));
    if (!storeParallel(op, op->getOperands().drop_front(3), iter_args)) {
        return false;
    }
    push(op->getOperand(0));
    pop(iv);
    push(op->getOperand(1));
    cb.store(ub);
    push(op->getOperand(2));
    cb.store(step);
    Label head = cb.newLabel(), exit = cb.newLabel();
    cb.bind(head);
    push(iv);
    cb.load(ub);
    if (k == SsaKind::I64) {
        if (is_unsigned) {
            cb.invokeStatic("java/lang/Long", "compareUnsigned", "(JJ)I");
        } else {
            cb.op(Op::LCmp);
        }
        cb.ifZero(Cond::Ge, exit);
    } else if (is_unsigned) {
        cb.invokeStatic("java/lang/Integer", "compareUnsigned", "(II)I");
        cb.ifZero(Cond::Ge, exit);
    } else {
        cb.ifICmp(Cond::Ge, exit);
    }
    mlir::Operation *term = nullptr;
    if (!lowerBlock(body, term)) {
        return false;
    }
    if (term->getName().getStringRef() != "scf.yield") {
        return fail(term, "the body of scf.for must end in scf.yield");
    }
    if (!storeParallel(term, term->getOperands(), iter_args)) {
        return false;
    }
    push(iv);
    cb.load(step);
    cb.op(k == SsaKind::I64 ? Op::LAdd : Op::IAdd);
    pop(iv);
    cb.goTo(head);
    cb.bind(exit);
    return true;
}

// scf.if: then region when the i1 condition is 1, else region otherwise (an absent else region
// yields nothing).
bool FunctionConverter::lowerIf(mlir::Operation *op) {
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

std::string emitClosureEntry(ClassBuilder &cw, const FuncSym &f) {
    if (f.results.size() != 1) {
        return "@" + f.name + " is a closure target without a result";
    }
    std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public | Acc::Static, f.entry_method, rt::EntryDesc);
    MethodBuilder &cb = *cb_owner;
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
    std::unique_ptr<MethodBuilder> ib_owner = cw.method(Acc::Public | Acc::Static, f.intern_method, "()Ljava/lang/Object;");
    MethodBuilder &ib = *ib_owner;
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
