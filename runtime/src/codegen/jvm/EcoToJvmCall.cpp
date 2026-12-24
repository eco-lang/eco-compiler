//===- EcoToJvmCall.cpp - calls and closures in JVM code ---------------------===//
//
// This file defines the members of `FunctionConverter` that lower calls of
// functions, and the ops that create closures, apply them and read what they hold.
//
// The decisions about closures are made elsewhere. EcoToJvmClosures.h says which
// class a closure belongs to and which form each application takes, and the code
// here writes out the form. What this file decides is which closures need not
// exist at all.
//
// A closure is needed only if some code reads the object. Among the uses that do
// not are:
//
//   * If the closure neither captures itself nor is a partial application of one
//     that does, an application of it whose `SiteForm` is `Direct`, `DirectOver`
//     or `TypedPap`, and a traced `eco.project.closure` of it. The closure is
//     traced to its creation, and the values needed are taken from the operands
//     of the `eco.papCreate` and of the partial applications after it. Those
//     values are defined before the closure is, so they are available wherever it
//     is.
//   * A template, such as `eco.list.map`, that calls its callback's function
//     directly. The values that the callback holds are operands of the template
//     itself.
//
// An `eco.papCreate` is elided, which means that nothing is emitted for it, if no
// use of it is found to need the object. So is a partial application that can be
// traced, under the same condition. An elided partial application does not read the
// closure it extends, so a whole chain can disappear. A closure that captures
// itself is always created, because the value in its self slot is the object, and
// a partial application of one is not elided either.
//
// The closures of an `eco.papCreateGroup` are always created. They can refer to
// each other in a cycle, and then no order of creation has every capture ready. Each
// is created with its other captures, and then the fields that refer to closures
// of the group are written, before any later op can use one.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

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
        // An indirect call has the operands of an `eco.papExtend`: the closure, then the arguments. The op's verifier
        // already requires `remaining_arity` to equal the number of arguments.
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


// ========== Closures ==========

namespace {

/// A short name for `closures::ClosureC`, the internal name of the Java base class of closures.
constexpr const char *ClosureC = closures::ClosureC;

} // namespace

const closures::SitePlan &FunctionConverter::sitePlan(mlir::Operation *op) {
    auto it = site_plans.find(op);
    if (it == site_plans.end()) {
        it = site_plans.try_emplace(op, plan.planSite(op)).first;
    }
    return it->second;
}

bool FunctionConverter::readsClosure(mlir::OpOperand &use) {
    mlir::Operation *u = use.getOwner();
    llvm::StringRef n = u->getName().getStringRef();
    if (directCallbackUse(use)) {
        return false;
    }
    bool indirect = n == "eco.call" && !u->getAttr("callee");
    if ((n == "eco.papExtend" || indirect) && use.getOperandNumber() == 0) {
        const closures::SitePlan &sp = sitePlan(u);
        if (sp.form == closures::SiteForm::Direct || sp.form == closures::SiteForm::DirectOver ||
            sp.form == closures::SiteForm::TypedPap) {
            // These forms take the captures and held arguments from the trace.
            return false;
        }
        // An elided partial application emits nothing, so it does not read the closure it extends.
        return !isElided(u);
    }
    if (n == "eco.project.closure") {
        closures::ProjectPlan pp = plan.planProject(u);
        if (pp.kind == closures::ProjectPlan::Traced) {
            auto idx = u->getAttrOfType<mlir::IntegerAttr>("index");
            return idx && pp.trace->isSelf(static_cast<size_t>(idx.getInt()));
        }
    }
    return true;
}

bool FunctionConverter::isElided(mlir::Operation *op) {
    auto it = elided_memo.find(op);
    if (it != elided_memo.end()) {
        return it->second;
    }
    // Not read before it is replaced below: the calls nested in this one are only for ops that apply this closure or
    // one made from it.
    elided_memo[op] = false;
    bool e = false;
    llvm::StringRef n = op->getName().getStringRef();
    if (n == "eco.papCreate") {
        e = !op->hasAttr("self_capture_indices") && plan.classOfCreate(op) != nullptr;
    } else if (n == "eco.papExtend") {
        // Without a trace, an application of the result cannot take the held arguments from operands.
        auto ra = op->getAttrOfType<mlir::IntegerAttr>("remaining_arity");
        e = ra && op->getNumOperands() > 1 && static_cast<int64_t>(op->getNumOperands() - 1) < ra.getInt() &&
            closures::traceDef(op->getResult(0)).has_value() && !traceHasSelf(op->getResult(0));
    }
    if (e) {
        for (mlir::OpOperand &u : op->getResult(0).getUses()) {
            if (readsClosure(u)) {
                e = false;
                break;
            }
        }
    }
    elided_memo[op] = e;
    return e;
}

