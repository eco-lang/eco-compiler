//===- EcoToJvmList.cpp - The eco.list.* templates and eco.project.closure ----===//
//
// The JVM profile turns list.chunks on, so elm/core's List functions arrive as
// eco.list.* template ops (EcoListOps.td; plans/eco-span-05-list.md) and List.map
// calls its callback first element first (SPAN_014/SPAN_015). Lists are Cons/Empty
// (the family cells, shapes.md) on the JVM.
//
// A template that names its `callee` (the compiler proved the closure is that
// function over the op's `captures`) is expanded inline, as natively
// (Passes/EcoSpanTemplate.cpp): a loop over the cells that reads each head at its
// slot kind (`in_kinds`: checkcast Cons<x>, getfield head), calls the callee
// directly (invokestatic, captures first, every value at its JVM type) and, for
// a list result, adds the callee's results at `result_kind` to an
// eco.runtime.ListBuilder that builds the typed cells at the end: no closure
// application, no argument array, no boxing. map, indexed_map, map2..map5,
// filter, foldl, foldr, any, all and filter_map are expanded so; the callback
// order, short-circuiting and results are ListOps's (first to last; foldr last
// to first over the collected heads; any/all stop at the first True/False;
// mapN stops at the shortest list). sort_with keeps ListOps.sortWith (the
// native merge sort's exact comparator sequence), and a template without a
// callee, or with a wide or multi-result callee, is one call of
// eco.runtime.ListOps, which applies the closure (D5). eco.list.filter_map is
// always emitted inline, since its regions decide which results are kept.
//
// eco.project.closure reads flat slot `index` of a template's callback (captures
// first, then held arguments, as natively): EcoToJvmCall.cpp, closures.md §8.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

constexpr const char *ListOpsC = "eco/runtime/ListOps";

// A template with a callback that is one ListOps call over (callback, list).
struct CallbackOp {
    const char *name;
    const char *method;
};
constexpr CallbackOp CallbackOps[] = {
    {"eco.list.map", "map"},       {"eco.list.indexed_map", "indexedMap"}, {"eco.list.filter", "filter"},
    {"eco.list.any", "any"},       {"eco.list.all", "all"},                {"eco.list.sort_with", "sortWith"},
};


constexpr const char *ListBuilderC = "eco/runtime/ListBuilder";

JType jtypeOfLetter(char l) {
    switch (l) {
    case 'J':
        return JType::Long;
    case 'D':
        return JType::Double;
    case 'C':
        return JType::Int;
    default:
        return JType::Ref;
    }
}

// ListBuilder.add<l>, get<l> and build<l>.
std::string builderAdd(char l) { return std::string("add") + l; }
std::string builderAddDesc(char l) { return std::string("(") + shapes::descOf(l) + ")V"; }
std::string builderGet(char l) { return std::string("get") + l; }
std::string builderGetDesc(char l) { return std::string("(I)") + shapes::descOf(l); }
std::string builderBuild(char l) { return std::string("build") + l; }

// Kernel operands (after the callback, before the captures) and callee arguments of a template op
// that lowerListDirect expands, or {0, 0}.
std::pair<size_t, size_t> directShape(llvm::StringRef n) {
    if (n == "eco.list.map" || n == "eco.list.filter" || n == "eco.list.any" || n == "eco.list.all" ||
        n == "eco.list.filter_map") {
        return {1, 1};
    }
    if (n == "eco.list.indexed_map") {
        return {1, 2};
    }
    if (n == "eco.list.foldl" || n == "eco.list.foldr") {
        return {2, 2};
    }
    if (n == "eco.list.map2" || n == "eco.list.map3" || n == "eco.list.map4" || n == "eco.list.map5") {
        size_t k = static_cast<size_t>(n.back() - '0');
        return {k, k};
    }
    return {0, 0};
}

} // namespace

