//===- EcoOwnerTokens.cpp - Updates in place of arrays and dictionaries ---===//
//
// `Array.set`, `Array.push` and `Dict.insert` copy the nodes on the path to what they change. The functions of
// allocator/OwnerTokens.cpp write in place instead when the array or dictionary has a *token*, which says that it is
// referred to only once. They give one to each result. This pass calls them in the place of elm/core's, and takes the
// token away (`eco_token_share`) wherever a second reference may arise. Nothing has to be done when a reference ends.
//
// It works on the whole program, after the list templates have turned folds into ops that name their function.
//
// *Tracked* values are those that may be the result of an update: the results themselves, and what they reach through
// block arguments, region results, calls of known functions and their returns. A value that is read out of a heap object
// is not tracked, and need not be, because what is stored in one loses its token first.
//
// Tracked values that are moved into one another (a loop's argument, its initial value and its yields, for example) form
// a *class*. A class is owned if one of its values is consumed (updated, returned, or passed to an owned parameter) or is
// made by a call. Otherwise it is borrowed: it holds only parameters, whose caller keeps the reference.
//
// Of the uses of an owned value, a consuming one that is not the last on its path needs the value shared first. So does
// a use of any tracked value that stores it, or that reads a pointer out of it.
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
#include "llvm/ADT/EquivalenceClasses.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;
using namespace ::eco;