bool FunctionConverter::traceHasSelf(mlir::Value v) {
    std::optional<closures::Trace> tr = closures::traceDef(v);
    return tr && tr->create->hasAttr("self_capture_indices");
}

void FunctionConverter::pushAs(mlir::Value v, SsaKind to, mlir::Operation *where) {
    push(v);
    convertTop(kindOf(v, where), to, where);
}

void FunctionConverter::fromObject(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        cb.invokeStatic(ClosureC, "resultJ", "(Ljava/lang/Object;)J");
        break;
    case SsaKind::F64:
        cb.invokeStatic(ClosureC, "resultD", "(Ljava/lang/Object;)D");
        break;
    case SsaKind::I32:
        cb.invokeStatic(ClosureC, "resultC", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::I1:
        callRt("unboxBool", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::Ref:
        break;
    }
}

void FunctionConverter::emitEntryCall(mlir::Value closure, mlir::ValueRange args, mlir::Value result,
                                      const std::string &sig, mlir::Operation *op) {
    emitEntryCallOn([&]() { push(closure); }, args, result, sig, op);
}

void FunctionConverter::emitEntryCallOn(const std::function<void()> &pushClosure, mlir::ValueRange args,
                                        mlir::Value result, const std::string &sig, mlir::Operation *op) {
    size_t n = args.size();
    SsaKind rk = kindOf(result, op);
    // Pushes the arguments, all boxed unless `raw`. A Bool is boxed even then, because its letter is `O`.
    auto pushArgs = [&](bool raw) {
        for (mlir::Value a : args) {
            SsaKind k = kindOf(a, op);
            push(a);
            if (!raw || k == SsaKind::I1) {
                box(k);
            }
        }
    };
    bool program_wide = n > 4 && n <= closures::MaxProgramEntryArity && !closures::allBoxed(sig) &&
                        plan.inProgramSet(sig);
    if (n == 0 || (n > 4 && !program_wide)) {
        pushClosure();
        pushObjectArray(args);
        cb.invokeStatic(ClosureC, "apply", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
        fromObject(rk);
        pop(result);
        return;
    }
    char res = sig[n + 1];
    bool typed = !closures::allBoxed(sig);
    if (typed && closures::inRuntimeSet(sig)) {
        pushClosure();
        cb.checkcast(ClosureC);
        pushArgs(true);
        cb.invokeVirtual(ClosureC, "call_" + sig, closures::entryDesc(sig));
        if (res == 'O') {
            fromObject(rk);
        }
        pop(result);
        return;
    }
    if (typed && plan.inProgramSet(sig)) {
        // `Fn` declares this entry, not `Closure`. A closure of a class that is not generated, such as the runtime's
        // `Pap`, is not an `Fn` and goes through the static method.
        const std::string &fn = plan.fnClass();
        Label slow = cb.newLabel(), end = cb.newLabel();
        pushClosure();
        cb.instanceOf(fn);
        cb.ifZero(Cond::Eq, slow);
        pushClosure();
        cb.checkcast(fn);
        pushArgs(true);
        cb.invokeVirtual(fn, "call_" + sig, closures::entryDesc(sig));
        if (res == 'O') {
            fromObject(rk);
        }
        pop(result);
        cb.goTo(end);
        cb.bind(slow);
        pushClosure();
        pushArgs(true);
        cb.invokeStatic(fn, "boxed_" + sig, "(Ljava/lang/Object;" + closures::entryDesc(sig).substr(1));
        if (res == 'O') {
            fromObject(rk);
        }
        pop(result);
        cb.bind(end);
        return;
    }
    pushClosure();
    cb.checkcast(ClosureC);
    pushArgs(false);
    cb.invokeVirtual(ClosureC, "call" + std::to_string(n), closures::boxedEntryDesc(n));
    fromObject(rk);
    pop(result);
}

bool FunctionConverter::lowerPapCreate(mlir::Operation *op) {
    if (isElided(op)) {
        ++plan.creates_elided;
        return true;
    }
    const closures::ClosureClass *K = plan.classOfCreate(op);
    if (!K || op->getNumResults() != 1) {
        return fail(op, "internal: eco.papCreate without a closure class");
    }
    mlir::Value r = op->getResult(0);
    const FuncSym &t = *K->target;
    if (K->instance) {
        ++plan.creates_shared;
        cb.getStatic(K->name, "INSTANCE", "L" + K->name + ";");
        pop(r);
        return true;
    }
    ++plan.creates_new;
    if (K->wide) {
        // The constructor takes the captures as one array. The closure does not exist yet, so its self slots stay null
        // here and are written into the array afterwards.
        if (K->n > 0) {
            cb.iconst(static_cast<i32>(K->n));
            cb.anewarray(rt::Object);
            for (size_t i = 0; i < K->n; ++i) {
                if (K->self[i]) {
                    continue;
                }
                cb.dup();
                cb.iconst(static_cast<i32>(i));
                pushBoxed(op->getOperand(static_cast<unsigned>(i)));
                cb.op(Op::AAStore);
            }
        }
        cb.newInit(K->name, K->ctorDesc());
        pop(r);
        for (size_t i = 0; i < K->n; ++i) {
            if (K->self[i]) {
                push(r);
                cb.getField(K->name, "cs", rt::ObjArrDesc);
                cb.iconst(static_cast<i32>(i));
                push(r);
                cb.op(Op::AAStore);
            }
        }
        return true;
    }
    for (size_t i = 0; i < K->n; ++i) {
        if (!K->self[i]) {
            pushAs(op->getOperand(static_cast<unsigned>(i)), t.params[i], op);
        }
    }
    cb.newInit(K->name, K->ctorDesc());
    pop(r);
    return true;
}

bool FunctionConverter::lowerPapCreateGroup(mlir::Operation *op) {
    auto capture_counts = op->getAttr("capture_counts");
    auto edges = op->getAttr("cross_edges");
    auto ints = [](mlir::Attribute a) -> std::optional<std::vector<int64_t>> {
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
    };
    auto cc = ints(capture_counts);
    auto e = ints(edges);
    size_t n = op->getNumResults();
    if (!cc || !e || cc->size() != n || e->size() % 3 != 0) {
        return fail(op, "eco.papCreateGroup without capture_counts or cross_edges");
    }
    size_t operand = 0;
    for (size_t s = 0; s < n; ++s) {
        const closures::ClosureClass *K = plan.classOfSibling(op, s);
        if (!K || K->wide) {
            return fail(op, "internal: eco.papCreateGroup sibling " + std::to_string(s) + " without a closure class");
        }
        size_t own = static_cast<size_t>((*cc)[s]);
        if (operand + own > op->getNumOperands()) {
            return fail(op, "eco.papCreateGroup has fewer operands than capture_counts accounts for");
        }
        for (size_t i = 0; i < own; ++i) {
            pushAs(op->getOperand(static_cast<unsigned>(operand++)), K->target->params[i], op);
        }
        cb.newInit(K->name, K->ctorDesc());
        pop(op->getResult(static_cast<unsigned>(s)));
    }
    if (operand != op->getNumOperands()) {
        return fail(op, "eco.papCreateGroup has more operands than capture_counts accounts for");
    }
    // Every closure now exists, so the fields that refer to closures of the group can be written.
    for (size_t k = 0; k < e->size(); k += 3) {
        int64_t producer = (*e)[k], consumer = (*e)[k + 1], slot = (*e)[k + 2];
        const closures::ClosureClass *K =
            consumer >= 0 && static_cast<size_t>(consumer) < n ? plan.classOfSibling(op, static_cast<size_t>(consumer)) : nullptr;
        if (!K || producer < 0 || static_cast<size_t>(producer) >= n || slot < 0 ||
            static_cast<size_t>(slot) >= K->n || !K->sibling[static_cast<size_t>(slot)]) {
            return fail(op, "eco.papCreateGroup cross edge out of range");
        }
        const closures::CapsClass &C = plan.capsOf(*K);
        push(op->getResult(static_cast<unsigned>(consumer)));
        cb.checkcast(C.name);
        push(op->getResult(static_cast<unsigned>(producer)));
        cb.putField(C.name, "c" + std::to_string(slot), rt::ObjDesc);
    }
    return true;
}

bool FunctionConverter::lowerPapExtend(mlir::Operation *op) {
    if (op->getNumResults() != 1 || op->getNumOperands() < 1) {
        return fail(op, "closure application without a closure and one result");
    }
    if (isElided(op)) {
        ++plan.extends_elided;
        return true;
    }
    mlir::Value closure = op->getOperand(0);
    mlir::ValueRange args = op->getOperands().drop_front();
    mlir::Value r = op->getResult(0);
    SsaKind rk = kindOf(r, op);
    const closures::SitePlan &sp = sitePlan(op);
    // Pushes the site's arguments, converted to the kinds of the parameters of `f` from number `first` on.
    auto pushArgsFor = [&](const FuncSym &f, size_t first) {
        for (size_t j = 0; j < args.size(); ++j) {
            pushAs(args[j], f.params[first + j], op);
        }
    };
    auto callAndPop = [&](const FuncSym &f) {
        cb.invokeStatic(f.owner, f.method, f.desc);
        convertTop(f.results[0], rk, op);
        pop(r);
    };
    switch (sp.form) {
    case closures::SiteForm::Direct: {
        // The target's leading parameters are the trace's slots: the captures, then the held arguments.
        const FuncSym &f = *sp.callee;
        size_t pre = sp.trace->captures() + sp.trace->held;
        if (f.wide) {
            std::vector<mlir::Value> all;
            for (size_t i = 0; i < pre; ++i) {
                all.push_back(sp.trace->slot(i));
            }
            all.insert(all.end(), args.begin(), args.end());
            pushObjectArray(all);
        } else {
            for (size_t i = 0; i < pre; ++i) {
                pushAs(sp.trace->slot(i), f.params[i], op);
            }
            pushArgsFor(f, pre);
        }
        callAndPop(f);
        return true;
    }
    case closures::SiteForm::DirectOver: {
        // The target's result is itself a closure, which takes the arguments from `split` on. It is kept in a local
        // because the entry choice can push it more than once. No wide target has this form.
        const FuncSym &f = *sp.callee;
        size_t pre = sp.trace->captures() + sp.trace->held;
        for (size_t i = 0; i < pre; ++i) {
            pushAs(sp.trace->slot(i), f.params[i], op);
        }
        for (size_t j = 0; j < sp.split; ++j) {
            pushAs(args[j], f.params[pre + j], op);
        }
        cb.invokeStatic(f.owner, f.method, f.desc);
        convertTop(f.results[0], SsaKind::Ref, op);
        Local fnv = cb.newLocal(JType::Ref, "java/lang/Object");
        cb.store(fnv);
        emitEntryCallOn([&]() { cb.load(fnv); }, args.drop_front(sp.split), r, sp.sig.substr(sp.split), op);
        return true;
    }
    case closures::SiteForm::StampedBare:
        pushArgsFor(*sp.callee, 0);
        callAndPop(*sp.callee);
        return true;
    case closures::SiteForm::Stamped: {
        // The cast has no guard, because the stamp proves the capture layout. It is to the layout's class, because the
        // stamp does not prove which closure class the object has.
        const closures::CapsClass &C = *sp.caps;
        size_t n = C.letters.size();
        Local obj = cb.newLocal(JType::Ref, C.name);
        push(closure);
        cb.checkcast(C.name);
        cb.store(obj);
        for (size_t i = 0; i < n; ++i) {
            cb.load(obj);
            cb.getField(C.name, "c" + std::to_string(i), C.fieldDesc(i));
        }
        pushArgsFor(*sp.callee, n);
        callAndPop(*sp.callee);
        return true;
    }
    case closures::SiteForm::StampedPap: {
        // The guard is needed: a partial application made by an entry of `Closure` is a generic `Pap`, not an object
        // of the typed PAP class.
        const closures::ClosureClass &K = *sp.cls;
        const closures::PapClass &P = *sp.pap;
        Label slow = cb.newLabel(), end = cb.newLabel();
        push(closure);
        cb.instanceOf(P.name);
        cb.ifZero(Cond::Eq, slow);
        Local obj = cb.newLocal(JType::Ref, P.name);
        push(closure);
        cb.checkcast(P.name);
        cb.store(obj);
        for (size_t i = 0; i < K.n + P.k; ++i) {
            cb.load(obj);
            cb.getField(P.name, "c" + std::to_string(i), P.fieldDesc(K, i));
        }
        pushArgsFor(*sp.callee, K.n + P.k);
        callAndPop(*sp.callee);
        cb.goTo(end);
        cb.bind(slow);
        emitEntryCall(closure, args, r, sp.sig, op);
        cb.bind(end);
        return true;
    }
    case closures::SiteForm::TypedPap: {
        const closures::ClosureClass &K = *sp.cls;
        const closures::PapClass &P = *sp.pap;
        size_t pre = sp.trace->captures() + sp.trace->held;
        for (size_t i = 0; i < pre; ++i) {
            mlir::Value v = sp.trace->slot(i);
            pushAs(v, i < K.n && K.self[i] ? SsaKind::Ref : K.target->params[i], op);
        }
        pushArgsFor(*K.target, pre);
        cb.newInit(P.name, P.ctorDesc(K));
        convertTop(SsaKind::Ref, rk, op);
        pop(r);
        return true;
    }
    case closures::SiteForm::Entry:
        emitEntryCall(closure, args, r, sp.sig, op);
        return true;
    }
    return fail(op, "internal: unknown closure site form");
}

bool FunctionConverter::lowerProjectClosure(mlir::Operation *op) {
    auto idx_attr = op->getAttrOfType<mlir::IntegerAttr>("index");
    if (!idx_attr || idx_attr.getInt() < 0 || op->getNumResults() != 1) {
        return fail(op, "eco.project.closure without index");
    }
    size_t idx = static_cast<size_t>(idx_attr.getInt());
    mlir::Value v = op->getOperand(0);
    mlir::Value r = op->getResult(0);
    SsaKind rk = kindOf(r, op);
    closures::ProjectPlan pp = plan.planProject(op);
    if (pp.kind == closures::ProjectPlan::Traced) {
        pushAs(pp.trace->slot(idx), rk, op);
        pop(r);
        return true;
    }
    Label end = cb.newLabel();
    if (pp.kind == closures::ProjectPlan::Lambda) {
        if (pp.wide) {
            push(v);
            cb.checkcast(pp.wide->name);
            cb.getField(pp.wide->name, "cs", rt::ObjArrDesc);
            cb.iconst(static_cast<i32>(idx));
            cb.op(Op::AALoad);
            unbox(rk);
        } else {
            // The layout is that of the function which a template using this closure names as its `callee`. The cast
            // relies on it without a guard.
            const closures::CapsClass &C = *pp.caps;
            if (idx >= C.letters.size()) {
                return fail(op, "eco.project.closure index " + std::to_string(idx) + " beyond the captures of " +
                                    C.name);
            }
            push(v);
            cb.checkcast(C.name);
            cb.getField(C.name, "c" + std::to_string(idx), C.fieldDesc(idx));
            convertTop(C.letters[idx] == 'O'   ? SsaKind::Ref
                       : C.letters[idx] == 'J' ? SsaKind::I64
                       : C.letters[idx] == 'D' ? SsaKind::F64
                       : C.letters[idx] == 'C' ? SsaKind::I32
                                               : SsaKind::I1,
                       rk, op);
        }
        pop(r);
        return true;
    }
    // Taken to be a partial application of a closure without captures. Each class of `pp.paps` that has the slot is
    // tested for, and any other object is asked through `heldValue`, which returns the value boxed.
    for (const closures::PapClass *P : pp.paps) {
        Label next = cb.newLabel();
        const closures::ClosureClass &K = plan.baseOf(*P);
        if (idx >= K.n + P->k) {
            continue;
        }
        push(v);
        cb.instanceOf(P->name);
        cb.ifZero(Cond::Eq, next);
        push(v);
        cb.checkcast(P->name);
        cb.getField(P->name, "c" + std::to_string(idx), P->fieldDesc(K, idx));
        convertTop(idx < K.n && K.self[idx] ? SsaKind::Ref : K.target->params[idx], rk, op);
        pop(r);
        cb.goTo(end);
        cb.bind(next);
    }
    push(v);
    cb.checkcast(ClosureC);
    cb.iconst(static_cast<i32>(idx));
    cb.invokeVirtual(ClosureC, "heldValue", "(I)Ljava/lang/Object;");
    fromObject(rk);
    pop(r);
    cb.bind(end);
    return true;
}

} // namespace eco::jvm
