//===- EcoListFusion.cpp - Lists that are made only to be walked once -----===//
//
// `List.sum (List.map f xs)` makes a list, walks it once and drops it. This pass joins the two, so that the list in the
// middle is never made (fusion, or deforestation).
//
// It works on the `eco.list.*` template ops, before EcoSpanTemplate expands them. Each specialization of a core List
// function is a function of its own that holds one such op (a *wrapper*), so a list function and its consumer meet as
// two calls in their caller. A pair is joined if the list has one use, and if that use is in the same block as the
// maker, or below it in branches only. (In a loop, the maker's work would be done again in every round.) The wrappers'
// bodies are then copied to the place of the consumer.
//
// Two forms of maker:
//
// - A *stage*: map, filter, filterMap or reverse. What it does to one element is put in front of what the consumer does
//   with one, in a new function `<caller>$fused<n>`, which becomes the callback of one op over the maker's own input.
// - A *short list*: a list written out, or a call of a small function that does no more than build one of at most
//   `kMaxShort` elements, by branches perhaps. The consumer is unrolled over the elements.
//
// Elm functions are pure, so moving the maker's work to the consumer, or leaving out elements that `any` never asks
// for, changes nothing but which Debug.log lines come and how those of the two callbacks mix. Each callback by itself still
// sees the elements in the order of SPAN_014: first to last, and in `foldr` last to first. A pair for which that cannot be
// had is not joined (`keepsOrder`): `List.map f xs ++ ys`, for one, would be built from the end. The pass runs before
// `createEcoOwnerTokensPass`, so that no object is written in place between the maker and the consumer.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "../Passes.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <string>

using namespace mlir;
using namespace ::eco;