bool FunctionConverter::lowerListOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    auto finish = [&]() {
        mlir::Value r = op->getResult(0);
        unbox(kindOf(r, op));
        pop(r);
        return true;
    };
    if (n != "eco.list.filter_map") {
        bool done = false;
        if (!lowerListDirect(op, done)) {
            return false;
        }
        if (done) {
            return true;
        }
    }
    for (const CallbackOp &c : CallbackOps) {
        if (n == c.name) {
            if (op->getNumOperands() < 2) {
                return fail(op, "template op without callback and list");
            }
            push(op->getOperand(0));
            push(op->getOperand(1));
            cb.invokeStatic(ListOpsC, c.method, "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
            return finish();
        }
    }
    if (n == "eco.list.foldl" || n == "eco.list.foldr") {
        if (op->getNumOperands() < 3) {
            return fail(op, "fold without callback, accumulator and list");
        }
        // An Int, Float or Char accumulator (and result) goes raw to ListOps.foldl{J,D,C}/foldr{J,D,C}.
        SsaKind ak = kindOf(op->getOperand(1), op);
        SsaKind rk = kindOf(op->getResult(0), op);
        const char *suffix = ak != rk ? nullptr : ak == SsaKind::I64 ? "J" : ak == SsaKind::F64 ? "D"
                                                                    : ak == SsaKind::I32 ? "C" : nullptr;
        std::string base = n == "eco.list.foldl" ? "foldl" : "foldr";
        push(op->getOperand(0));
        if (suffix) {
            push(op->getOperand(1));
            push(op->getOperand(2));
            std::string d = descOf(ak);
            cb.invokeStatic(ListOpsC, base + suffix, "(Ljava/lang/Object;" + d + "Ljava/lang/Object;)" + d);
            pop(op->getResult(0));
            return true;
        }
        pushBoxed(op->getOperand(1));
        push(op->getOperand(2));
        cb.invokeStatic(ListOpsC, base, "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
        return finish();
    }
    if (n == "eco.list.map2" || n == "eco.list.map3" || n == "eco.list.map4" || n == "eco.list.map5") {
        unsigned k = static_cast<unsigned>(n.back() - '0');
        if (op->getNumOperands() < 1 + k) {
            return fail(op, "mapN without its lists");
        }
        push(op->getOperand(0));
        pushObjectArray(op->getOperands().slice(1, k));
        cb.invokeStatic(ListOpsC, "mapN", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
        return finish();
    }
    if (n == "eco.list.length") {
        push(op->getOperand(0));
        cb.invokeStatic(ListOpsC, "length", "(Ljava/lang/Object;)J");
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.list.reverse" || n == "eco.list.concat") {
        push(op->getOperand(0));
        cb.invokeStatic(ListOpsC, n == "eco.list.reverse" ? "reverse" : "concat",
                        "(Ljava/lang/Object;)Ljava/lang/Object;");
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.list.take" || n == "eco.list.drop") {
        push(op->getOperand(0));
        push(op->getOperand(1));
        cb.invokeStatic(ListOpsC, n == "eco.list.take" ? "take" : "drop", "(JLjava/lang/Object;)Ljava/lang/Object;");
        pop(op->getResult(0));
        return true;
    }
    if (n == "eco.list.filter_map") {
        return lowerFilterMap(op);
    }
    if (n == "eco.project.closure") {
        return lowerProjectClosure(op);
    }
    handled = false;
    return true;
}

// ========== Direct expansion ==========

const FuncSym *FunctionConverter::directCallee(mlir::Operation *op, size_t kernel_operands, size_t nargs) {
    auto callee = op->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
    if (!callee) {
        return nullptr;
    }
    const FuncSym *f = syms.lookup(callee.getValue());
    size_t captures = op->getNumOperands() - 1 - kernel_operands;
    if (!f || f->wide || f->caf || f->results.size() != 1 || f->params.size() != captures + nargs) {
        return nullptr;
    }
    return f;
}

bool FunctionConverter::directCallbackUse(mlir::OpOperand &u) {
    mlir::Operation *op = u.getOwner();
    if (auto [ank, anargs] = arrayDirectShape(op->getName().getStringRef()); ank != 0) {
        // eco.array.* (EcoToJvmArray.cpp): expanded with a direct call when the callee qualifies.
        return u.getOperandNumber() == 0 && op->getNumOperands() >= 1 + ank && op->getAttr("elem_kind") &&
               op->getAttr("result_kind") && op->getNumResults() == 1 && directCallee(op, ank, anargs);
    }
    if (auto [snk, snargs] = stringDirectShape(op->getName().getStringRef()); snk != 0) {
        // The String templates (EcoToJvmString.cpp): the same rule.
        return u.getOperandNumber() == 0 && op->getNumOperands() >= 1 + snk && op->getAttr("result_kind") &&
               op->getNumResults() == 1 && directCallee(op, snk, snargs);
    }
    auto [nk, nargs] = directShape(op->getName().getStringRef());
    return u.getOperandNumber() == 0 && nk != 0 && op->getNumOperands() >= 1 + nk &&
           op->getAttrOfType<mlir::DenseI64ArrayAttr>("in_kinds") && op->getAttrOfType<mlir::IntegerAttr>("result_kind") &&
           directCallee(op, nk, nargs);
}

void FunctionConverter::convertTop(SsaKind from, SsaKind to, mlir::Operation *where) {
    if (from == to) {
        return;
    }
    if (to == SsaKind::Ref) {
        box(from);
    } else if (from == SsaKind::Ref) {
        unbox(to);
    } else if (jtypeOf(from) != jtypeOf(to)) {
        fail(where, "list template: cannot pass a value of one primitive kind as another");
    }
}

void FunctionConverter::pushHead(Local cur, char l) {
    cb.load(cur);
    if (l == 'O') {
        cb.checkcast(rt::Cons);
        cb.invokeVirtual(rt::Cons, "head", "()Ljava/lang/Object;");
        return;
    }
    std::string cls = shapes::consClass(l);
    cb.checkcast(cls);
    cb.getField(cls, "head", shapes::descOf(l));
}

void FunctionConverter::advanceCell(Local cur) {
    cb.load(cur);
    cb.checkcast(rt::Cons);
    cb.getField(rt::Cons, "tail", rt::ObjDesc);
    cb.store(cur);
}

SsaKind FunctionConverter::callDirect(const FuncSym &f, mlir::ValueRange captures,
                                      const std::vector<std::pair<std::function<void()>, SsaKind>> &args,
                                      mlir::Operation *op) {
    size_t i = 0;
    for (mlir::Value c : captures) {
        push(c);
        convertTop(kindOf(c, op), f.params[i++], op);
    }
    for (auto &[pushArg, k] : args) {
        pushArg();
        convertTop(k, f.params[i++], op);
    }
    cb.invokeStatic(f.owner, f.method, f.desc);
    return f.results[0];
}

bool FunctionConverter::lowerListDirect(mlir::Operation *op, bool &done) {
    done = false;
    llvm::StringRef n = op->getName().getStringRef();
    auto [nk, nargs] = directShape(n);
    if (nk == 0 || op->getNumOperands() < 1 + nk) {
        return true;
    }
    const FuncSym *f = directCallee(op, nk, nargs);
    auto in_kinds = op->getAttrOfType<mlir::DenseI64ArrayAttr>("in_kinds");
    auto result_kind = op->getAttrOfType<mlir::IntegerAttr>("result_kind");
    if (!f || !in_kinds || !result_kind) {
        return true;
    }
    done = true;
    mlir::ValueRange captures = op->getOperands().drop_front(1 + nk);
    char out = shapes::letterOfKind(static_cast<int>(result_kind.getInt()));
    mlir::Value r = op->getResult(0);
    auto letterIn = [&](size_t k) { return shapes::letterOfKind(static_cast<int>(in_kinds[k])); };
    auto headArg = [&](Local cur, char l) {
        return std::pair<std::function<void()>, SsaKind>{[this, cur, l]() { pushHead(cur, l); },
                                                         shapes::kindOfLetter(l)};
    };
    auto newCursor = [&](mlir::Value list) {
        Local cur = cb.newLocal(JType::Ref);
        push(list);
        cb.store(cur);
        return cur;
    };
    auto newBuilder = [&]() {
        Local b = cb.newLocal(JType::Ref, ListBuilderC);
        cb.newInit(ListBuilderC, "()V");
        cb.store(b);
        return b;
    };
    // While `cur` is a cell: body, then cur = cur.tail. `next` is where the body continues the loop.
    auto loop = [&](Local cur, auto body) {
        Label head = cb.newLabel(), next = cb.newLabel(), end = cb.newLabel();
        cb.bind(head);
        cb.load(cur);
        cb.instanceOf(rt::Cons);
        cb.ifZero(Cond::Eq, end);
        body(next, end);
        cb.bind(next);
        advanceCell(cur);
        cb.goTo(head);
        cb.bind(end);
    };
    auto finishList = [&](Local b, char l) {
        cb.load(b);
        cb.invokeVirtual(ListBuilderC, builderBuild(l), "()Ljava/lang/Object;");
        convertTop(SsaKind::Ref, kindOf(r, op), op);
        pop(r);
    };

    if (n == "eco.list.map" || n == "eco.list.indexed_map") {
        bool indexed = n == "eco.list.indexed_map";
        Local cur = newCursor(op->getOperand(1));
        Local b = newBuilder();
        Local idx;
        if (indexed) {
            idx = cb.newLocal(JType::Long);
            cb.lconst(0);
            cb.store(idx);
        }
        char l = letterIn(0);
        loop(cur, [&](Label, Label) {
            cb.load(b);
            std::vector<std::pair<std::function<void()>, SsaKind>> args;
            if (indexed) {
                args.emplace_back([this, idx]() { cb.load(idx); }, SsaKind::I64);
            }
            args.push_back(headArg(cur, l));
            SsaKind rk = callDirect(*f, captures, args, op);
            convertTop(rk, shapes::kindOfLetter(out), op);
            cb.invokeVirtual(ListBuilderC, builderAdd(out), builderAddDesc(out));
            if (indexed) {
                cb.load(idx);
                cb.lconst(1);
                cb.op(Op::LAdd);
                cb.store(idx);
            }
        });
        finishList(b, out);
        return true;
    }
    if (n == "eco.list.map2" || n == "eco.list.map3" || n == "eco.list.map4" || n == "eco.list.map5") {
        std::vector<Local> curs;
        for (size_t k = 0; k < nk; ++k) {
            curs.push_back(newCursor(op->getOperand(static_cast<unsigned>(1 + k))));
        }
        Local b = newBuilder();
        Label head = cb.newLabel(), end = cb.newLabel();
        cb.bind(head);
        for (Local c : curs) {
            cb.load(c);
            cb.instanceOf(rt::Cons);
            cb.ifZero(Cond::Eq, end);
        }
        cb.load(b);
        std::vector<std::pair<std::function<void()>, SsaKind>> args;
        for (size_t k = 0; k < nk; ++k) {
            args.push_back(headArg(curs[k], letterIn(k)));
        }
        SsaKind rk = callDirect(*f, captures, args, op);
        convertTop(rk, shapes::kindOfLetter(out), op);
        cb.invokeVirtual(ListBuilderC, builderAdd(out), builderAddDesc(out));
        for (Local c : curs) {
            advanceCell(c);
        }
        cb.goTo(head);
        cb.bind(end);
        finishList(b, out);
        return true;
    }
    if (n == "eco.list.filter") {
        Local cur = newCursor(op->getOperand(1));
        Local b = newBuilder();
        char l = letterIn(0);
        Local x = cb.newLocal(jtypeOfLetter(l));
        loop(cur, [&](Label next, Label) {
            pushHead(cur, l);
            cb.store(x);
            SsaKind rk = callDirect(*f, captures, {{[this, x]() { cb.load(x); }, shapes::kindOfLetter(l)}}, op);
            convertTop(rk, SsaKind::I1, op);
            cb.ifZero(Cond::Eq, next);
            cb.load(b);
            cb.load(x);
            cb.invokeVirtual(ListBuilderC, builderAdd(l), builderAddDesc(l));
        });
        finishList(b, l);
        return true;
    }
    if (n == "eco.list.any" || n == "eco.list.all") {
        bool any = n == "eco.list.any";
        Local cur = newCursor(op->getOperand(1));
        Local res = cb.newLocal(JType::Int);
        cb.iconst(any ? 0 : 1);
        cb.store(res);
        char l = letterIn(0);
        loop(cur, [&](Label next, Label end) {
            SsaKind rk = callDirect(*f, captures, {headArg(cur, l)}, op);
            convertTop(rk, SsaKind::I1, op);
            // any: continue while False; all: continue while True.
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
    if (n == "eco.list.foldl" || n == "eco.list.foldr") {
        mlir::Value acc0 = op->getOperand(1);
        SsaKind ak = f->params.back();
        Local acc = cb.newLocal(jtypeOf(ak));
        push(acc0);
        convertTop(kindOf(acc0, op), ak, op);
        cb.store(acc);
        Local cur = newCursor(op->getOperand(2));
        char l = letterIn(0);
        if (n == "eco.list.foldl") {
            loop(cur, [&](Label, Label) {
                SsaKind rk = callDirect(*f, captures, {headArg(cur, l), {[this, acc]() { cb.load(acc); }, ak}}, op);
                convertTop(rk, ak, op);
                cb.store(acc);
            });
        } else {
            // The heads first to last, then f over them last to first (ListOps.foldr).
            Local b = newBuilder();
            loop(cur, [&](Label, Label) {
                cb.load(b);
                pushHead(cur, l);
                cb.invokeVirtual(ListBuilderC, builderAdd(l), builderAddDesc(l));
            });
            Local i = cb.newLocal(JType::Int);
            cb.load(b);
            cb.invokeVirtual(ListBuilderC, "size", "()I");
            cb.store(i);
            Label head = cb.newLabel(), end = cb.newLabel();
            cb.bind(head);
            cb.load(i);
            cb.ifZero(Cond::Le, end);
            cb.load(i);
            cb.iconst(1);
            cb.op(Op::ISub);
            cb.store(i);
            SsaKind rk = callDirect(
                *f, captures,
                {{[this, b, i, l]() {
                      cb.load(b);
                      cb.load(i);
                      cb.invokeVirtual(ListBuilderC, builderGet(l), builderGetDesc(l));
                  },
                  shapes::kindOfLetter(l)},
                 {[this, acc]() { cb.load(acc); }, ak}},
                op);
            convertTop(rk, ak, op);
            cb.store(acc);
            cb.goTo(head);
            cb.bind(end);
        }
        cb.load(acc);
        convertTop(ak, kindOf(r, op), op);
        pop(r);
        return true;
    }
    done = false;
    return true;
}

// eco.list.filter_map (EcoSpanTemplate.cpp filterMap): for each element first to last, r = f x; the
// is_just region (argument r) yields an i1; where it holds, the payload region (argument r) yields the
// value to keep, of slot kind `result_kind`, added at that kind to a ListBuilder. Both regions run once
// per element. With a direct callee, f is called with the head at its slot kind; otherwise the closure
// is applied to the boxed head.
bool FunctionConverter::lowerFilterMap(mlir::Operation *op) {
    if (op->getNumRegions() != 2 || op->getNumOperands() < 2) {
        return fail(op, "eco.list.filter_map without two regions, a callback and a list");
    }
    mlir::Block *blocks[2];
    for (unsigned i = 0; i < 2; ++i) {
        mlir::Region &r = op->getRegion(i);
        if (!r.hasOneBlock() || r.front().getNumArguments() != 1) {
            return fail(op, "eco.list.filter_map region without one block of one argument");
        }
        blocks[i] = &r.front();
    }
    const FuncSym *f = directCallee(op, 1, 1);
    auto in_kinds = op->getAttrOfType<mlir::DenseI64ArrayAttr>("in_kinds");
    auto result_kind = op->getAttrOfType<mlir::IntegerAttr>("result_kind");
    char in = in_kinds && in_kinds.size() == 1 ? shapes::letterOfKind(static_cast<int>(in_kinds[0])) : 'O';
    char out = result_kind ? shapes::letterOfKind(static_cast<int>(result_kind.getInt())) : 'O';
    Local builder = cb.newLocal(JType::Ref, ListBuilderC);
    Local cur = cb.newLocal(JType::Ref);
    cb.newInit(ListBuilderC, "()V");
    cb.store(builder);
    push(op->getOperand(1));
    cb.store(cur);
    Label head = cb.newLabel(), skip = cb.newLabel(), done = cb.newLabel();
    cb.bind(head);
    cb.load(cur);
    cb.instanceOf(rt::Cons);
    cb.ifZero(Cond::Eq, done);
    // r = f (head cur), into both regions' arguments.
    if (f) {
        SsaKind rk = callDirect(*f, op->getOperands().drop_front(2),
                                {{[this, cur, in]() { pushHead(cur, in); }, shapes::kindOfLetter(in)}}, op);
        convertTop(rk, SsaKind::Ref, op);
    } else {
        push(op->getOperand(0));
        cb.checkcast(rt::Closure);
        pushHead(cur, 'O'); // Boxed for the closure.
        cb.invokeVirtual(rt::Closure, "call1", "(Ljava/lang/Object;)Ljava/lang/Object;");
    }
    mlir::Value a0 = blocks[0]->getArgument(0), a1 = blocks[1]->getArgument(0);
    if (kindOf(a0, op) != SsaKind::Ref || kindOf(a1, op) != SsaKind::Ref) {
        return fail(op, "eco.list.filter_map regions must take the callback's boxed result");
    }
    cb.dup();
    pop(a0);
    pop(a1);
    for (unsigned i = 0; i < 2; ++i) {
        mlir::Operation *term = nullptr;
        if (!lowerBlock(*blocks[i], term)) {
            return false;
        }
        if (term->getName().getStringRef() != "eco.list.unwrap_yield" || term->getNumOperands() != 1) {
            return fail(term, "eco.list.filter_map region must end in eco.list.unwrap_yield");
        }
        mlir::Value v = term->getOperand(0);
        if (i == 0) {
            if (kindOf(v, term) != SsaKind::I1) {
                return fail(term, "the is_just region of eco.list.filter_map must yield an i1");
            }
            push(v);
            cb.ifZero(Cond::Eq, skip);
        } else {
            cb.load(builder);
            push(v);
            convertTop(kindOf(v, term), shapes::kindOfLetter(out), term);
            cb.invokeVirtual(ListBuilderC, builderAdd(out), builderAddDesc(out));
        }
    }
    cb.bind(skip);
    advanceCell(cur);
    cb.goTo(head);
    cb.bind(done);
    cb.load(builder);
    cb.invokeVirtual(ListBuilderC, builderBuild(out), "()Ljava/lang/Object;");
    pop(op->getResult(0));
    return true;
}

} // namespace eco::jvm
