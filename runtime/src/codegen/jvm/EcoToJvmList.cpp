//===- EcoToJvmList.cpp - list templates as loops ------------------------------===//
//
// Many of elm/core's list functions that take a callback reach the back end as
// templates, ops such as `eco.list.map`. There are two ways to lower one:
//
//   * As a loop in place of the op, if the callback's function can be called
//     directly (`directCallee`). Each element is read as its slot kind says, so an
//     Int, Float or Char can go from the list to the function and from its result
//     to the new list without a box, and no closure is applied.
//   * As one call of a method of the Java class `eco.runtime.ListOps`, which
//     applies the closure to the elements.
//
// Two templates have only one way. `eco.list.sort_with` is always a call.
// `ListOps.sortWith` follows the same algorithm as the native expansion of this
// op, so a comparator that gives the same answers is called with the same pairs
// in the same order. `eco.list.filter_map` is always a loop, because it has
// regions, code of the function being converted, that decide what is kept. Its
// loop applies the closure if there is no function to call.
//
// A program can observe the calls of a callback, for example through `Debug.log`,
// so the two ways must make the same calls in the same order. The callback is
// called on the elements first to last, except by `foldr`, which calls it last to
// first, and by `sort_with`, which calls it on the pairs that its sort compares.
// `any` stops at the first True, `all` at the first False, and `map2` to `map5`
// at the end of the shortest list.
//
// A loop that makes a list adds the elements to a `ListBuilder`, a Java object that
// links the cells from first to last.
//
// A list can contain chunk views, nodes whose first elements are a run of an array.
// The loops read a run from its array, because taking the tail of a view inside its
// run creates another view. This is done in two ways:
//
//   * A loop over one list has two arms, for a plain cell and for a chunk view. The
//     second is a counted loop over the run. The code for an element is emitted
//     once in each.
//   * A loop over several lists, and that of `filter_map`, fetches each element
//     through a `ListReader`, which keeps its place in a run in variables. The code
//     for an element is then emitted once, which for `filter_map` includes the
//     regions.
//
// Either way a view is recognised only if its class is the one for the slot
// letter that the loop reads: `J` for an Int, `D` for a Float, `C` for a Char and
// `O` for an object. A view of raw elements that are read as objects is walked
// like cells, which gives the same elements but creates views. So is every view
// if `chunkArmsEnabled` is false.
//
// The templates without a callback that `lowerListOp` takes, such as
// `eco.list.reverse`, are calls of `ListOps` too. Two more parts are at the end of
// the file: outlining, which moves loops into helper methods, and the lowering of
// `List.range`.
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

/// The internal name of the Java class whose methods do the work of the list templates that are lowered as calls.
constexpr const char *ListOpsC = "eco/runtime/ListOps";

/// A template that takes a callback and one list, with the method of `ListOps` that takes the same two. The op's
/// other operands, the callback's captures, are not passed, because the closure holds them.
struct CallbackOp {
    const char *name;
    const char *method;
};
/// The templates that can be lowered as a call of `ListOps` with the callback and the list, both and the result as
/// objects. The folds and `map2` to `map5` have other parameters and are not here.
constexpr CallbackOp CallbackOps[] = {
    {"eco.list.map", "map"},       {"eco.list.indexed_map", "indexedMap"}, {"eco.list.filter", "filter"},
    {"eco.list.any", "any"},       {"eco.list.all", "all"},                {"eco.list.sort_with", "sortWith"},
};

/// The internal name of the Java class that builds a list from elements added first to last.
constexpr const char *ListBuilderC = "eco/runtime/ListBuilder";
/// The internal name of the Java class in which `foldr` collects the elements, to read them back last to first.
///
/// It is a subclass of `ListBuilder` that keeps an array in place of cells. The code calls it through the methods of
/// `ListBuilder`.
constexpr const char *FoldrBuilderC = "eco/runtime/FoldrBuilder";

/// Returns the type of a local that holds an element with the slot letter `l`: `Ref` for `O` and any other character
/// that is not `J`, `D` or `C`.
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

/// Returns the name of the method of `ListBuilder` that adds an element with the slot letter `l`.
std::string builderAdd(char l) { return std::string("add") + l; }
/// Returns the descriptor of the method `builderAdd(l)`.
std::string builderAddDesc(char l) { return std::string("(") + shapes::descOf(l) + ")V"; }
/// Returns the name of the method of `ListBuilder` that returns the element at an index, for the slot letter `l`.
std::string builderGet(char l) { return std::string("get") + l; }
/// Returns the descriptor of the method `builderGet(l)`.
std::string builderGetDesc(char l) { return std::string("(I)") + shapes::descOf(l); }
/// Returns the name of the method of `ListBuilder` that returns the list of the elements added, for the slot letter
/// `l`.
std::string builderBuild(char l) { return std::string("build") + l; }

/// Returns the shape of the list template named `n` if it can call its callback's function directly, or two zeros.
///
/// The first number is how many operands the op has between its callback and the callback's captures. The second is how
/// many arguments the op gives the callback, after the captures. `eco.list.sort_with` gives two zeros.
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
        // The folds of ListOps have variants that take and return a raw Int, Float or Char. They are used if the
        // accumulator and the result have the same such kind. Otherwise the accumulator is passed as an object.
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