namespace {

constexpr unsigned kMaxShort = 4;     ///< The most elements of a list that a consumer is unrolled over.
constexpr unsigned kMaxShortOps = 40; ///< The most ops in a function that is taken for the maker of a short list.

int64_t kindOf(Type t) { return t.isInteger(64) ? 1 : t.isF64() ? 2 : t.isInteger(32) ? 3 : 0; }

/// The callback of a template op: what to call, and the values that the call needs besides the elements.
struct Callback {
    FlatSymbolRefAttr callee;
    SmallVector<Value> env; ///< The captures of a direct call, or the closure alone if there is no `callee`.
    SmallVector<int64_t> in;
    int64_t result = 0;
    ListFilterMapOp fm; ///< Set for filterMap: the op whose regions take a Maybe apart.
};

template <typename OpT> Callback callbackOf(OpT o) {
    Callback c;
    c.callee = o.getCalleeAttr();
    if (c.callee) c.env.append(o.getCaptures().begin(), o.getCaptures().end());
    else c.env.push_back(o.getCallback());
    c.in.append(o.getInKinds().begin(), o.getInKinds().end());
    c.result = o.getResultKind();
    return c;
}

struct EcoListFusionPass : public PassWrapper<EcoListFusionPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoListFusionPass)
    StringRef getArgument() const override { return "eco-list-fusion"; }
    StringRef getDescription() const override { return "Join a list's maker with its only consumer"; }
    void getDependentDialects(DialectRegistry &r) const override {
        r.insert<arith::ArithDialect, scf::SCFDialect, func::FuncDialect>();
    }

    ModuleOp mod;
    llvm::StringMap<func::FuncOp> fns;
    llvm::StringMap<Operation *> wrappers;    ///< A function that is one template op, and the op.
    llvm::StringMap<func::FuncOp> shortLists; ///< A function that only builds a short list.
    unsigned serial = 0, joined = 0;
    const bool report;
    explicit EcoListFusionPass(bool report) : report(report) {}
    EcoListFusionPass(const EcoListFusionPass &other) : PassWrapper(other), report(other.report) {}

    // ---- Building blocks ----

    static Type V(OpBuilder &b) { return ValueType::get(b.getContext()); }
    static Value nil(OpBuilder &b, Location l) { return eco::ConstantOp::create(b, l, V(b), eco::ConstantKind::Empty); }
    static Value boolean(OpBuilder &b, Location l, bool v) {
        return eco::ConstantOp::create(b, l, V(b), v ? eco::ConstantKind::True : eco::ConstantKind::False);
    }
    static Value cons(OpBuilder &b, Location l, Value head, Value tail) {
        auto c = ListConstructOp::create(b, l, V(b), head, tail);
        c.setHeadUnboxed(kindOf(head.getType()) != 0);
        c.setHeadKind(kindOf(head.getType()));
        return c;
    }
    static Value unbox(OpBuilder &b, Location l, Value v) { return UnboxOp::create(b, l, b.getI1Type(), v); }
    static Type typeOf(OpBuilder &b, int64_t kind) {
        return kind == 1 ? Type(b.getI64Type()) : kind == 2 ? Type(b.getF64Type()) : kind == 3 ? Type(b.getI32Type()) : V(b);
    }
    static Value choose(OpBuilder &b, Location l, Value c, llvm::function_ref<Value(OpBuilder &)> t,
                        llvm::function_ref<Value(OpBuilder &)> f) {
        return scf::IfOp::create(b, l, c, [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, l, t(b2)); },
                                 [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, l, f(b2)); }).getResult(0);
    }
    /// Calls `c` on `args`. `env` holds its captures, or its closure, as they are named at `b`.
    static Value apply(OpBuilder &b, Location l, const Callback &c, ValueRange env, ValueRange args, Type res) {
        if (c.callee) {
            SmallVector<Value> all(env.begin(), env.end());
            all.append(args.begin(), args.end());
            return eco::CallOp::create(b, l, TypeRange{res}, all, c.callee, nullptr, nullptr).getResults()[0];
        }
        SmallVector<int8_t> kinds;
        for (Value a : args) kinds.push_back(int8_t(kindOf(a.getType())));
        SmallVector<NamedAttribute> attrs{
            b.getNamedAttr("slot_kinds", b.getDenseI8ArrayAttr(kinds)),
            b.getNamedAttr("_call_kind", b.getStringAttr("segmentation_unknown")),
            b.getNamedAttr("_result_kind", b.getIntegerAttr(b.getIntegerType(8), kindOf(res)))};
        SmallVector<Value> ops{env[0]};
        ops.append(args.begin(), args.end());
        return PapExtendOp::create(b, l, TypeRange{res}, ops, attrs).getResult();
    }
    static Value region(OpBuilder &b, Region &r, Value arg) {
        IRMapping m;
        m.map(r.front().getArgument(0), arg);
        // The region may use constants of the function around it, which is not always the one that `b` is in.
        r.walk([&](Operation *o) {
            for (Value v : o->getOperands()) {
                Operation *d = v.getDefiningOp();
                if (d && !r.isAncestor(d->getParentRegion()) && !m.contains(v) && !d->getNumOperands() && isPure(d)) b.clone(*d, m);
            }
        });
        for (Operation &o : r.front().without_terminator()) b.clone(o, m);
        return m.lookupOrDefault(cast<ListUnwrapYieldOp>(r.front().getTerminator()).getValue());
    }

    /// Makes a function that takes `env` and then values of the types `args`, with the body that `body` emits. Returns
    /// its name.
    FlatSymbolRefAttr makeFn(Operation *at, ValueRange env, TypeRange args, Type res,
                             llvm::function_ref<Value(OpBuilder &, ValueRange, ValueRange)> body) {
        auto caller = at->getParentOfType<func::FuncOp>();
        std::string name = (caller.getSymName() + "$fused" + Twine(serial++)).str();
        OpBuilder b(mod.getContext());
        b.setInsertionPoint(caller);
        SmallVector<Type> in(env.getTypes().begin(), env.getTypes().end());
        in.append(args.begin(), args.end());
        auto f = func::FuncOp::create(b, at->getLoc(), name, b.getFunctionType(in, res));
        f.setPrivate();
        auto names = [&](TypeRange ts) {
            SmallVector<StringRef> v;
            for (Type t : ts) v.push_back(t.isF64() ? "f64" : t.isInteger(64) ? "i64" : t.isInteger(32) ? "i32" : "value");
            return b.getStrArrayAttr(v);
        };
        f->setAttr("eco.logical_param_types", names(in));
        f->setAttr("eco.logical_result_types", names(res));
        Block *e = f.addEntryBlock();
        OpBuilder bb = OpBuilder::atBlockBegin(e);
        ValueRange as = e->getArguments();
        Value r = body(bb, as.take_front(env.size()), as.drop_front(env.size()));
        eco::ReturnOp::create(bb, at->getLoc(), ValueRange{r});
        fns[name] = f;
        return FlatSymbolRefAttr::get(mod.getContext(), name);
    }

    // ---- What is joined ----

    static bool isTemplate(Operation *op) {
        return isa<ListMapOp, ListMap2Op, ListMap3Op, ListIndexedMapOp, ListFilterOp, ListFilterMapOp, ListFoldlOp,
                   ListFoldrOp, ListAnyOp, ListAllOp, ListLengthOp, ListReverseOp, ListConcatOp, ListAppendOp>(op);
    }
    static bool isStage(Operation *op) { return isa<ListMapOp, ListFilterOp, ListFilterMapOp, ListReverseOp>(op); }
    /// Returns the operands of `op` that are lists it walks.
    static SmallVector<OpOperand *> listsOf(Operation *op) {
        SmallVector<OpOperand *> r;
        auto add = [&](Value v) {
            for (OpOperand &o : op->getOpOperands()) if (o.get() == v && !llvm::is_contained(r, &o)) { r.push_back(&o); return; }
        };
        if (auto o = dyn_cast<ListMapOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListMap2Op>(op)) { add(o.getXs()); add(o.getYs()); }
        else if (auto o = dyn_cast<ListMap3Op>(op)) { add(o.getXs()); add(o.getYs()); add(o.getZs()); }
        else if (auto o = dyn_cast<ListIndexedMapOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListFilterOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListFilterMapOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListFoldlOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListFoldrOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListAnyOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListAllOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListLengthOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListReverseOp>(op)) add(o.getList());
        else if (auto o = dyn_cast<ListConcatOp>(op)) add(o.getLists());
        else if (auto o = dyn_cast<ListAppendOp>(op)) add(o.getLhs());
        return r;
    }
    static StringRef calleeOf(Operation *op) {
        auto c = dyn_cast<eco::CallOp>(op);
        return c && c.getCallee() ? *c.getCallee() : StringRef();
    }
    /// The template op that `op` is, or that the wrapper it calls holds.
    Operation *templateAt(Operation *op) {
        if (isTemplate(op)) return op;
        StringRef c = calleeOf(op);
        return c.empty() ? nullptr : wrappers.lookup(c);
    }

    void findMakers() {
        for (auto f : mod.getOps<func::FuncOp>()) {
            fns[f.getSymName()] = f;
            if (f.isExternal() || !f.getBody().hasOneBlock()) continue;
            Block &b = f.getBody().front();
            auto ret = dyn_cast<eco::ReturnOp>(b.getTerminator());
            if (!ret || ret->getNumOperands() != 1) continue;
            Operation *t = ret->getOperand(0).getDefiningOp();
            if (t && isTemplate(t) && t->getBlock() == &b) {
                bool ok = true;
                for (Operation &o : b.without_terminator()) ok &= &o == t || isPure(&o);
                if (ok) wrappers[f.getSymName()] = t;
                continue;
            }
            unsigned n = 0;
            bool pure = true;
            f.walk([&](Operation *o) { ++n; pure &= o == f || o == ret || isa<scf::IfOp, scf::YieldOp>(o) || isPure(o); });
            if (pure && n <= kMaxShortOps && isa<ValueType>(ret->getOperand(0).getType()) && isShort(ret->getOperand(0)))
                shortLists[f.getSymName()] = f;
        }
    }
    /// Whether `v` is a list of at most `kMaxShort` elements that is written out, in each branch that gives it.
    static bool isShort(Value v, unsigned depth = 0) {
        unsigned n = 0;
        while (auto c = v.getDefiningOp<ListConstructOp>()) {
            Type h = c.getHead().getType();
            if (!isa<ValueType>(h) && !kindOf(h)) return false; // An unboxed tuple or record.
            v = c.getTail();
            if (++n > kMaxShort || (depth || n > 1) && !c->hasOneUse()) return false;
        }
        if (auto k = v.getDefiningOp<eco::ConstantOp>()) return n > 0 && k.getKind() == eco::ConstantKind::Empty;
        auto i = v.getDefiningOp<scf::IfOp>();
        if (!i || n || depth > 3 || i.getNumResults() != 1 || !i.elseBlock()) return false;
        auto side = [&](Block *b) {
            Value y = b->getTerminator()->getOperand(0);
            auto k = y.getDefiningOp<eco::ConstantOp>();
            return (k && k.getKind() == eco::ConstantKind::Empty) || isShort(y, depth + 1);
        };
        return side(i.thenBlock()) && side(i.elseBlock());
    }

    /// Whether what is computed at `from` may be computed at `to` instead: at most once, and with the same values.
    static bool reaches(Operation *from, Operation *to) {
        Block *b = from->getBlock();
        for (Operation *o = to; o; o = o->getParentOp()) {
            if (o->getBlock() == b) return from->isBeforeInBlock(o);
            if (!isa_and_nonnull<scf::IfOp, scf::IndexSwitchOp>(o->getParentOp())) return false;
        }
        return false;
    }

    /// Puts a copy of the body of the wrapper that `op` calls in front of `before` and returns the template op in it.
    /// If `op` is a template op itself, it is moved there. The uses of `op` go to the new op.
    Operation *materialize(Operation *op, Operation *before) {
        if (isTemplate(op)) { if (op != before) op->moveBefore(before); return op; }
        func::FuncOp f = fns.lookup(calleeOf(op));
        OpBuilder b(before);
        IRMapping m;
        Block &body = f.getBody().front();
        m.map(body.getArguments(), op->getOperands());
        for (Operation &o : body.without_terminator()) b.clone(o, m);
        Value r = m.lookup(body.getTerminator()->getOperand(0));
        op->getResult(0).replaceAllUsesWith(r);
        Operation *t = r.getDefiningOp();
        op->erase();
        return t;
    }

    // ---- The consumer as a fold ----

    /// A consumer written as a fold: which end it starts from, the first accumulator, and what it does with an element.
    struct Fold {
        bool left = false;
        Value init;
        Type acc;
        SmallVector<Value> env;
        std::function<Value(OpBuilder &, ValueRange env, Value x, Value acc)> step;
    };
    /// Returns whether `op` can be written as a fold over its list, and if so writes it to `r`. `b` is at `op`.
    bool foldOf(OpBuilder &b, Operation *op, Fold &r) {
        Location l = op->getLoc();
        r.acc = V(b);
        auto use = [&](const Callback &c) { r.env = c.env; };
        if (auto o = dyn_cast<ListFoldlOp>(op)) {
            Callback c = callbackOf(o); use(c);
            r.left = true; r.init = o.getAcc(); r.acc = o.getAcc().getType();
            r.step = [=, t = r.acc](OpBuilder &b, ValueRange e, Value x, Value a) { return apply(b, l, c, e, {x, a}, t); };
        } else if (auto o = dyn_cast<ListFoldrOp>(op)) {
            Callback c = callbackOf(o); use(c);
            r.init = o.getAcc(); r.acc = o.getAcc().getType();
            r.step = [=, t = r.acc](OpBuilder &b, ValueRange e, Value x, Value a) { return apply(b, l, c, e, {x, a}, t); };
        } else if (auto o = dyn_cast<ListReverseOp>(op)) {
            r.left = true; r.init = nil(b, l);
            r.step = [=](OpBuilder &b, ValueRange, Value x, Value a) { return cons(b, l, x, a); };
        } else if (auto o = dyn_cast<ListAppendOp>(op)) {
            r.init = o.getRhs();
            r.step = [=](OpBuilder &b, ValueRange, Value x, Value a) { return cons(b, l, x, a); };
        } else if (auto o = dyn_cast<ListConcatOp>(op)) {
            r.init = nil(b, l);
            auto k = b.getI64IntegerAttr(o.getKind());
            r.step = [=](OpBuilder &b, ValueRange, Value x, Value a) -> Value { return ListAppendOp::create(b, l, V(b), x, a, k); };
        } else if (isa<ListLengthOp>(op)) {
            r.left = true; r.acc = b.getI64Type();
            r.init = arith::ConstantOp::create(b, l, b.getI64IntegerAttr(0));
            r.step = [=](OpBuilder &b, ValueRange, Value, Value a) -> Value {
                return arith::AddIOp::create(b, l, a, arith::ConstantOp::create(b, l, b.getI64IntegerAttr(1)));
            };
        } else return false;
        return true;
    }

    // ---- Stages ----

    /// Puts the stage `p` in front of what `c` does with the elements of its list operand `li`, and returns the op over
    /// the input of `p` that does both, or null if this pair is not handled. Both ops stay, to be erased.
    Operation *join(Operation *p, Operation *c, unsigned li) {
        OpBuilder b(c);
        Location l = c->getLoc();
        Value xs = listsOf(p)[0]->get();
        Callback pc;
        if (auto o = dyn_cast<ListMapOp>(p)) pc = callbackOf(o);
        else if (auto o = dyn_cast<ListFilterOp>(p)) pc = callbackOf(o);
        else if (auto o = dyn_cast<ListFilterMapOp>(p)) { pc = callbackOf(o); pc.fm = o; }
        const bool map = isa<ListMapOp>(p), rev = isa<ListReverseOp>(p), filter = isa<ListFilterOp>(p);
        const size_t np = pc.env.size();

        if (isa<ListLengthOp>(c) && (map || rev)) return ListLengthOp::create(b, l, b.getI64Type(), xs);
        if (isa<ListAnyOp, ListAllOp>(c)) {
            if (!map && !filter) return nullptr;
            const bool all = isa<ListAllOp>(c);
            Callback cc = all ? callbackOf(cast<ListAllOp>(c)) : callbackOf(cast<ListAnyOp>(c));
            SmallVector<Value> env(pc.env);
            env.append(cc.env);
            auto fn = makeFn(c, env, {typeOf(b, pc.in[0])}, V(b), [&](OpBuilder &bb, ValueRange e, ValueRange a) {
                if (map) return apply(bb, l, cc, e.drop_front(np), {apply(bb, l, pc, e.take_front(np), a, typeOf(bb, pc.result))}, V(bb));
                return choose(bb, l, unbox(bb, l, apply(bb, l, pc, e.take_front(np), a, V(bb))),
                              [&](OpBuilder &b2) { return apply(b2, l, cc, e.drop_front(np), a, V(b2)); },
                              [&](OpBuilder &b2) { return boolean(b2, l, all); });
            });
            auto k = b.getDenseI64ArrayAttr({pc.in[0]});
            auto z = b.getI64IntegerAttr(0);
            if (all) return ListAllOp::create(b, l, V(b), c->getOperand(0), xs, env, k, z, fn);
            return ListAnyOp::create(b, l, V(b), c->getOperand(0), xs, env, k, z, fn);
        }
        // After a map, an op that makes a list keeps its form, with the two callbacks as one.
        if (map && isa<ListMapOp, ListMap2Op, ListMap3Op, ListIndexedMapOp, ListFilterMapOp>(c)) {
            Callback cc = llvm::TypeSwitch<Operation *, Callback>(c)
                .Case<ListMapOp, ListMap2Op, ListMap3Op, ListIndexedMapOp, ListFilterMapOp>([](auto o) { return callbackOf(o); });
            const size_t shift = isa<ListIndexedMapOp>(c) ? 1 : 0, nl = listsOf(c).size();
            SmallVector<Value> env(pc.env);
            env.append(cc.env);
            SmallVector<int64_t> in(cc.in);
            in[li] = pc.in[0];
            SmallVector<Type> at;
            if (shift) at.push_back(b.getI64Type());
            for (int64_t k : in) at.push_back(typeOf(b, k));
            Type rt = isa<ListFilterMapOp>(c) ? V(b) : typeOf(b, cc.result);
            auto fn = makeFn(c, env, at, rt, [&](OpBuilder &bb, ValueRange e, ValueRange a) {
                SmallVector<Value> args(a.begin(), a.end());
                args[li + shift] = apply(bb, l, pc, e.take_front(np), {args[li + shift]}, typeOf(bb, pc.result));
                return apply(bb, l, cc, e.drop_front(np), args, rt);
            });
            // The operands are the closure, the lists and the captures.
            OperationState s(l, c->getName());
            s.addTypes(c->getResultTypes());
            s.addOperands(c->getOperands().take_front(1 + nl));
            s.operands[1 + li] = xs;
            s.addOperands(env);
            s.addAttributes(c->getAttrDictionary().getValue());
            for (Region &r : c->getRegions()) { IRMapping m; r.cloneInto(s.addRegion(), m); }
            Operation *n = b.create(s);
            n->setAttr("in_kinds", b.getDenseI64ArrayAttr(in));
            n->setAttr("callee", fn);
            return n;
        }
        Fold f;
        if (listsOf(c).size() != 1 || !foldOf(b, c, f)) return nullptr;
        int64_t xk = rev ? cast<ListReverseOp>(p).getKind() : pc.in[0];
        SmallVector<Value> env(pc.env);
        env.append(f.env);
        auto fn = makeFn(c, env, {typeOf(b, xk), f.acc}, f.acc, [&](OpBuilder &bb, ValueRange e, ValueRange a) -> Value {
            ValueRange pe = e.take_front(np), ce = e.drop_front(np);
            if (rev) return f.step(bb, ce, a[0], a[1]);
            Value y = apply(bb, l, pc, pe, {a[0]}, map ? typeOf(bb, pc.result) : V(bb));
            if (map) return f.step(bb, ce, y, a[1]);
            Value keep = filter ? unbox(bb, l, y) : region(bb, pc.fm.getIsJust(), y);
            return choose(bb, l, keep, [&](OpBuilder &b2) { return f.step(b2, ce, filter ? a[0] : region(b2, pc.fm.getPayload(), y), a[1]); },
                          [&](OpBuilder &) { return a[1]; });
        });
        auto k = b.getDenseI64ArrayAttr({xk});
        auto rk = b.getI64IntegerAttr(kindOf(f.acc));
        Value unused = nil(b, l); // The callee is always called directly.
        if (f.left != rev) return ListFoldlOp::create(b, l, f.acc, unused, f.init, xs, env, k, rk, fn);
        return ListFoldrOp::create(b, l, f.acc, unused, f.init, xs, env, k, rk, fn);
    }

    // ---- Short lists ----

    using Finish = llvm::function_ref<Value(OpBuilder &, ArrayRef<Value>)>;
    /// Copies the ops of `blk` to `b`, except the cells of the list `v` that the block gives, and returns what `fin`
    /// makes of its elements. If the list comes from a branch, `fin` is put in both sides.
    Value unroll(OpBuilder &b, Block &blk, Value v, IRMapping &m, Type res, Finish fin) {
        llvm::SmallPtrSet<Operation *, 8> skip{blk.getTerminator()};
        SmallVector<Value> heads;
        while (auto c = v.getDefiningOp<ListConstructOp>()) { heads.push_back(c.getHead()); skip.insert(c); v = c.getTail(); }
        auto i = v.getDefiningOp<scf::IfOp>();
        if (i) skip.insert(i);
        for (Operation &o : blk) if (!skip.count(&o)) b.clone(o, m);
        if (!i) {
            SmallVector<Value> xs;
            for (Value h : heads) xs.push_back(m.lookupOrDefault(h));
            return fin(b, xs);
        }
        auto side = [&](Block *s) {
            return [&, s](OpBuilder &b2) { IRMapping m2(m); return unroll(b2, *s, s->getTerminator()->getOperand(0), m2, res, fin); };
        };
        return choose(b, i.getLoc(), m.lookupOrDefault(i.getCondition()), side(i.thenBlock()), side(i.elseBlock()));
    }
    /// Emits what the consumer `c` gives for a list of the elements `xs`, at `b`. Null if it is not handled.
    Value consume(OpBuilder &b, Operation *c, ArrayRef<Value> xs) {
        Location l = c->getLoc();
        if (isa<ListAnyOp, ListAllOp>(c)) {
            const bool all = isa<ListAllOp>(c);
            Callback cc = all ? callbackOf(cast<ListAllOp>(c)) : callbackOf(cast<ListAnyOp>(c));
            std::function<Value(OpBuilder &, size_t)> at = [&](OpBuilder &b2, size_t i) -> Value {
                if (i == xs.size()) return boolean(b2, l, all);
                Value r = apply(b2, l, cc, cc.env, {xs[i]}, V(b2));
                if (i + 1 == xs.size()) return r;
                auto go = [&](OpBuilder &b3) { return at(b3, i + 1); };
                auto stop = [&](OpBuilder &b3) { return boolean(b3, l, !all); };
                return all ? choose(b2, l, unbox(b2, l, r), go, stop) : choose(b2, l, unbox(b2, l, r), stop, go);
            };
            return at(b, 0);
        }
        // Every op but a fold calls its callback on the first element first (SPAN_014). So the calls come before the
        // cells, which are made from the last.
        if (isa<ListMapOp, ListFilterOp, ListFilterMapOp>(c)) {
            auto m = dyn_cast<ListMapOp>(c);
            auto s = dyn_cast<ListFilterOp>(c);
            auto fm = dyn_cast<ListFilterMapOp>(c);
            const Callback cc = m ? callbackOf(m) : s ? callbackOf(s) : callbackOf(fm);
            SmallVector<Value> ys;
            for (Value x : xs) ys.push_back(apply(b, l, cc, cc.env, {x}, m ? typeOf(b, cc.result) : V(b)));
            Value list = nil(b, l);
            for (size_t i = xs.size(); i-- > 0;) {
                if (m) { list = cons(b, l, ys[i], list); continue; }
                Value keep = s ? unbox(b, l, ys[i]) : region(b, fm.getIsJust(), ys[i]);
                list = choose(b, l, keep,
                              [&](OpBuilder &b2) { return cons(b2, l, s ? xs[i] : region(b2, fm.getPayload(), ys[i]), list); },
                              [&](OpBuilder &) { return list; });
            }
            return list;
        }
        Fold f;
        if (!foldOf(b, c, f)) return Value();
        Value acc = f.init;
        for (size_t i = 0; i < xs.size(); ++i) acc = f.step(b, f.env, xs[f.left ? i : xs.size() - 1 - i], acc);
        return acc;
    }
    /// Whether each callback of the maker `p` and the consumer `c` still sees the elements in the order of SPAN_014 if the
    /// two are joined. What `c` becomes is a walk over the input of `p`, first to last unless it is a fold from the end.
    static bool keepsOrder(Operation *p, Operation *c) {
        // `reverse` has no callback. Behind it, a fold can turn round; the others would go through their list from its end.
        if (isa<ListReverseOp>(p)) return isa<ListFoldlOp, ListFoldrOp, ListReverseOp, ListLengthOp, ListAppendOp>(c);
        if (isa<ListFoldlOp, ListReverseOp, ListLengthOp, ListAnyOp, ListAllOp>(c)) return true;
        // These keep their form behind a map. The rest would have to be made from the end, or are folds from the end.
        return isa<ListMapOp>(p) && isa<ListMapOp, ListMap2Op, ListMap3Op, ListIndexedMapOp, ListFilterMapOp>(c);
    }
    static bool consumes(Operation *c) { return !isa<ListMap2Op, ListMap3Op, ListIndexedMapOp>(c); }

    // ---- The search ----

    /// Tries to join the consumer `c` with the maker of one of its lists. Returns the op that came of it, or null.
    /// `progress` tells whether anything was joined.
    Operation *tryJoin(Operation *c, bool &progress) {
        Operation *ct = templateAt(c);
        if (!ct) return nullptr;
        auto lists = listsOf(ct);
        for (unsigned li = 0; li < lists.size(); ++li) {
            Value v = lists[li]->get();
            if (ct != c) {
                auto a = dyn_cast<BlockArgument>(v);
                if (!a || !a.hasOneUse()) continue;
                v = c->getOperand(a.getArgNumber());
            }
            Operation *d = v.getDefiningOp();
            if (!d || !v.hasOneUse() || !reaches(d, c)) continue;
            Operation *pt = templateAt(d);
            if (pt && isStage(pt)) {
                if (!keepsOrder(pt, ct)) continue;
                if (isa<ListFilterMapOp>(pt) && isa<ListAnyOp, ListAllOp>(ct)) continue;
                c = materialize(c, c);
                d = materialize(d, c);
                Operation *n = join(d, c, li);
                if (!n) { c->emitError("eco-list-fusion: cannot join it with the maker of its list"); signalPassFailure(); return nullptr; }
                ++joined;
                c->getResult(0).replaceAllUsesWith(n->getResult(0));
                c->erase();
                d->erase();
                progress = true;
                return n;
            }
            func::FuncOp sf = !calleeOf(d).empty() ? shortLists.lookup(calleeOf(d)) : func::FuncOp();
            bool local = isa<ListConstructOp>(d) && isShort(v, 1);
            if ((sf || local) && consumes(ct)) {
                ++joined;
                c = materialize(c, c);
                OpBuilder b(c);
                Value r;
                if (sf) {
                    Block &body = sf.getBody().front();
                    IRMapping m;
                    m.map(body.getArguments(), d->getOperands());
                    r = unroll(b, body, body.getTerminator()->getOperand(0), m, c->getResult(0).getType(),
                               [&](OpBuilder &b2, ArrayRef<Value> xs) { return consume(b2, c, xs); });
                } else {
                    SmallVector<Value> xs;
                    for (Value w = v; auto k = w.getDefiningOp<ListConstructOp>(); w = k.getTail()) xs.push_back(k.getHead());
                    r = consume(b, c, xs);
                }
                c->getResult(0).replaceAllUsesWith(r);
                c->erase();
                while (d) { // The cells, or the call.
                    auto k = dyn_cast<ListConstructOp>(d);
                    Operation *next = k ? k.getTail().getDefiningOp<ListConstructOp>() : nullptr;
                    d->erase();
                    d = next;
                }
                progress = true;
                Operation *n = r.getDefiningOp();
                return n && templateAt(n) ? n : nullptr;
            }
        }
        return nullptr;
    }
    void runOnOperation() override {
        mod = getOperation();
        findMakers();
        SmallVector<func::FuncOp> all(mod.getOps<func::FuncOp>());
        for (func::FuncOp f : all) {
            if (f.isExternal()) continue;
            // The makers come before the consumers, so a chain is joined from its start. What a joining gives can be
            // the maker of a list or the consumer of another, so the function is searched until nothing is found.
            for (bool progress = true; progress;) {
                progress = false;
                SmallVector<Operation *> sites;
                f.walk([&](Operation *o) { if (templateAt(o)) sites.push_back(o); });
                for (Operation *o : sites) {
                    bool p = false;
                    tryJoin(o, p);
                    if (p) { progress = true; break; } // Other sites may be gone.
                }
            }
        }
        if (report)
            llvm::errs() << "[list-fusion] joined=" << joined << " wrappers=" << wrappers.size()
                         << " short-makers=" << shortLists.size() << " new-functions=" << serial << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoListFusionPass(bool report) { return std::make_unique<EcoListFusionPass>(report); }
