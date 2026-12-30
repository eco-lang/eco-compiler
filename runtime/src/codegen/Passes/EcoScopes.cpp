//===- EcoScopes.cpp - Scopes whose allocations are dead at their end -----===//
//
// Puts `eco_scope_begin` and `eco_scope_end` around calls and loop iterations of which nothing but numbers and embedded
// constants comes out. The end of such a *scope* frees everything that was allocated in it, by setting the nursery's bump
// pointer back (allocator/Scopes.hpp). `expandScopes` in EcoBackend.cpp turns the two into code.
//
// Only calls and iterations that may allocate without bound get a scope. The others are not worth its cost. A call in a
// recursive function gets its scope in a function of its own (`outline`), so that the recursion can go as deep as before.
//
// Why that is sound. What a scope allocates can be reached afterwards only from (1) its results, (2) an object that is
// older than the scope, or (3) storage outside the heap.
//
// (1) No result is a heap pointer: each is a number, or a value that is an embedded constant on every path
//     (`immediate`), or, in a loop, a value that was there before the iteration (`stable`).
// (2) Compiled code and kernels never write a pointer into a finished object; the collector has no write barrier and
//     relies on it (HEAP_005). Objects under construction are the exception (builders and spans). None is passed to a
//     function, and a loop whose body writes to one that it did not make itself is not wrapped.
// (3) Storage outside the heap that keeps a pointer over a collection has to be registered with the root set, because
//     objects move. The registrations are: the slots of top-level constants (`eco_scope_constant`, called at
//     the entry of every thunk); the cache of `eco_string_flat` (handled in the runtime); the list scratch stack and the leaf
//     stack (LIFO; functions that leave entries behind for their caller are `leaky` and not wrapped); interned
//     literals (never in the nursery); and the scheduler, ports and effect managers, which only kernels that are not
//     on the list `kernelIsPure` can reach. A function that calls such a kernel is not wrapped.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../Passes.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;
using namespace ::eco;