namespace {

/// Returns whether `name` is a specialization of the function `base`: `base` followed by `_$_` and digits.
bool isSpec(StringRef name, StringRef base) {
    if (!name.consume_front(base) || !name.consume_front("_$_") || name.empty()) return false;
    return llvm::all_of(name, [](char c) { return c >= '0' && c <= '9'; });
}

/// What a use does with the reference it is given.
enum class Use { Borrow, Consume, Escape, Interior };

/// Returns whether nothing is known of the body of `f`. A kernel function has a body in this IR, but a dummy.
bool isOpaque(func::FuncOp f) { return f.isDeclaration() || f->hasAttr("is_kernel"); }

/// Returns whether `op` returns the value of a constant, which is computed once and then handed to every caller. The
/// memo keeps a reference, in the heap, so the return is an escape and no caller owns the result.
bool returnsMemo(Operation *op) {
    return isa<eco::ReturnOp, func::ReturnOp>(op) && op->getParentOfType<func::FuncOp>()->hasAttr("eco.caf_memo");
}

struct Fn {
    func::FuncOp op;
    SmallVector<bool> trackedParam, ownedParam;
    SmallVector<bool> trackedResult;
    bool update = false;    ///< `Array.set`, `Array.push` or `Dict.insert`, whose calls are replaced.
    bool dict = false;      ///< It is `Dict.insert`.
    bool foldOwned = false; ///< It is the function of a list fold with a tracked accumulator, its last parameter.
    bool reader = false;    ///< A function of elm/core that only reads its array arguments.
};

struct EcoOwnerTokensPass : PassWrapper<EcoOwnerTokensPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoOwnerTokensPass)
    StringRef getArgument() const final { return "eco-owner-tokens"; }
    StringRef getDescription() const final { return "Updates in place of arrays and dictionaries"; }

    const bool report;
    explicit EcoOwnerTokensPass(bool report) : report(report) {}
    EcoOwnerTokensPass(const EcoOwnerTokensPass &other) : PassWrapper(other), report(other.report) {}

    llvm::StringMap<Fn> fns;
    DenseSet<Value> tracked;
    bool changed = false;
    struct { int updates = 0, shares = 0, wrappers = 0, owned = 0, borrowed = 0; } n;

    static bool isVal(Value v) { return isa<ValueType>(v.getType()); }
    void track(Value v) { if (isVal(v) && tracked.insert(v).second) changed = true; }

    static bool isFold(Operation *op) { return isa<eco::ListFoldlOp, eco::ListFoldrOp>(op); }
    static constexpr StringLiteral kFast = "_fast_evaluator";

    /// The function that `op` calls, if it is known. Besides plain calls these are saturated applications of a closure
    /// with one known target, and the list folds, which call theirs once for each element.
    Fn *calleeOf(Operation *op) {
        StringRef name;
        if (isFold(op)) {
            auto s = op->getAttrOfType<FlatSymbolRefAttr>("callee");
            if (!s || !isVal(op->getResult(0))) return nullptr;
            name = s.getValue();
        } else if (auto p = dyn_cast<eco::PapExtendOp>(op)) {
            auto s = op->getAttrOfType<FlatSymbolRefAttr>(kFast);
            auto abi = op->getAttrOfType<ArrayAttr>("_capture_abi");
            if (!s || !abi || !p.getRemainingArity() || *p.getRemainingArity() != p.getNewargs().size()) return nullptr;
            auto it = fns.find(s.getValue());
            if (it == fns.end() || it->second.trackedParam.size() != abi.size() + p.getNewargs().size()) return nullptr;
            if (it->second.update && !abi.empty()) return nullptr;
            return &it->second;
        } else if (auto c = dyn_cast<eco::CallOp>(op)) { if (!c.getCallee()) return nullptr; name = *c.getCallee(); }
        else if (auto c = dyn_cast<func::CallOp>(op)) name = c.getCallee();
        else return nullptr;
        auto it = fns.find(name);
        return it == fns.end() ? nullptr : &it->second;
    }
    /// Returns whether parameter `i` of `c` is the array that a reader of elm/core reads: its last parameter. It is not
    /// tracked in the reader's body, which is free to read the array's interior.
    static bool readsOnly(Fn *c, unsigned i) { return c->reader && i + 1 == c->trackedParam.size(); }
    /// The parameter of `c`, the callee of `op`, that operand `i` is passed to, or -1.
    static int paramOf(Operation *op, Fn *c, unsigned i) {
        const int n = c->trackedParam.size();
        if (isFold(op)) return i == 1 ? n - 1 : -1;
        if (isa<eco::PapExtendOp>(op)) return i == 0 ? -1 : n - int(op->getNumOperands() - 1) + int(i) - 1;
        return i;
    }
    /// Whether `op` runs one of its regions once, and gives what that region yields.
    static bool isOnce(Operation *op) { return isa<eco::CaseOp, scf::IfOp, scf::IndexSwitchOp>(op); }
    /// Whether `moves` knows where the operands of the terminator `t` go. Those of any other terminator escape.
    static bool isKnownMove(Operation *t) {
        return isMoveTerminator(t) && (isOnce(t->getParentOp()) || isa<scf::WhileOp, scf::ForOp>(t->getParentOp()));
    }

    /// Calls `f(from, to)` for each value that `op` moves into another.
    template <typename F> void moves(Operation *op, F &&f) {
        if (isOnce(op)) {
            for (Region &r : op->getRegions()) {
                if (r.empty()) continue;
                Operation *t = r.back().getTerminator();
                if (!isa<eco::YieldOp, scf::YieldOp>(t)) continue;
                for (auto [a, b] : llvm::zip(t->getOperands(), op->getResults())) f(a, b);
            }
        } else if (auto w = dyn_cast<scf::WhileOp>(op)) {
            for (auto [a, b] : llvm::zip(w.getInits(), w.getBeforeArguments())) f(a, b);
            for (auto [a, b] : llvm::zip(w.getConditionOp().getArgs(), w.getAfterArguments())) f(a, b);
            for (auto [a, b] : llvm::zip(w.getConditionOp().getArgs(), w.getResults())) f(a, b);
            for (auto [a, b] : llvm::zip(w.getYieldOp().getOperands(), w.getBeforeArguments())) f(a, b);
        } else if (auto l = dyn_cast<scf::ForOp>(op)) {
            for (auto [a, b] : llvm::zip(l.getInitArgs(), l.getRegionIterArgs())) f(a, b);
            for (auto [a, b] : llvm::zip(l.getBody()->getTerminator()->getOperands(), l.getRegionIterArgs())) f(a, b);
            for (auto [a, b] : llvm::zip(l.getBody()->getTerminator()->getOperands(), l.getResults())) f(a, b);
        }
    }
    static bool isMoveTerminator(Operation *op) { return isa<eco::YieldOp, scf::YieldOp, scf::ConditionOp>(op); }

    void propagate(Fn &fn) {
        Block &entry = fn.op.getBody().front();
        for (auto [i, a] : llvm::enumerate(entry.getArguments())) if (fn.trackedParam[i]) track(a);
        fn.op.walk([&](Operation *op) {
            moves(op, [&](Value a, Value b) { if (tracked.count(a)) track(b); });
            if (Fn *c = calleeOf(op)) {
                if (c->update) { track(op->getResult(0)); return; }
                auto param = [&](int i) { if (!c->trackedParam[i]) { c->trackedParam[i] = true; changed = true; } };
                if (isFold(op) && !isOpaque(c->op) &&
                    (tracked.count(op->getOperand(1)) || c->trackedResult[0] || c->trackedParam.back())) {
                    // The accumulator goes round: into the function, out of it, and out of the fold.
                    param(c->trackedParam.size() - 1);
                    c->foldOwned = true;
                    track(op->getResult(0));
                    return;
                }
                if (!isOpaque(c->op))
                    for (auto [j, a] : llvm::enumerate(op->getOperands()))
                        if (const int i = paramOf(op, c, j); i >= 0 && tracked.count(a) && !readsOnly(c, i)) param(i);
                for (auto [i, r] : llvm::enumerate(op->getResults())) if (c->trackedResult[i]) track(r);
            } else if (isa<eco::ReturnOp, func::ReturnOp>(op) && !returnsMemo(op)) {
                for (auto [i, a] : llvm::enumerate(op->getOperands()))
                    if (tracked.count(a) && !fn.trackedResult[i]) { fn.trackedResult[i] = true; changed = true; }
            }
        });
    }

    Use classify(OpOperand &u) {
        Operation *op = u.getOwner();
        if (returnsMemo(op)) return Use::Escape;
        if (isMoveTerminator(op) && !isKnownMove(op)) return Use::Escape;
        if (isMoveTerminator(op) || isa<scf::WhileOp, scf::ForOp, eco::ReturnOp, func::ReturnOp>(op)) return Use::Consume;
        if (Fn *c = calleeOf(op)) {
            const int i = paramOf(op, c, u.getOperandNumber());
            if (i < 0) return Use::Escape;
            if (c->update) return i + 1 == int(c->trackedParam.size()) ? Use::Consume : Use::Escape;
            if (isOpaque(c->op)) return Use::Escape;
            if (readsOnly(c, i)) return Use::Borrow;
            return c->ownedParam[i] ? Use::Consume : Use::Borrow;
        }
        if (isa<eco::GetTagOp, eco::IsWordOp, eco::CaseOp>(op)) return Use::Borrow;
        if (isa<eco::CustomProjectOp>(op)) return isVal(op->getResult(0)) ? Use::Interior : Use::Borrow;
        return Use::Escape;
    }

    /// The classes of the function's tracked values, and which are owned.
    struct Classes {
        llvm::EquivalenceClasses<void *> ec;
        DenseSet<void *> owned;     // Leaders.
        bool isOwned(Value v) { return owned.count(ec.getLeaderValue(v.getAsOpaquePointer())); }
    };
    void classes(Fn &fn, Classes &cs) {
        auto key = [](Value v) { return v.getAsOpaquePointer(); };
        SmallVector<Value> vals;
        auto add = [&](Value v) { if (tracked.count(v)) { cs.ec.insert(key(v)); vals.push_back(v); } };
        Block &entry = fn.op.getBody().front();
        for (Value a : entry.getArguments()) add(a);
        fn.op.walk([&](Operation *op) {
            for (Value r : op->getResults()) add(r);
            for (Region &r : op->getRegions()) for (Block &b : r) if (&b != &entry) for (Value a : b.getArguments()) add(a);
        });
        fn.op.walk([&](Operation *op) {
            moves(op, [&](Value a, Value b) {
                if (tracked.count(a) && tracked.count(b)) cs.ec.unionSets(key(a), key(b));
                // What is not tracked is an ordinary heap value. A class it is moved into may be owned or borrowed.
            });
        });
        auto own = [&](Value v) { cs.owned.insert(cs.ec.getLeaderValue(key(v))); };
        for (Value v : vals) {
            if (auto r = dyn_cast<OpResult>(v)) { if (calleeOf(r.getOwner())) own(v); }
            for (OpOperand &u : v.getUses()) {
                Operation *op = u.getOwner();
                if (isMoveTerminator(op) || isa<scf::WhileOp, scf::ForOp>(op)) continue;
                if (classify(u) == Use::Consume) own(v);
            }
        }
        for (auto [i, a] : llvm::enumerate(entry.getArguments())) if (tracked.count(a) && fn.ownedParam[i]) own(a);
    }

    // ---- Rewriting ----

    ModuleOp mod;
    void ensureDecl(StringRef name, FunctionType ft, bool leaf) {
        if (fns.count(name) || declared.count(name)) return;
        OpBuilder b(mod.getContext());
        b.setInsertionPointToEnd(mod.getBody());
        auto f = func::FuncOp::create(b, mod.getLoc(), name, ft);
        f.setPrivate();
        auto names = [&](TypeRange ts) {
            SmallVector<StringRef> v;
            for (Type t : ts) v.push_back(isa<ValueType>(t) ? "value" : t.isF64() ? "f64" : t.isInteger(64) ? "i64" : "i32");
            return b.getStrArrayAttr(v);
        };
        f->setAttr("is_kernel", b.getBoolAttr(true));
        f->setAttr("eco.logical_param_types", names(ft.getInputs()));
        f->setAttr("eco.logical_result_types", names(ft.getResults()));
        if (leaf) f->setAttr("eco.gc_leaf", b.getUnitAttr());
        declared.insert(name);
    }
    llvm::StringSet<> declared;
    Operation *call(OpBuilder &b, Location loc, StringRef name, TypeRange res, ValueRange args, bool leaf) {
        ensureDecl(name, b.getFunctionType(args.getTypes(), res), leaf);
        return eco::CallOp::create(b, loc, res, args, FlatSymbolRefAttr::get(b.getContext(), name), nullptr, nullptr);
    }
    void share(OpBuilder &b, Location loc, Value v) {
        ++n.shares;
        call(b, loc, "eco_token_share", {}, v, true);
    }

    /// Handles the uses by `op` of the owned value `v`. `last` says that nothing uses `v` after `op`.
    void useOwned(Operation *op, Value v, bool last) {
        unsigned consumed = 0;
        bool escapes = false, borrowed = false, interior = false;
        for (OpOperand &u : op->getOpOperands()) {
            if (u.get() != v) continue;
            switch (classify(u)) {
            case Use::Consume: ++consumed; break;
            case Use::Escape: escapes = true; break;
            case Use::Interior: interior = true; break;
            case Use::Borrow: borrowed = true; break;
            }
        }
        const bool keep = !last || escapes || borrowed || interior;     // `v` is still needed when it is consumed.
        if (escapes || interior || consumed > (keep ? 0 : 1)) {
            OpBuilder b(op);
            share(b, op->getLoc(), v);
        }
    }

    /// Handles the uses of the owned value `v` in `block`.
    void settle(Block *block, Value v) {
        SmallVector<Operation *> tops;
        {
            DenseSet<Operation *> seen;
            for (Operation *user : v.getUsers())
                if (Operation *t = block->findAncestorOpInBlock(*user)) if (seen.insert(t).second) tops.push_back(t);
            llvm::sort(tops, [](Operation *a, Operation *b) { return a->isBeforeInBlock(b); });
        }
        for (auto [i, op] : llvm::enumerate(tops)) {
            const bool last = i + 1 == tops.size();
            bool nested = false, direct = false;
            for (OpOperand &u : v.getUses()) {
                if (u.getOwner() == op) direct = true;
                else if (op->isProperAncestor(u.getOwner())) nested = true;
            }
            if (direct) useOwned(op, v, last && !nested);
            if (nested) {
                if (last && isOnce(op)) {
                    for (Region &r : op->getRegions()) if (!r.empty()) settle(&r.front(), v);
                } else {
                    // Uses that more may follow.
                    SmallVector<Operation *> users;
                    DenseSet<Operation *> seen;
                    for (Operation *user : v.getUsers()) if (op->isProperAncestor(user) && seen.insert(user).second) users.push_back(user);
                    for (Operation *user : users) useOwned(user, v, false);
                }
            }
        }
    }

    void rewrite(Fn &fn) {
        Classes cs;
        classes(fn, cs);
        SmallVector<Value> vals;
        Block &entry = fn.op.getBody().front();
        for (Value a : entry.getArguments()) if (tracked.count(a)) vals.push_back(a);
        fn.op.walk<WalkOrder::PreOrder>([&](Operation *op) {
            for (Value r : op->getResults()) if (tracked.count(r)) vals.push_back(r);
            for (Region &r : op->getRegions()) for (Block &b : r) if (&b != &entry)
                for (Value a : b.getArguments()) if (tracked.count(a)) vals.push_back(a);
        });
        for (Value v : vals) {
            if (cs.isOwned(v)) {
                ++n.owned;
                settle(v.getParentBlock(), v);
            } else {
                ++n.borrowed;
                SmallVector<Operation *> users;
                DenseSet<Operation *> seen;
                for (Operation *u : v.getUsers()) if (seen.insert(u).second) users.push_back(u);
                for (Operation *op : users) {
                    const bool lost = llvm::any_of(op->getOpOperands(), [&](OpOperand &u) {
                        return u.get() == v && llvm::is_contained({Use::Escape, Use::Interior}, classify(u));
                    });
                    if (!lost) continue;
                    OpBuilder b(op);
                    share(b, op->getLoc(), v);
                }
            }
        }
        // An untracked value that is moved into a tracked class needs nothing: it has no token.
    }

    void replaceUpdates(Fn &fn) {
        SmallVector<Operation *> calls;
        fn.op.walk([&](Operation *op) { if (Fn *c = calleeOf(op)) if (c->update) calls.push_back(op); });
        for (Operation *op : calls) {
            Fn *c0 = calleeOf(op);
            const bool set = c0->trackedParam.size() == 3, dict = c0->dict;
            auto kind = [&](unsigned i) {
                Type t = c0->op.getArgumentTypes()[i];
                return std::string(isa<ValueType>(t) ? "v" : t.isF64() ? "f" : t.isInteger(64) ? "i" : "c");
            };
            std::string name = dict ? "eco_token_dict_insert_" + kind(0) + kind(1)
                                          : (set ? "eco_token_array_set_" : "eco_token_array_push_") + kind(set ? 1 : 0);
            ++n.updates;
            OpBuilder b(op);
            if (!isa<eco::CallOp, func::CallOp>(op)) {
                ensureDecl(name, c0->op.getFunctionType(), false);
                op->setAttr(isFold(op) ? StringRef("callee") : StringRef(kFast), FlatSymbolRefAttr::get(b.getContext(), name));
                continue;
            }
            Operation *c = call(b, op->getLoc(), name, op->getResultTypes(), op->getOperands(), false);
            op->replaceAllUsesWith(c);
            op->erase();
        }
    }

    /// Makes the results of the functions that closures may call shared: a closure's caller may do anything with them.
    void wrapReferenced() {
        MLIRContext *ctx = mod.getContext();
        llvm::StringMap<std::string> wrapper;
        SmallVector<Operation *> ops;
        mod.walk([&](Operation *op) { if (!isa<eco::CallOp, func::CallOp, func::FuncOp>(op)) ops.push_back(op); });
        for (Operation *op : ops) {
            Fn *direct = calleeOf(op);
            for (NamedAttribute a : llvm::to_vector(op->getAttrs())) {
                if (direct && a.getName() == (isFold(op) ? StringRef("callee") : StringRef(kFast))) continue;
                auto s = dyn_cast<FlatSymbolRefAttr>(a.getValue());
                if (!s) continue;
                auto it = fns.find(s.getValue());
                if (it == fns.end() || isOpaque(it->second.op)) continue;
                Fn &f = it->second;
                if (!llvm::is_contained(f.trackedResult, true)) continue;
                std::string &w = wrapper[s.getValue()];
                if (w.empty()) {
                    w = (s.getValue() + "$shared").str();
                    ++n.wrappers;
                    OpBuilder b(ctx);
                    b.setInsertionPointAfter(f.op);
                    auto g = func::FuncOp::create(b, f.op.getLoc(), w, f.op.getFunctionType());
                    for (NamedAttribute fa : f.op->getAttrs())
                        if (fa.getName() != f.op.getSymNameAttrName()) g->setAttr(fa.getName(), fa.getValue());
                    Block *e = g.addEntryBlock();
                    b.setInsertionPointToEnd(e);
                    auto c = eco::CallOp::create(b, f.op.getLoc(), f.op.getResultTypes(), e->getArguments(), s, nullptr, nullptr);
                    for (auto [i, r] : llvm::enumerate(c.getResults()))
                        if (f.trackedResult[i]) share(b, f.op.getLoc(), r);
                    eco::ReturnOp::create(b, f.op.getLoc(), c.getResults());
                }
                op->setAttr(a.getName(), FlatSymbolRefAttr::get(ctx, w));
            }
        }
    }

    // ---- Tidying, so that a value is not moved twice where one of the moves is of no use ----

    /// Replaces the projections out of the unboxed tuples of `eco.make.tuple*` by the values put in.
    void forwardTuples() {
        SmallVector<Operation *> dead;
        mod.walk([&](Operation *op) {
            if (!isa<eco::Tuple2ProjectOp, eco::Tuple3ProjectOp>(op)) return;
            Operation *m = op->getOperand(0).getDefiningOp();
            if (!m || !isa<eco::Tuple2MakeOp, eco::Tuple3MakeOp>(m)) return;
            const unsigned f = isa<eco::Tuple2ProjectOp>(op) ? cast<eco::Tuple2ProjectOp>(op).getField()
                                                             : cast<eco::Tuple3ProjectOp>(op).getField();
            if (m->getOperand(f).getType() != op->getResult(0).getType()) return;
            op->getResult(0).replaceAllUsesWith(m->getOperand(f));
            dead.push_back(op);
        });
        for (Operation *op : dead) op->erase();
        dead.clear();
        mod.walk([&](Operation *op) { if (isa<eco::Tuple2MakeOp, eco::Tuple3MakeOp>(op) && op->use_empty()) dead.push_back(op); });
        for (Operation *op : dead) op->erase();
    }

    static bool isTrue(Value v) {
        auto c = v.getDefiningOp<arith::ConstantOp>();
        if (!c) return false;
        auto a = dyn_cast<IntegerAttr>(c.getValue());
        return a && a.getType().isInteger(1) && !a.getValue().isZero();
    }
    /// Where `t` yields true at position `d`, which ends the loop, makes it yield Empty at position `k`, the loop's
    /// variable that nothing reads after the loop. Looks through the results of conditionals.
    void clearOnExit(Operation *t, unsigned d, unsigned k) {
        Value done = t->getOperand(d), v = t->getOperand(k);
        if (isTrue(done)) {
            if (v.getDefiningOp<eco::ConstantOp>()) return;
            OpBuilder b(t);
            t->setOperand(k, eco::ConstantOp::create(b, t->getLoc(), v.getType(), eco::ConstantKind::Empty));
            return;
        }
        auto rd = dyn_cast<OpResult>(done), rv = dyn_cast<OpResult>(v);
        if (!rd || !rv || rd.getOwner() != rv.getOwner() || !isOnce(rd.getOwner())) return;
        // Something else may read the conditional's result.
        if (!rv.hasOneUse()) return;
        for (Region &r : rd.getOwner()->getRegions())
            if (!r.empty())
                if (Operation *y = r.back().getTerminator(); isa<eco::YieldOp, scf::YieldOp>(y))
                    clearOnExit(y, rd.getResultNumber(), rv.getResultNumber());
    }
    void clearLoopVariables() {
        mod.walk([&](scf::WhileOp w) {
            Block &before = w.getBefore().front();
            auto cond = w.getConditionOp();
            auto x = cond.getCondition().getDefiningOp<arith::XOrIOp>();
            if (!x || !isTrue(x.getRhs())) return;
            auto d = dyn_cast<BlockArgument>(x.getLhs());
            if (!d || d.getOwner() != &before) return;
            for (unsigned k = 0; k < before.getNumArguments(); ++k) {
                if (!isVal(before.getArgument(k)) || k >= cond.getArgs().size() || cond.getArgs()[k] != before.getArgument(k))
                    continue;
                // Only where a value would be taken to be still needed. EcoListCursor must still find the loops that walk a list as they are.
                if (!tracked.count(before.getArgument(k))) continue;
                if (!before.getArgument(k).hasOneUse() || !w.getResult(k).use_empty()) continue;
                clearOnExit(w.getYieldOp(), d.getArgNumber(), k);
            }
        });
    }

    void runOnOperation() override {
        mod = getOperation();
        static const char *readers[] = {"Array_get", "Array_length", "Array_isEmpty", "Array_foldl", "Array_foldr",
                                        "Array_toList", "Array_toIndexedList", "Array_map", "Array_indexedMap",
                                        "Array_filter"};
        static const char *dictReaders[] = {"Dict_get", "Dict_member", "Dict_size", "Dict_sizeHelp", "Dict_isEmpty",
                                            "Dict_foldl", "Dict_foldr", "Dict_toList", "Dict_keys", "Dict_values",
                                            "Dict_map", "Dict_filter", "Dict_partition"};
        forwardTuples();
        SmallVector<StringRef> order;
        for (auto f : mod.getOps<func::FuncOp>()) {
            Fn fn; fn.op = f;
            fn.trackedParam.assign(f.getNumArguments(), false);
            fn.ownedParam.assign(f.getNumArguments(), false);
            fn.trackedResult.assign(f.getNumResults(), false);
            StringRef name = f.getSymName();
            fn.update = isSpec(name, "Array_set") || isSpec(name, "Array_push");
            for (const char *r : readers) if (isSpec(name, r)) fn.reader = true;
            for (const char *r : dictReaders) if (isSpec(name, r)) fn.reader = true;
            // The runtime compares no Float keys.
            if (isSpec(name, "Dict_insert") && !isOpaque(f) && !f.getArgumentTypes()[0].isF64()) fn.update = fn.dict = true;
            order.push_back(name);
            fns[name] = fn;
        }
        SmallVector<Fn *> bodies;
        for (StringRef s : order) { Fn &f = fns[s]; if (!isOpaque(f.op) && !f.update) bodies.push_back(&f); }
        do { changed = false; for (Fn *f : bodies) propagate(*f); } while (changed);
        clearLoopVariables();
        for (Fn *f : bodies) if (f->foldOwned) f->ownedParam.back() = true;
        do {
            changed = false;
            for (Fn *f : bodies) {
                if (!llvm::is_contained(f->trackedParam, true)) continue;
                Classes cs; classes(*f, cs);
                for (auto [i, a] : llvm::enumerate(f->op.getBody().front().getArguments()))
                    if (f->trackedParam[i] && !f->ownedParam[i] && cs.isOwned(a)) { f->ownedParam[i] = true; changed = true; }
            }
        } while (changed);
        for (Fn *f : bodies) rewrite(*f);
        for (Fn *f : bodies) replaceUpdates(*f);
        wrapReferenced();
        if (report)
            llvm::errs() << "[owner-tokens] updates=" << n.updates << " shares=" << n.shares << " wrappers=" << n.wrappers
                         << " owned=" << n.owned << " borrowed=" << n.borrowed << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoOwnerTokensPass(bool report) { return std::make_unique<EcoOwnerTokensPass>(report); }
