//===- EcoToJvmFunction.cpp - converting one eco function: values, control flow ===//
//
// Each construct with regions is emitted as its regions one after the other, with
// labels between them. The values that cross a label need no block arguments here:
// they are stored into variables, and the `MethodBuilder` makes the arguments.
//
// The results of an `scf.while` share the variables of its after region's
// arguments, and the results of an `scf.for` those of its iteration arguments,
// which saves a copy. The arguments cannot be used after the loop, nor the results
// inside it.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "Passes/EcoCaseDispatch.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/IR/Block.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Region.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <map>
#include <set>

namespace eco::jvm {

FunctionConverter::FunctionConverter(const SymbolMap &syms, const closures::ClosurePlan &plan, ClassBuilder &cw,
                                     const FuncSym &fn, ClassLiterals &lits, const equality::EqPlan *eqs, u16 access)
    : lits(lits), syms(syms), plan(plan), eqs(eqs), cw(cw), fn(fn), cb_owner(cw.method(access, fn.method, fn.desc)), cb(*cb_owner) {}

// ========== Values ==========

SsaKind FunctionConverter::kindOf(mlir::Value v, mlir::Operation *where) {
    auto k = ssaKind(v.getType());
    if (!k) {
        std::string t = typeStr(v.getType());
        std::string hint = t.find("eco.span") != std::string::npos
                               ? " (only the bytes family's u8 cursor is lowered; JVM profile: spanIntrinsics=false, "
                                 "bytesFusion.decode=false)"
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
    // Only the ops that decode bytes. Those that encode them are lowered, in EcoToJvmSpan.cpp.
    if (n == "eco.span.require" || n == "eco.span.read" || n == "eco.span.read_scalar" || n == "eco.span.advance" ||
        n == "eco.span.extract" || n == "eco.string.utf8_decode") {
        return "bytesFusion.decode=false";
    }
    if (n.starts_with("eco.span.") || n == "eco.string.shape" || n == "eco.string.width" ||
        n == "eco.string.rest_view" || n == "eco.string.flat" || n.starts_with("eco.string.utf8")) {
        return "spanIntrinsics=false";
    }
    if (n.starts_with("eco.list.") && n != "eco.list.append") {
        return "chunk-internal list ops are never compiler output";
    }
    if (n == "eco.string.foldl" || n == "eco.string.foldr" || n == "eco.string.any" || n == "eco.string.all" ||
        n == "eco.string.map" || n == "eco.string.filter" || n == "eco.parser.is_sub_char") {
        return "stringTemplates=false";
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
        // `syms.globals` has only the plain globals. The slot of a CAF is not one, and so is an error here.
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
    bool ok = lowerListCursorOp(op, handled);
    if (!handled) {
        ok = lowerTagTest(op, handled);
    }
    if (!handled) {
        ok = lowerSpanOp(op, handled);
    }
    if (!handled) {
        ok = lowerHashOp(op, handled);
    }
    if (!handled) {
        ok = lowerScalarOp(op, handled);
    }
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
        ok = lowerArrayOp(op, handled);
    }
    if (!handled) {
        ok = lowerStringTemplateOp(op, handled);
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
    if (entry.getNumArguments() != fn.params.size()) {
        return "@" + fn.name + ": entry block arguments do not match the signature";
    }
    if (fn.wide) {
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
    if (lowerListRangeBody()) {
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
    // If the one use of a projection is an `eco.papCreate` or `eco.papExtend` that `isElided` leaves out, the value
    // may be read instead where the closure is applied or where a value it holds is read, which can be in another
    // block or more than once. So such a projection is not marked.
    f->walk([&](mlir::Operation *op) {
        if (isProjection(op) && op->getNumResults() == 1 && op->getResult(0).hasOneUse() &&
            op->getResult(0).user_begin()->getBlock() == op->getBlock()) {
            mlir::Operation *u = *op->getResult(0).user_begin();
            llvm::StringRef un = u->getName().getStringRef();
            if ((un == "eco.papCreate" || un == "eco.papExtend") && isElided(u)) {
                return;
            }
            sinkable.insert(op);
        }
    });
    if (!error.empty()) {
        return error;
    }
    if (!analyseCursors()) {
        return error;
    }
    // These two remove ops from `sinkable`.
    analyseTagTests();
    analyseListCursors();
    // A CAF returns the value it has, if any. Nothing guards against a CAF that needs its own value while it is being
    // computed: it is then entered again. A scalar CAF needs the flag because any long, double or int can be its value.
    if (fn.caf && fn.caf_scalar) {
        Label compute = cb.newLabel();
        cb.getStatic(fn.owner, fn.caf_flag, "Z");
        cb.ifZero(Cond::Eq, compute);
        cb.getStatic(fn.owner, fn.caf_field, descOf(fn.results[0]));
        cb.returnValue();
        cb.bind(compute);
    } else if (fn.caf) {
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
    if (fn.caf && fn.caf_scalar) {
        push(op->getOperand(0));
        cb.putStatic(fn.owner, fn.caf_field, descOf(fn.results[0]));
        cb.iconst(1);
        cb.putStatic(fn.owner, fn.caf_flag, "Z");
        push(op->getOperand(0));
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
    // The callers pass destinations that are results of the op around the values, or arguments of a region that the
    // values are not in. Neither is visible where the values are, so no value is one of the destinations.
    for (auto [v, d] : llvm::zip(vals, dests)) {
        SsaKind kv = kindOf(v, term), kd = kindOf(d, term);
        if (kv != kd) {
            return fail(term, "yields " + typeStr(v.getType()) + " for a result of type " + typeStr(d.getType()));
        }
        push(v);
        pop(d);
    }
    storeCursorIndices(vals, dests);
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

// The native compiler turns some joinpoints that carry the label `scf_case_loop` into an `scf.while`. Here all
// joinpoints are lowered the same way, whatever labels they have.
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

bool FunctionConverter::pushCaseKey(mlir::Operation *op, llvm::StringRef kind, SsaKind sk, bool &is_long) {
    mlir::Value scrut = op->getOperand(0);
    is_long = false;
    if (sk == SsaKind::I1) {
        push(scrut);
        return true;
    }
    if (kind == "int") {
        // The verifier of `eco.case` accepts only an `i64` here, and only an `i32` for a Char. The other forms are
        // converted as the native compiler does.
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

/// Returns whether the native compiler makes an `scf.if` of `op`, by the test it uses itself, `eco::caseLowersToScfIf`.
/// False if `op` is not an `eco.case`. `kind` is not used.
bool loweredAsScfIf(mlir::Operation *op, llvm::StringRef kind) {
    (void)kind;
    auto c = llvm::dyn_cast<::eco::CaseOp>(op);
    return c && ::eco::caseLowersToScfIf(c, [](::eco::CaseOp n) { return ::eco::computeContainsNestedStringCase(n); });
}

} // namespace

// How the region is chosen, for a case with more than one:
//
//   * A string case compares the scrutinee with each pattern in turn and takes the region of the first that is equal,
//     or the last region. There is one pattern fewer than there are regions.
//   * A two-way case that natively becomes an `scf.if` takes region 1 if the key equals `tags[1]`, else region 0. An
//     `i1` key is not compared: region 1 is taken on true if `tags[1]` is 1, and on false for any other `tags[1]`.
//   * Any other case takes the first region whose tag equals the key, or the last region, whose tag is not compared.
//
// For a two-way case, the last two rules differ only if the key equals neither tag, or both.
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
            std::optional<std::string> text = stringLiteralText(s.getValue());
            if (!text) {
                return fail(op, "string pattern with an unpaired surrogate");
            }
            pushStringLiteral(*text);
            callRt("stringEq", "(Ljava/lang/Object;Ljava/lang/Object;)I");
            cb.ifZero(Cond::Ne, region_labels[i]);
        }
        cb.goTo(region_labels[n - 1]);
    } else if (n > 1) {
        bool is_long = false;
        bool scf_if = loweredAsScfIf(op, kind);
        if (!is_long && !(kind == "int" && sk != SsaKind::I1)) {
            // These keys are ints, so the tags must be too.
            for (size_t i = 0; i < n; ++i) {
                if (tags[i] < INT32_MIN || tags[i] > INT32_MAX) {
                    return fail(op, "case tag " + std::to_string(tags[i]) + " does not fit 32 bits");
                }
            }
        }
        if (kind == "int" && sk != SsaKind::I1 && n > 2) {
            // The JVM has no switch on a long.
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
                // Where no branch is taken, region 0 follows, here and in the next two arms.
                cb.ifZero(tags[1] == 1 ? Cond::Ne : Cond::Eq, region_labels[1]);
            } else if (n == 2 && scf_if) {
                if (is_long) {
                    cb.lconst(tags[1]);
                    cb.op(Op::LCmp);
                    cb.ifZero(Cond::Eq, region_labels[1]);
                } else {
                    cb.iconst(static_cast<i32>(tags[1]));
                    cb.ifICmp(Cond::Eq, region_labels[1]);
                }
            } else if (n == 2) {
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
                // `intSwitch` refuses a repeated key. The first region with a tag wins.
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
    if (!storeYield(op, op->getOperands(), before.getArguments())) {
        return false;
    }
    // Both stand for the values that `scf.condition` passes on after the condition, so they can share a variable.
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
    materialiseCursorResults(op);
    return true;
}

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
    // The bound and the step are read once, before the loop.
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

} // namespace eco::jvm