namespace {

/// How much something can allocate: nothing, a bounded amount, or any amount.
enum Amount { None = 0, Bounded = 1, Unbounded = 2 };

struct Fn {
    func::FuncOp op;
    SmallVector<Fn *> calls;     ///< The functions it may call by name.
    SmallVector<Fn *> refs;      ///< Those and the ones it makes closures of.
    bool kernel = false;         ///< It is not compiled here. Its body, if any, is a placeholder.
    bool impure = false;         ///< It may reach a kernel with effects.
    bool pushes = false, marks = false;
    bool leaky = false;          ///< It may leave entries on a scratch stack.
    int amount = None;
    int index = -1, low = 0, scc = -1; bool onStack = false, cyclic = false;
    SmallVector<bool> immediate; ///< For each result, whether it is an embedded constant on every path.
};

bool isScalar(Type t) { return t.isIntOrIndexOrFloat(); }
bool startsWithAny(StringRef s, ArrayRef<StringRef> ps) {
    return llvm::any_of(ps, [&](StringRef p) { return s.starts_with(p); });
}

/// Whether the kernel or runtime function `n` has no effect but to allocate, apart from what (3) above accounts for.
bool kernelIsPure(StringRef n) {
    if (n.contains("root") || n.contains("_gc")) return false;
    return startsWithAny(n, {"Elm_Kernel_String_", "Elm_Kernel_List_", "Elm_Kernel_JsArray_", "Elm_Kernel_Char_",
                             "Elm_Kernel_Json_", "Elm_Kernel_Bytes_", "Elm_Kernel_Regex_", "Elm_Kernel_Parser_",
                             "Elm_Kernel_Utils_", "Elm_Kernel_Basics_", "Elm_Kernel_Bitwise_",
                             "Eco_Kernel_SeqDictTrie_", "Eco_Kernel_FNV_", "Eco_Kernel_JsonAuto_",
                             "Eco_Kernel_Dynamic_", "Eco_Kernel_Stream_stringToUtf8", "eco_", "elm_"});
}
bool isScratch(StringRef n) { return n.contains("scratch") || n.contains("_leaves") || n.contains("_leaf_at"); }

struct EcoScopesPass : PassWrapper<EcoScopesPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoScopesPass)
    StringRef getArgument() const final { return "eco-scopes"; }
    StringRef getDescription() const final { return "Scopes whose allocations are dead at their end"; }

    ModuleOp mod;
    llvm::StringMap<Fn> fns;
    const bool report;
    explicit EcoScopesPass(bool report) : report(report) {}
    EcoScopesPass(const EcoScopesPass &other) : PassWrapper(other), report(other.report) {}
    struct { int calls = 0, outlined = 0, loops = 0, thunks = 0; } n;

    Fn *find(StringRef s) { auto it = fns.find(s); return it == fns.end() ? nullptr : &it->second; }
    static StringRef calleeName(Operation *op) {
        if (auto c = dyn_cast<eco::CallOp>(op)) return c.getCallee() ? *c.getCallee() : StringRef();
        if (auto c = dyn_cast<func::CallOp>(op)) return c.getCallee();
        return {};
    }
    Fn *calleeOf(Operation *op) { StringRef s = calleeName(op); return s.empty() ? nullptr : find(s); }

    /// Whether `op` calls a closure.
    static bool isIndirectCall(Operation *op) {
        if (auto c = dyn_cast<eco::CallOp>(op)) return !c.getCallee();
        if (!isa<eco::PapExtendOp>(op)) return false;
        auto r = op->getAttrOfType<IntegerAttr>("remaining_arity");
        return !r || r.getInt() <= int64_t(op->getNumOperands()) - 1;
    }

    /// Whether a scope around a call of `f` could free nothing. That is so for the thunk of a top-level
    /// constant, whose first call allocates what stays and forbids the release, and later ones allocate nothing. And for the
    /// kernels that allocate only a flat copy of a rope for the cache of `eco_string_flat`, which forbids it too.
    static bool freesNothing(Fn *f) {
        if (!f->kernel) return f->op.getNumArguments() == 0;
        StringRef n = f->op.getSymName();
        return n == "Elm_Kernel_String_startsWith" || n == "Elm_Kernel_String_endsWith";
    }
    /// Whether the object that `op` makes is only taken apart again in the same function, on every path. LLVM
    /// removes such an allocation.
    static bool onlyTakenApart(Operation *op) {
        if (op->getNumResults() != 1) return false;
        SmallVector<Value> work{op->getResult(0)};
        DenseSet<Value> seen;
        while (!work.empty()) {
            Value v = work.pop_back_val();
            if (!seen.insert(v).second) continue;
            for (OpOperand &u : v.getUses()) {
                Operation *o = u.getOwner();
                if (isa<scf::YieldOp, eco::YieldOp>(o) && isa<scf::IfOp, scf::IndexSwitchOp, eco::CaseOp>(o->getParentOp())) {
                    work.push_back(o->getParentOp()->getResult(u.getOperandNumber()));
                    continue;
                }
                StringRef s = o->getName().getStringRef();
                if (!s.starts_with("eco.project.") && s != "eco.from_heap" && s != "eco.get_tag") return false;
            }
        }
        return true;
    }

    /// How much `op` itself allocates, its regions apart. This only guides the choice of scopes.
    int amountOf(Operation *op) {
        StringRef s = op->getName().getStringRef();
        if (isIndirectCall(op)) {
            // A closure whose function is known, and which gets just the arguments that it lacks.
            auto r = op->getAttrOfType<IntegerAttr>("remaining_arity");
            auto t = op->getAttrOfType<FlatSymbolRefAttr>("_fast_evaluator");
            Fn *f = r && t && r.getInt() == int64_t(op->getNumOperands()) - 1 ? find(t.getValue()) : nullptr;
            if (!f) return Unbounded;
            return freesNothing(f) ? None : f->kernel ? (f->op->hasAttr("eco.gc_leaf") ? None : Unbounded) : f->amount;
        }
        if (StringRef c = calleeName(op); !c.empty()) {
            Fn *f = find(c);
            if (!f) return Unbounded;
            if (freesNothing(f)) return None;
            if (!f->kernel) return f->amount;
            if (f->op->hasAttr("eco.gc_leaf") || isScratch(c)) return c.contains("_finish") ? Unbounded : None;
            return Unbounded;
        }
        if (auto b = dyn_cast<eco::BoxOp>(op)) return b->getOperand(0).getType().isInteger(1) ? None : Bounded;
        if (startsWithAny(s, {"eco.construct.", "eco.to_heap", "eco.papCreate", "eco.papExtend", "eco.make.closure",
                              "eco.string.append", "eco.string.from_", "eco.string.rest_view", "eco.allocate"}))
            return startsWithAny(s, {"eco.construct.", "eco.to_heap"}) && onlyTakenApart(op) ? None : Bounded;
        if (startsWithAny(s, {"eco.span.alloc", "eco.span.extract", "eco.span.view", "eco.list.map", "eco.list.filter",
                              "eco.list.reverse", "eco.list.concat", "eco.list.take", "eco.list.append",
                              "eco.list.sort", "eco.string.map", "eco.string.reverse", "eco.string.filter",
                              "eco.string.flat", "eco.array."}))
            return Unbounded;
        return None;
    }
    /// How much the operations in `r` allocate.
    int amountIn(Region &r) {
        int a = None;
        for (Operation &op : r.getOps()) a = std::max(a, amountWith(&op));
        return a;
    }
    int amountWith(Operation *op) {
        int a = amountOf(op), in = None;
        for (Region &r : op->getRegions()) in = std::max(in, amountIn(r));
        if (in != None && isa<scf::WhileOp, scf::ForOp>(op)) in = Unbounded;
        return std::max(a, in);
    }

    // ---- What a value can be ----

    /// The values that may become `v`, one step back, if `v` only passes on other values. Returns whether it does.
    static bool sources(Value v, SmallVectorImpl<Value> &out) {
        auto terminators = [&](Operation *op, unsigned i) {
            for (Region &r : op->getRegions()) {
                if (r.empty()) continue;
                if (!r.hasOneBlock()) return false;
                Operation *t = r.front().getTerminator();
                if (isa<eco::CrashOp>(t)) continue;
                if (!isa<eco::YieldOp, scf::YieldOp>(t) || i >= t->getNumOperands()) return false;
                out.push_back(t->getOperand(i));
            }
            return true;
        };
        if (auto r = dyn_cast<OpResult>(v)) {
            Operation *op = r.getOwner();
            if (isa<eco::CaseOp, scf::IfOp, scf::IndexSwitchOp>(op)) return terminators(op, r.getResultNumber());
            if (auto w = dyn_cast<scf::WhileOp>(op)) {
                out.push_back(w.getConditionOp().getArgs()[r.getResultNumber()]);
                return true;
            }
            if (isa<arith::SelectOp>(op)) { out.push_back(op->getOperand(1)); out.push_back(op->getOperand(2)); return true; }
            return false;
        }
        auto a = cast<BlockArgument>(v);
        if (auto w = dyn_cast_or_null<scf::WhileOp>(a.getOwner()->getParentOp())) {
            unsigned i = a.getArgNumber();
            if (a.getOwner() == w.getBeforeBody()) {
                out.push_back(w.getInits()[i]);
                out.push_back(w.getYieldOp().getOperands()[i]);
            } else out.push_back(w.getConditionOp().getArgs()[i]);
            return true;
        }
        return false;
    }

    /// Whether `v` is a scalar or an embedded constant on every path.
    bool immediate(Value v) {
        SmallVector<Value> work{v};
        DenseSet<Value> seen;
        while (!work.empty()) {
            Value x = work.pop_back_val();
            if (!seen.insert(x).second || isScalar(x.getType())) continue;
            if (!isa<eco::ValueType>(x.getType())) return false;
            if (sources(x, work)) continue;
            Operation *d = x.getDefiningOp();
            if (!d) return false;
            if (isa<eco::ConstantOp, eco::ConstantNullConsOp, eco::ConstantSpareOp>(d)) continue;
            if (isa<eco::BoxOp>(d) && d->getOperand(0).getType().isInteger(1)) continue;
            if (Fn *c = calleeOf(d); c && !c->kernel && c->immediate[cast<OpResult>(x).getResultNumber()]) continue;
            return false;
        }
        return true;
    }

    /// Whether the object that `v` refers to is older than any iteration of the loop `w`, or `v` is immediate.
    bool stable(Value v, scf::WhileOp w) {
        SmallVector<Value> work{v};
        DenseSet<Value> seen;
        while (!work.empty()) {
            Value x = work.pop_back_val();
            if (!seen.insert(x).second || isScalar(x.getType())) continue;
            if (!isa<eco::ValueType>(x.getType())) return false;
            if (!w->isProperAncestor(x.getParentBlock()->getParentOp()) && x.getParentBlock()->getParentOp() != w) continue;
            if (sources(x, work)) continue;
            Operation *d = x.getDefiningOp();
            if (!d) return false;
            // A field of an older object is older. A list's head or tail may be made by the projection.
            if (isa<eco::CustomProjectOp, eco::RecordProjectOp, eco::Tuple2ProjectOp, eco::Tuple3ProjectOp>(d)) {
                work.push_back(d->getOperand(0));
                continue;
            }
            if (!immediate(x)) return false;
        }
        return true;
    }

    // ---- Loops ----

    /// Whether what the operations of `r` do to storage that is older than `r` is only to read it.
    bool regionIsClosed(Region &r) {
        bool ok = true;
        r.walk([&](Operation *op) {
            auto fail = [&] { ok = false; return WalkResult::interrupt(); };
            StringRef s = op->getName().getStringRef();
            for (Value v : op->getOperands())
                if (!isScalar(v.getType()) && !isa<eco::ValueType>(v.getType()) && !r.isAncestor(v.getParentRegion())) return fail();
            if (StringRef c = calleeName(op); !c.empty()) {
                Fn *f = find(c);
                if (!f || f->impure || f->leaky || isScratch(c)) return fail();
                return WalkResult::advance();
            }
            if (s.starts_with("arith.") || s.starts_with("math.")) return WalkResult::advance();
            if (isa<scf::IfOp, scf::WhileOp, scf::ForOp, scf::IndexSwitchOp, scf::YieldOp, scf::ConditionOp>(op))
                return WalkResult::advance();
            if (s.starts_with("eco.span.")) {
                if (startsWithAny(s, {"eco.span.store", "eco.span.finish", "eco.span.builder_end", "eco.span.fill",
                                      "eco.span.copy", "eco.span.write"})) {
                    // The object that is written has to be one that the region made.
                    for (Value v : op->getOperands()) {
                        if (isScalar(v.getType())) continue;
                        Operation *d = v.getDefiningOp();
                        if (!d || !isa<eco::SpanAllocOp>(d) || !r.isAncestor(d->getParentRegion())) return fail();
                    }
                }
                return WalkResult::advance();
            }
            if (startsWithAny(s, {"eco.int.", "eco.float.", "eco.char.", "eco.bool.", "eco.hash", "eco.constant",
                                  "eco.construct.", "eco.project.", "eco.make.", "eco.case", "eco.yield", "eco.call",
                                  "eco.papCreate", "eco.papExtend", "eco.box", "eco.unbox", "eco.get_tag", "eco.is_",
                                  "eco.tag_word", "eco.word_tag", "eco.untag", "eco.to_heap", "eco.from_heap",
                                  "eco.string", "eco.value.eq", "eco.type_", "eco.expect", "eco.crash",
                                  "eco.list.length", "eco.list.node_kind", "eco.list.cons_"}))
                return WalkResult::advance();
            return fail();
        });
        return ok;
    }

    bool hasAllocatingCall(Region &r) {
        bool found = false;
        r.walk([&](Operation *op) {
            if ((isIndirectCall(op) || !calleeName(op).empty()) && amountOf(op) != None) found = true;
        });
        return found;
    }

    // ---- Rewriting ----

    /// Declares a function on `i64`s. It is not `eco.gc_leaf`, although it never collects. Room in the nursery that one
    /// capacity check has found for several allocations is good only up to a call that may collect. That must hold for
    /// these: a check that is made inside a scope says nothing about the nursery after it.
    void declare(StringRef name, unsigned in, unsigned out) {
        OpBuilder b(mod.getContext());
        b.setInsertionPointToEnd(mod.getBody());
        const SmallVector<Type> ins(in, b.getI64Type()), outs(out, b.getI64Type());
        auto f = func::FuncOp::create(b, mod.getLoc(), name, b.getFunctionType(ins, outs));
        f.setPrivate();
        f->setAttr("is_kernel", b.getBoolAttr(true));
        f->setAttr("eco.logical_param_types", b.getStrArrayAttr(SmallVector<StringRef>(in, "i64")));
        f->setAttr("eco.logical_result_types", b.getStrArrayAttr(SmallVector<StringRef>(out, "i64")));
    }
    Operation *call(OpBuilder &b, Location loc, StringRef name, TypeRange out, ValueRange in) {
        return eco::CallOp::create(b, loc, out, in, FlatSymbolRefAttr::get(b.getContext(), name), nullptr, nullptr);
    }
    /// Moves the call `op`, which is in a recursive function, into a function of its own, `<caller>$scope<n>`, and
    /// returns it. The five words that a scope keeps would make every frame of the recursion larger, and so the depth
    /// that it can reach smaller. `expandScopes` keeps LLVM from inlining the function.
    Operation *outline(Operation *op, unsigned serial) {
        auto caller = op->getParentOfType<func::FuncOp>();
        OpBuilder b(mod.getContext());
        b.setInsertionPoint(caller);
        const std::string name = (caller.getSymName() + "$scope" + Twine(serial)).str();
        auto f = func::FuncOp::create(b, op->getLoc(), name, b.getFunctionType(op->getOperandTypes(), op->getResultTypes()));
        f.setPrivate();
        auto names = [&](TypeRange ts) {
            SmallVector<StringRef> v;
            for (Type t : ts) v.push_back(t.isF64() ? "f64" : t.isInteger(64) ? "i64" : t.isInteger(32) ? "i32" : "value");
            return b.getStrArrayAttr(v);
        };
        f->setAttr("eco.logical_param_types", names(op->getOperandTypes()));
        f->setAttr("eco.logical_result_types", names(op->getResultTypes()));
        OpBuilder in = OpBuilder::atBlockBegin(f.addEntryBlock());
        Operation *inner = in.clone(*op);
        inner->setOperands(f.getBody().front().getArguments());
        eco::ReturnOp::create(in, op->getLoc(), inner->getResults());
        OpBuilder at(op);
        op->replaceAllUsesWith(call(at, op->getLoc(), name, op->getResultTypes(), op->getOperands()));
        op->erase();
        return inner;
    }
    Value begin(OpBuilder &b, Location loc) { return call(b, loc, "eco_scope_begin", b.getI64Type(), {})->getResult(0); }
    void end(OpBuilder &b, Location loc, Value scope) { call(b, loc, "eco_scope_end", {}, scope); }

    void tarjan(Fn *root, int &counter, int &sccs) {
        SmallVector<std::pair<Fn *, unsigned>> stack;
        SmallVector<Fn *> open;
        auto enter = [&](Fn *f) { f->index = f->low = counter++; f->onStack = true; open.push_back(f); stack.push_back({f, 0}); };
        enter(root);
        while (!stack.empty()) {
            Fn *f = stack.back().first;
            if (stack.back().second < f->refs.size()) {
                Fn *g = f->refs[stack.back().second++];
                if (g->index < 0) enter(g);
                else if (g->onStack) f->low = std::min(f->low, g->index);
                if (g == f) f->cyclic = true;
                continue;
            }
            stack.pop_back();
            if (!stack.empty()) stack.back().first->low = std::min(stack.back().first->low, f->low);
            if (f->low != f->index) continue;
            const bool many = open.back() != f;
            for (Fn *g = nullptr; g != f;) {
                g = open.pop_back_val();
                g->onStack = false;
                g->scc = sccs;
                g->cyclic |= many;
            }
            ++sccs;
        }
    }

    void runOnOperation() override {
        mod = getOperation();
        SmallVector<Fn *> order, bodies;
        for (auto f : mod.getOps<func::FuncOp>()) {
            Fn &fn = fns[f.getSymName()];
            fn.op = f;
            fn.kernel = f.isDeclaration() || f->hasAttr("is_kernel");
            fn.immediate.assign(f.getNumResults(), true);
            order.push_back(&fn);
        }
        for (Fn *f : order) {
            StringRef name = f->op.getSymName();
            if (f->kernel) { f->impure = !kernelIsPure(name); continue; }
            bodies.push_back(f);
            if (name == "main" || name.starts_with("__eco_init")) f->impure = true;
            f->op.walk([&](Operation *op) {
                if (isa<eco::StoreGlobalOp>(op)) f->impure = true;
                StringRef c = calleeName(op);
                if (c.contains("scratch_mark")) f->marks = true;
                if (c.contains("scratch_push")) f->pushes = true;
                for (NamedAttribute a : op->getAttrs())
                    a.getValue().walk([&](FlatSymbolRefAttr s) {
                        Fn *g = find(s.getValue());
                        if (!g) return;
                        f->refs.push_back(g);
                        if (!isa<eco::PapCreateOp, eco::PapCreateGroupOp>(op)) f->calls.push_back(g);
                    });
            });
            f->leaky = f->pushes && !f->marks;
        }
        // The three properties that grow, and the one that shrinks.
        for (bool changed = true; changed;) {
            changed = false;
            for (Fn *f : bodies) {
                for (Fn *g : f->calls) {
                    if (g->impure && !f->impure) f->impure = changed = true;
                    if (g->leaky && !f->marks && !f->leaky) f->leaky = changed = true;
                }
            }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (Fn *f : bodies)
                f->op.walk([&](Operation *op) {
                    if (!isa<eco::ReturnOp, func::ReturnOp>(op)) return;
                    for (auto [i, v] : llvm::enumerate(op->getOperands()))
                        if (f->immediate[i] && !immediate(v)) { f->immediate[i] = false; changed = true; }
                });
        }
        int counter = 0, sccs = 0;
        for (Fn *f : bodies) if (f->index < 0) tarjan(f, counter, sccs);
        for (bool changed = true; changed;) {
            changed = false;
            for (Fn *f : bodies) {
                int a = amountIn(f->op.getBody());
                if (a != None && f->cyclic) a = Unbounded;
                if (a > f->amount) { f->amount = a; changed = true; }
            }
        }

        // The choice is made for the whole program before anything is changed.
        struct Loop { scf::WhileOp op; bool before, after; };
        SmallVector<Loop> wrapLoops;
        SmallVector<Operation *> wrapCalls;
        DenseSet<Region *> wrapped;
        for (Fn *f : bodies) {
            f->op.walk<WalkOrder::PreOrder>([&](Operation *op) {
                if (auto w = dyn_cast<scf::WhileOp>(op)) {
                    const bool b = hasAllocatingCall(w.getBefore()), a = hasAllocatingCall(w.getAfter());
                    if (!a && !b) return;
                    if (std::max(amountIn(w.getBefore()), amountIn(w.getAfter())) != Unbounded) return;
                    auto stays = [&](Value v) { return stable(v, w); };
                    if (!llvm::all_of(w.getConditionOp().getArgs(), stays) || !llvm::all_of(w.getYieldOp().getOperands(), stays)) return;
                    if ((b && !regionIsClosed(w.getBefore())) || (a && !regionIsClosed(w.getAfter()))) return;
                    wrapLoops.push_back({w, b, a});
                    if (b) wrapped.insert(&w.getBefore());
                    if (a) wrapped.insert(&w.getAfter());
                    return;
                }
                Fn *g = isa<eco::CallOp, func::CallOp>(op) ? calleeOf(op) : nullptr;
                if (!g || g->kernel || op->getNumResults() == 0 || g->amount != Unbounded || freesNothing(g)) return;
                for (auto [i, r] : llvm::enumerate(op->getResults()))
                    if (!isScalar(r.getType()) && !(isa<eco::ValueType>(r.getType()) && g->immediate[i])) return;
                if (g->impure || g->leaky || g->scc == f->scc) return;
                // The scope of an iteration does for the calls that are not in a loop inside it.
                Region *r = op->getParentRegion();
                while (r && !isa<scf::WhileOp, scf::ForOp, func::FuncOp>(r->getParentOp())) r = r->getParentRegion();
                if (r && wrapped.count(r)) return;
                wrapCalls.push_back(op);
            });
        }
        for (Fn *f : bodies) {
            if (f->op.getNumArguments() != 0 || f->op.getNumResults() != 1 || f->op.getSymName() == "main" ||
                f->op.getSymName().starts_with("__eco_init") || isScalar(f->op.getResultTypes()[0]) || f->immediate[0]) continue;
            OpBuilder b(f->op.getContext());
            b.setInsertionPointToStart(&f->op.getBody().front());
            call(b, f->op.getLoc(), "eco_scope_constant", {}, {});
            ++n.thunks;
        }
        for (Operation *op : wrapCalls) {
            if (auto c = dyn_cast<eco::CallOp>(op); c && c.getMusttail()) c.removeMusttailAttr();
            if (find(op->getParentOfType<func::FuncOp>().getSymName())->cyclic) op = outline(op, n.outlined++);
            OpBuilder b(op);
            Value t = begin(b, op->getLoc());
            b.setInsertionPointAfter(op);
            end(b, op->getLoc(), t);
            ++n.calls;
        }
        for (Loop &l : wrapLoops) {
            ++n.loops;
            for (auto [on, r] : {std::pair<bool, Region *>{l.before, &l.op.getBefore()}, {l.after, &l.op.getAfter()}}) {
                if (!on) continue;
                OpBuilder b(l.op.getContext());
                b.setInsertionPointToStart(&r->front());
                Value t = begin(b, l.op.getLoc());
                b.setInsertionPoint(r->front().getTerminator());
                end(b, l.op.getLoc(), t);
            }
        }
        declare("eco_scope_begin", 0, 1);
        declare("eco_scope_end", 1, 0);
        declare("eco_scope_constant", 0, 0);
        if (report)
            llvm::errs() << "[scopes] calls=" << n.calls << " outlined=" << n.outlined << " loops=" << n.loops << " constants=" << n.thunks << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoScopesPass(bool report) { return std::make_unique<EcoScopesPass>(report); }