// ========== Templates as loops ==========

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
    // If the answer is true the closure may never be built, so it must imply that the op's lowering calls the function
    // directly.
    mlir::Operation *op = u.getOwner();
    if (auto [ank, anargs] = arrayDirectShape(op->getName().getStringRef()); ank != 0) {
        return u.getOperandNumber() == 0 && op->getNumOperands() >= 1 + ank && op->getAttr("elem_kind") &&
               op->getAttr("result_kind") && op->getNumResults() == 1 && directCallee(op, ank, anargs);
    }
    if (auto [snk, snargs] = stringDirectShape(op->getName().getStringRef()); snk != 0) {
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
        // Not in a run. A new local starts as zero, but only once in the method, and the template may be in a loop.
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
        // Inside a run: x = arr[i++].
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
        // A chunk view: enter its run. `cur` moves on to the list after the run at once.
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
    // A cell, a view that is not of the class for this letter, or any view if the arms are off.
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
    // Emits a loop over the list in `cur`, whose elements are read as the letter `l`. `body(pushElement, next, end)`
    // emits the code for one element: `pushElement` pushes the element, a branch to `next` goes on to the next element
    // and one to `end` leaves the loop. With chunk arms `body` is called twice, for a cell and for an element of a run,
    // so it must not depend on being called once.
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
        // An element of every list is fetched before the call, so the callback is not called once any list has ended.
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
            // `any` goes on after a False, `all` after a True.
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
            // A list can only be walked forwards, so the elements are collected first and then read back from the end.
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
    // The closure is applied through `call1`, which takes an object, so without a direct callee the elements are read
    // as objects.
    ListReader rd = newListReader(op->getOperand(1), f ? in : 'O');
    Label head = cb.newLabel(), skip = cb.newLabel(), done = cb.newLabel();
    cb.bind(head);
    fetchElement(rd, done);
    // Call the callback. Its result is the argument of both regions.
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

// ========== Template outlining ==========
//
// A helper method contains the loop that would otherwise stand in the function's method. A second converter makes it,
// with `runTemplateHelper`. It makes none of the analyses that `run` makes before it lowers a body, so the regions of
// an `eco.list.filter_map` can get different instructions in a helper. The parameters are the live-ins, the values
// from outside the op that the loop reads.
//
// For a template that `lowerListDirect` expands, the loop depends only on the op's name and attributes and on the kinds
// of the live-ins and the result. These make the key by which equal instances in a class share a helper. The loop of an
// `eco.list.filter_map` depends on its regions too, which are not compared, so each instance gets its own helper. It is
// moved only if the regions use no value from outside the op.
//
// A helper is named `<method>~lt<n>`, where `<method>` is the method for which it was first made and `n` counts the
// helpers of the class in the order they are made, so that converting a program again with the same settings gives
// the same names. The method of an Elm function cannot have such a name, because in one a `~` is followed by two
// hexadecimal digits or by `empty` (`sanitizeMethodName`).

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
        // The callback, operand 0, is read only if there is no function to call directly.
        bool direct = directCallee(op, 1, 1) != nullptr;
        for (unsigned i = direct ? 1 : 0; i < op->getNumOperands(); ++i) {
            live_ins.push_back(op->getOperand(i));
        }
        // The number of the helper makes the key unique.
        key = "#filter_map " + std::to_string(outline_state->next);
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
    // Counted because a JVM method takes at most 255 slots of parameters, of which a long or a double takes two.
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

// ========== List.range ==========

namespace {

/// Returns whether `List.range` gets a lowering of its own. It does unless `ECO_JVM_LIST_RANGE` was `0` in the
/// environment at the first call.
bool listRangeEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_LIST_RANGE");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

/// Returns whether `name` is `prefix` followed by one or more decimal digits and nothing else.
///
/// The symbol of an Elm function specialised to some types has this form. The prefix is then the module's name with
/// `_` for each `.`, another `_`, the function's name and `_$_`, and the number tells the specialisations apart. The
/// package is not part of the symbol.
bool monoSymbol(llvm::StringRef name, llvm::StringRef prefix) {
    if (!name.consume_front(prefix) || name.empty()) {
        return false;
    }
    return llvm::all_of(name, [](char c) { return c >= '0' && c <= '9'; });
}

/// Returns whether `t` is an integer type of 64 bits.
bool isI64(mlir::Type t) { return t.isInteger(64); }

/// Returns whether `t` is `!eco.value`.
bool isEcoValue(mlir::Type t) { return llvm::isa<::eco::ValueType>(t); }

} // namespace

// elm/core defines `range lo hi` as `rangeHelp lo hi []`, where `rangeHelp` puts one number after another in front of
// its third argument. The function must be exactly that: the empty list, a call with the two parameters and that
// list, and the return of the result. Of `rangeHelp` only the symbol, the signature and that it is not a kernel
// function are checked, not the body. So the lowering relies on `rangeHelp` being the one of elm/core.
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
