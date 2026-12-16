//===- EcoToJvmList.cpp - The eco.list.* templates and eco.project.closure ----===//
//
// The JVM profile turns list.chunks on, so elm/core's List functions arrive as
// eco.list.* template ops (EcoListOps.td; plans/eco-span-05-list.md) and List.map
// calls its callback first element first (SPAN_014/SPAN_015). Lists are Cons/Empty
// (the family cells, values-and-shapes.md §2) on the JVM.
//
// A template that names its `callee` (the compiler proved the closure is that
// function over the op's `captures`) is expanded inline, as natively
// (Passes/EcoSpanTemplate.cpp): a loop over the cells that reads each head at its
// slot kind (`in_kinds`: checkcast Cons<x>, getfield head), calls the callee
// directly (invokestatic, captures first, every value at its JVM type) and, for
// a list result, adds the callee's results at `result_kind` to an
// eco.runtime.ListBuilder that links the typed cells first to last (foldr: a FoldrBuilder array): no closure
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
// Chunk views (JVM phase 6 plan 04 S3, K7): a list may hold eco/runtime/shape/Chunk<x> views, each a
// Cons<x> over a run a[off, end) of a typed backing. The inline loops read such a run straight from
// its backing instead of walking it view by view through Cons.tail(): a single-list template tests
// each node for the Chunk<x> of its element letter and runs its body in a counted loop over the run
// (the body emitted twice, once per arm; then cur = next); mapN and filter_map fetch each element
// through a ListReader (the run's backing and indices kept in locals), so filter_map's regions are
// emitted once. The callee sees the same elements in the same order either way. A view of another
// letter (a boxed-element template over a typed view) takes the cell path, through Cons.tail().
// ECO_JVM_LIST_CHUNK_ARMS=0 turns the arms off (A/B).
//
// eco.project.closure reads flat slot `index` of a template's callback (captures
// first, then held arguments, as natively): EcoToJvmCall.cpp, closures-and-calls.md §10.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/IR/BuiltinAttributes.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <cstring>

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
// foldr's head buffer: a ListBuilder subclass that keeps an array (ListBuilder itself builds cells
// forward; plans/jvm-phase6-03-forward-lists.md). Called through ListBuilder's methods.
constexpr const char *FoldrBuilderC = "eco/runtime/FoldrBuilder";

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
    if (outline_level > 0) {
        bool done = false;
        if (!outlineTemplate(op, done)) {
            return false;
        }
        if (done) {
            return true;
        }
    }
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
    cb.invokeVirtual(rt::Cons, "tail", "()Ljava/lang/Object;");
    cb.store(cur);
}

bool FunctionConverter::chunkArmsEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_LIST_CHUNK_ARMS");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

FunctionConverter::ListReader FunctionConverter::newListReader(mlir::Value list, char l) {
    ListReader r;
    r.letter = l;
    r.cur = cb.newLocal(JType::Ref);
    r.x = cb.newLocal(jtypeOfLetter(l));
    push(list);
    cb.store(r.cur);
    if (chunkArmsEnabled()) {
        r.arr = cb.newLocal(JType::Ref, shapes::chunkArrayDesc(l));
        r.i = cb.newLocal(JType::Int);
        r.end = cb.newLocal(JType::Int);
        // Not in a run (the template may itself be inside a loop: reset, not just the entry zero).
        cb.iconst(0);
        cb.store(r.i);
        cb.iconst(0);
        cb.store(r.end);
    }
    return r;
}

