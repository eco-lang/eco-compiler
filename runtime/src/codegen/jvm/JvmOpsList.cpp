//===- JvmOpsList.cpp - The eco.list.* templates and eco.project.closure ----===//
//
// The JVM profile turns list.chunks on, so elm/core's List functions arrive as
// eco.list.* template ops (EcoListOps.td; plans/eco-span-05-list.md) and List.map
// calls its callback first element first (SPAN_014/SPAN_015). Lists stay plain
// Cons/Empty on the JVM; each template is one call of eco.runtime.ListOps, which
// reproduces the native expansion's callback order, short-circuiting and sharing
// (Passes/EcoSpanTemplate.cpp). The callback is applied as a closure (D5): when
// the op names a `callee`, the closure is that function over the op's
// `captures`, so the captures operands need no code. eco.list.filter_map is
// emitted inline, since its regions decide which results are kept.
//
// eco.project.closure reads applied slot `index` of a closure (captures first,
// as natively), unboxed to the result type.
//
//===----------------------------------------------------------------------===//

#include "JvmFunction.h"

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

} // namespace

bool FunctionLowerer::lowerListOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    auto finish = [&]() {
        mlir::Value r = op->getResult(0);
        unbox(kindOf(r, op));
        pop(r);
        return true;
    };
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
        push(op->getOperand(0));
        pushBoxed(op->getOperand(1));
        push(op->getOperand(2));
        cb.invokeStatic(ListOpsC, n == "eco.list.foldl" ? "foldl" : "foldr",
                        "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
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
        auto idx = op->getAttrOfType<mlir::IntegerAttr>("index");
        if (!idx) {
            return fail(op, "eco.project.closure without index");
        }
        push(op->getOperand(0));
        cb.checkcast(rt::Closure);
        cb.getField(rt::Closure, "applied", rt::ObjArrDesc);
        cb.iconst(static_cast<i32>(idx.getInt()));
        cb.op(Op::AALoad);
        return finish();
    }
    handled = false;
    return true;
}

// eco.list.filter_map (EcoSpanTemplate.cpp filterMap): for each element first to last, r = f x; the
// is_just region (argument r) yields an i1; where it holds, the payload region (argument r) yields the
// value to keep. Both regions run once per element, so allocateLocals treats the op as a loop.
bool FunctionLowerer::lowerFilterMap(mlir::Operation *op) {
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
    Local builder = cb.newLocal(JType::Ref, "java/util/ArrayList");
    Local cur = cb.newLocal(JType::Ref);
    cb.invokeStatic(ListOpsC, "builder", "()Ljava/util/ArrayList;");
    cb.store(builder);
    push(op->getOperand(1));
    cb.store(cur);
    Label head = cb.newLabel(), skip = cb.newLabel(), done = cb.newLabel();
    cb.bind(head);
    cb.load(cur);
    cb.instanceOf(rt::Cons);
    cb.ifZero(Cond::Eq, done);
    // r = f (head cur), into both regions' arguments.
    push(op->getOperand(0));
    cb.load(cur);
    cb.checkcast(rt::Cons);
    cb.getField(rt::Cons, "head", rt::ObjDesc);
    cb.invokeStatic(rt::Closure, "apply1", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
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
            pushBoxed(v);
            cb.load(builder);
            cb.invokeStatic(ListOpsC, "add", "(Ljava/lang/Object;Ljava/util/ArrayList;)V");
        }
    }
    cb.bind(skip);
    cb.load(cur);
    cb.checkcast(rt::Cons);
    cb.getField(rt::Cons, "tail", rt::ObjDesc);
    cb.store(cur);
    cb.goTo(head);
    cb.bind(done);
    cb.load(builder);
    cb.invokeStatic(ListOpsC, "build", "(Ljava/util/ArrayList;)Ljava/lang/Object;");
    pop(op->getResult(0));
    return true;
}

} // namespace eco::jvm