void FunctionConverter::fetchElement(ListReader &r, Label end) {
    Label got = cb.newLabel();
    Label top = cb.newLabel(), cell = cb.newLabel();
    bool arms = chunkArmsEnabled();
    if (arms) {
        // Inside a Chunk<l>'s run: x = arr[i++].
        cb.bind(top);
        cb.load(r.i);
        cb.load(r.end);
        cb.ifICmp(Cond::Ge, cell);
        cb.load(r.arr);
        cb.load(r.i);
        cb.op(shapes::chunkArrayLoad(r.letter));
        cb.store(r.x);
        cb.load(r.i);
        cb.iconst(1);
        cb.op(Op::IAdd);
        cb.store(r.i);
        cb.goTo(got);
    }
    cb.bind(cell);
    cb.load(r.cur);
    cb.instanceOf(rt::Cons);
    cb.ifZero(Cond::Eq, end);
    if (arms) {
        // A Chunk<l>: take its run [off, end) and continue at its next.
        Label plain = cb.newLabel();
        std::string ch = shapes::chunkClass(r.letter);
        cb.load(r.cur);
        cb.instanceOf(ch);
        cb.ifZero(Cond::Eq, plain);
        cb.load(r.cur);
        cb.checkcast(ch);
        cb.getField(ch, "a", shapes::chunkArrayDesc(r.letter));
        cb.store(r.arr);
        cb.load(r.cur);
        cb.checkcast(ch);
        cb.getField(ch, "off", "I");
        cb.store(r.i);
        cb.load(r.cur);
        cb.checkcast(ch);
        cb.getField(ch, "end", "I");
        cb.store(r.end);
        cb.load(r.cur);
        cb.checkcast(ch);
        cb.getField(ch, "next", rt::ObjDesc);
        cb.store(r.cur);
        cb.goTo(top);
        cb.bind(plain);
    }
    // A cell (or a view of another class: Cons.tail() then makes the next view).
    pushHead(r.cur, r.letter);
    cb.store(r.x);
    advanceCell(r.cur);
    cb.bind(got);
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
    if (chunkArmsEnabled()) {
        ++inline_templates;
    }
    mlir::ValueRange captures = op->getOperands().drop_front(1 + nk);
    char out = shapes::letterOfKind(static_cast<int>(result_kind.getInt()));
    mlir::Value r = op->getResult(0);
    auto letterIn = [&](size_t k) { return shapes::letterOfKind(static_cast<int>(in_kinds[k])); };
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
    // While `cur` is a cell: body(push the head as `l`, next, end), then cur = cur.tail(). `next` is
    // where the body continues the loop, `end` where it leaves it. With the chunk arms (plan 04 S3), a
    // Chunk<l> is read as a counted loop over its run a[off, end), the body emitted a second time with
    // the element pushed from the array, then cur = its next: no view per element. The callee sees
    // the same elements in the same order either way.
    auto loop = [&](Local cur, char l, auto body) {
        Label head = cb.newLabel(), next = cb.newLabel(), end = cb.newLabel(), chunk = cb.newLabel();
        bool arms = chunkArmsEnabled();
        std::string ch = shapes::chunkClass(l);
        cb.bind(head);
        cb.load(cur);
        cb.instanceOf(rt::Cons);
        cb.ifZero(Cond::Eq, end);
        if (arms) {
            cb.load(cur);
            cb.instanceOf(ch);
            cb.ifZero(Cond::Ne, chunk);
        }
        body(std::function<void()>([this, cur, l]() { pushHead(cur, l); }), next, end);
        cb.bind(next);
        advanceCell(cur);
        cb.goTo(head);
        if (arms) {
            Local arr = cb.newLocal(JType::Ref, shapes::chunkArrayDesc(l));
            Local i = cb.newLocal(JType::Int), e = cb.newLocal(JType::Int);
            Label inner = cb.newLabel(), inext = cb.newLabel(), idone = cb.newLabel();
            cb.bind(chunk);
            cb.load(cur);
            cb.checkcast(ch);
            cb.getField(ch, "a", shapes::chunkArrayDesc(l));
            cb.store(arr);
            cb.load(cur);
            cb.checkcast(ch);
            cb.getField(ch, "off", "I");
            cb.store(i);
            cb.load(cur);
            cb.checkcast(ch);
            cb.getField(ch, "end", "I");
            cb.store(e);
            cb.bind(inner);
            cb.load(i);
            cb.load(e);
            cb.ifICmp(Cond::Ge, idone);
            body(std::function<void()>([this, arr, i, l]() {
                     cb.load(arr);
                     cb.load(i);
                     cb.op(shapes::chunkArrayLoad(l));
                 }),
                 inext, end);
            cb.bind(inext);
            cb.load(i);
            cb.iconst(1);
            cb.op(Op::IAdd);
            cb.store(i);
            cb.goTo(inner);
            cb.bind(idone);
            cb.load(cur);
            cb.checkcast(ch);
            cb.getField(ch, "next", rt::ObjDesc);
            cb.store(cur);
            cb.goTo(head);
        }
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
        loop(cur, l, [&](std::function<void()> h, Label, Label) {
            cb.load(b);
            std::vector<std::pair<std::function<void()>, SsaKind>> args;
            if (indexed) {
                args.emplace_back([this, idx]() { cb.load(idx); }, SsaKind::I64);
            }
            args.emplace_back(h, shapes::kindOfLetter(l));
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
        // One reader per list (chunk runs read from their backings); the elements are fetched before
        // the call, which stops at the shortest list.
        std::vector<ListReader> rs;
        for (size_t k = 0; k < nk; ++k) {
            rs.push_back(newListReader(op->getOperand(static_cast<unsigned>(1 + k)), letterIn(k)));
        }
        Local b = newBuilder();
        Label head = cb.newLabel(), end = cb.newLabel();
        cb.bind(head);
        for (ListReader &rd : rs) {
            fetchElement(rd, end);
        }
        cb.load(b);
        std::vector<std::pair<std::function<void()>, SsaKind>> args;
        for (ListReader &rd : rs) {
            Local x = rd.x;
            args.emplace_back([this, x]() { cb.load(x); }, shapes::kindOfLetter(rd.letter));
        }
        SsaKind rk = callDirect(*f, captures, args, op);
        convertTop(rk, shapes::kindOfLetter(out), op);
        cb.invokeVirtual(ListBuilderC, builderAdd(out), builderAddDesc(out));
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
        loop(cur, l, [&](std::function<void()> h, Label next, Label) {
            h();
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
        loop(cur, l, [&](std::function<void()> h, Label next, Label end) {
            SsaKind rk = callDirect(*f, captures, {{h, shapes::kindOfLetter(l)}}, op);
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
            loop(cur, l, [&](std::function<void()> h, Label, Label) {
                SsaKind rk =
                    callDirect(*f, captures, {{h, shapes::kindOfLetter(l)}, {[this, acc]() { cb.load(acc); }, ak}}, op);
                convertTop(rk, ak, op);
                cb.store(acc);
            });
        } else {
            // The heads first to last into a FoldrBuilder (an array: ListBuilder links cells forward),
            // then f over them last to first (ListOps.foldr).
            Local b = cb.newLocal(JType::Ref, ListBuilderC);
            cb.newInit(FoldrBuilderC, "()V");
            cb.store(b);
            loop(cur, l, [&](std::function<void()> h, Label, Label) {
                cb.load(b);
                h();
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
    if (chunkArmsEnabled()) {
        ++inline_templates;
    }
    auto in_kinds = op->getAttrOfType<mlir::DenseI64ArrayAttr>("in_kinds");
    auto result_kind = op->getAttrOfType<mlir::IntegerAttr>("result_kind");
    char in = in_kinds && in_kinds.size() == 1 ? shapes::letterOfKind(static_cast<int>(in_kinds[0])) : 'O';
    char out = result_kind ? shapes::letterOfKind(static_cast<int>(result_kind.getInt())) : 'O';
    Local builder = cb.newLocal(JType::Ref, ListBuilderC);
    cb.newInit(ListBuilderC, "()V");
    cb.store(builder);
    // The elements first to last (a chunk's run from its backing, plan 04 S3), at the callee's letter,
    // boxed for a closure.
    ListReader rd = newListReader(op->getOperand(1), f ? in : 'O');
    Label head = cb.newLabel(), skip = cb.newLabel(), done = cb.newLabel();
    cb.bind(head);
    fetchElement(rd, done);
    // r = f x, into both regions' arguments.
    Local x = rd.x;
    if (f) {
        SsaKind rk = callDirect(*f, op->getOperands().drop_front(2),
                                {{[this, x]() { cb.load(x); }, shapes::kindOfLetter(in)}}, op);
        convertTop(rk, SsaKind::Ref, op);
    } else {
        push(op->getOperand(0));
        cb.checkcast(rt::Closure);
        cb.load(x);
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
    cb.goTo(head);
    cb.bind(done);
    cb.load(builder);
    cb.invokeVirtual(ListBuilderC, builderBuild(out), "()Ljava/lang/Object;");
    pop(op->getResult(0));
    return true;
}


// ========== Template outlining (P6-06, JVM_CGEN_014) ==========
//
// A function whose method would be over the outlining budget with its list templates expanded inline
// (EcoToJvmModule.cpp measures it) is converted again with its templates as calls of private static
// synthetic helper methods of its class: each helper is the same inline expansion (chunk arms and the
// specialised direct callee included) over its parameters, the template's live-in values. A direct
// template (lowerListDirect: map, indexed_map, map2..map5, filter, foldl, foldr, any, all) takes its
// lists, accumulator and captures, and its expansion depends only on the op's name and attributes and
// the kinds of those values, so instances with the same key share one helper in the class (SExpr_eval's
// 15 map2 copies). An eco.list.filter_map is outlined when its regions use no value from outside the op
// (they are then lowered inside the helper), one helper per instance. Helpers are named
// <method>~lt<n>, n counting the class's helpers in conversion order (deterministic).

bool FunctionConverter::outlineTemplate(mlir::Operation *op, bool &done) {
    done = false;
    llvm::StringRef n = op->getName().getStringRef();
    bool filter_map = n == "eco.list.filter_map";
    bool mapn = n == "eco.list.map2" || n == "eco.list.map3" || n == "eco.list.map4" || n == "eco.list.map5";
    if (!outline_state || (outline_level < 2 && !mapn && !filter_map) || !chunkArmsEnabled() ||
        op->getNumResults() != 1) {
        return true;
    }
    llvm::SmallVector<mlir::Value, 8> live_ins;
    std::string key;
    if (filter_map) {
        if (op->getNumRegions() != 2 || op->getNumOperands() < 2) {
            return true;
        }
        bool closed = true;
        op->walk([&](mlir::Operation *inner) {
            if (inner == op) {
                return;
            }
            for (mlir::Value v : inner->getOperands()) {
                mlir::Region *r = v.getParentRegion();
                if (!r || !op->isAncestor(r->getParentOp())) {
                    closed = false;
                }
            }
        });
        if (!closed) {
            return true;
        }
        bool direct = directCallee(op, 1, 1) != nullptr;
        for (unsigned i = direct ? 1 : 0; i < op->getNumOperands(); ++i) {
            live_ins.push_back(op->getOperand(i));
        }
        key = "#filter_map " + std::to_string(outline_state->next); // Never shared.
    } else {
        auto [nk, nargs] = directShape(n);
        if (nk == 0 || op->getNumOperands() < 1 + nk || !op->getAttrOfType<mlir::DenseI64ArrayAttr>("in_kinds") ||
            !op->getAttrOfType<mlir::IntegerAttr>("result_kind") || !directCallee(op, nk, nargs)) {
            return true;
        }
        for (unsigned i = 1; i < op->getNumOperands(); ++i) {
            live_ins.push_back(op->getOperand(i));
        }
        llvm::raw_string_ostream os(key);
        os << n << ' ';
        op->getAttrDictionary().print(os);
    }
    // The helper's signature: the live-ins' kinds, the result's kind.
    std::vector<SsaKind> params;
    std::string desc = "(";
    size_t slots = 0;
    for (mlir::Value v : live_ins) {
        SsaKind k = kindOf(v, op);
        params.push_back(k);
        desc += descOf(k);
        slots += (k == SsaKind::I64 || k == SsaKind::F64) ? 2 : 1;
    }
    SsaKind rk = kindOf(op->getResult(0), op);
    desc += std::string(")") + descOf(rk);
    if (!error.empty() || slots > 255) {
        return error.empty();
    }
    key += " " + desc;
    std::string name;
    if (auto it = outline_state->helpers.find(key); it != outline_state->helpers.end()) {
        name = it->second;
    } else {
        name = fn.method + "~lt" + std::to_string(outline_state->next++);
        FuncSym hs;
        hs.name = fn.name + "~lt";
        hs.owner = fn.owner;
        hs.method = name;
        hs.desc = desc;
        hs.params = params;
        hs.results = {rk};
        hs.op = fn.op;
        FunctionConverter hc(syms, plan, cw, hs, lits, eqs, Acc::Private | Acc::Static | Acc::Synthetic);
        if (std::string e = hc.runTemplateHelper(op, live_ins); !e.empty()) {
            return fail(op, "outlining a list template: " + e);
        }
        outline_state->helpers.emplace(key, name);
    }
    for (mlir::Value v : live_ins) {
        push(v);
    }
    cb.invokeStatic(fn.owner, name, desc);
    pop(op->getResult(0));
    ++outlined_templates;
    done = true;
    return true;
}

std::string FunctionConverter::runTemplateHelper(mlir::Operation *op, llvm::ArrayRef<mlir::Value> live_ins) {
    for (auto [i, v] : llvm::enumerate(live_ins)) {
        bindLocal(v, cb.param(i));
    }
    if (op->getName().getStringRef() == "eco.list.filter_map") {
        lowerFilterMap(op);
    } else {
        bool done = false;
        if (lowerListDirect(op, done) && !done) {
            fail(op, "the template could not be expanded");
        }
    }
    if (!error.empty()) {
        return error;
    }
    push(op->getResult(0));
    cb.returnValue();
    Result<MethodInfo> m = cb.finish();
    if (!m) {
        return fn.method + ": " + m.error().message;
    }
    if (Status s = cw.addMethod(std::move(*m)); !s) {
        return fn.method + ": " + s.error().message;
    }
    return "";
}

// ----- elm/core List.range (JVM phase 6 plan 04 S5, JVM_CGEN_013) -----
//
// elm/core's `range lo hi = rangeHelp lo hi []`, with rangeHelp a cons accumulator, builds [lo .. hi] as
// cells. It is lowered as one call of eco.runtime.ChunkBuilder.range, which makes the same cells up to
// 32 elements and chunk views over filled long[] runs above (what native's EcoListTemplate Phase 1 makes
// of rangeHelp). The match is exact: the symbol List_range_$_<digits>, the signature
// (i64, i64) -> !eco.value, and a body of exactly `eco.constant Empty`, an eco.call of a defined
// List_rangeHelp_$_<digits> of signature (i64, i64, !eco.value) -> !eco.value on (the first parameter,
// the second, that constant), and a return of its result. Any other function, or ECO_JVM_LIST_RANGE=0
// (A/B), is lowered as written. (A generic rewrite of every scf.while cons accumulator, Phase 1's, was
// measured slower on the JVM: its per-iteration budget cost nqueens 7% without making a chunk, and
// element-wise building cost list-map 30% against allocating cells.)
namespace {

bool listRangeEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_LIST_RANGE");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

// `prefix` followed by one or more decimal digits and nothing else.
bool monoSymbol(llvm::StringRef name, llvm::StringRef prefix) {
    if (!name.consume_front(prefix) || name.empty()) {
        return false;
    }
    return llvm::all_of(name, [](char c) { return c >= '0' && c <= '9'; });
}

bool isI64(mlir::Type t) { return t.isInteger(64); }

bool isEcoValue(mlir::Type t) { return llvm::isa<::eco::ValueType>(t); }

} // namespace

bool FunctionConverter::lowerListRangeBody() {
    if (!listRangeEnabled() || fn.kernel || fn.wide || fn.caf || !monoSymbol(fn.name, "List_range_$_")) {
        return false;
    }
    mlir::FunctionType ft = fn.type;
    if (ft.getNumInputs() != 2 || ft.getNumResults() != 1 || !isI64(ft.getInput(0)) || !isI64(ft.getInput(1)) ||
        !isEcoValue(ft.getResult(0))) {
        return false;
    }
    mlir::func::FuncOp f = fn.op;
    if (!f.getBody().hasOneBlock()) {
        return false;
    }
    mlir::Block &entry = f.getBody().front();
    if (entry.getNumArguments() != 2) {
        return false;
    }
    llvm::SmallVector<mlir::Operation *, 3> ops;
    for (mlir::Operation &op : entry) {
        ops.push_back(&op);
    }
    if (ops.size() != 3) {
        return false;
    }
    mlir::Operation *nil = ops[0], *call = ops[1], *ret = ops[2];
    auto c = llvm::dyn_cast<::eco::ConstantOp>(nil);
    if (!c || c.getKind() != ::eco::ConstantKind::Empty) {
        return false;
    }
    if (call->getName().getStringRef() != "eco.call" || call->getNumOperands() != 3 || call->getNumResults() != 1) {
        return false;
    }
    auto callee = call->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
    if (!callee || !monoSymbol(callee.getValue(), "List_rangeHelp_$_")) {
        return false;
    }
    const FuncSym *help = syms.lookup(callee.getValue());
    if (!help || help->kernel) {
        return false;
    }
    mlir::FunctionType ht = help->type;
    if (ht.getNumInputs() != 3 || ht.getNumResults() != 1 || !isI64(ht.getInput(0)) || !isI64(ht.getInput(1)) ||
        !isEcoValue(ht.getInput(2)) || !isEcoValue(ht.getResult(0))) {
        return false;
    }
    if (call->getOperand(0) != entry.getArgument(0) || call->getOperand(1) != entry.getArgument(1) ||
        call->getOperand(2) != nil->getResult(0)) {
        return false;
    }
    llvm::StringRef rn = ret->getName().getStringRef();
    if ((rn != "eco.return" && rn != "func.return") || ret->getNumOperands() != 1 ||
        ret->getOperand(0) != call->getResult(0)) {
        return false;
    }
    cb.load(cb.param(0));
    cb.load(cb.param(1));
    cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
    cb.invokeStatic("eco/runtime/ChunkBuilder", "range", "(JJLjava/lang/Object;)Ljava/lang/Object;");
    cb.returnValue();
    return true;
}

} // namespace eco::jvm
