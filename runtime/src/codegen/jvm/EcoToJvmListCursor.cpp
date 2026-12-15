//===- EcoToJvmListCursor.cpp - (node, idx) cursors for scf.while list walks ===//
//
// JVM phase 6 plan 04 S3 (plans/jvm-phase6-04-chunked-lists.md, K7): the JVM twin of native's
// EcoListCursor (Passes/EcoListCursor.cpp), applied while the conversion lowers the loop rather than
// as a rewrite of the module.
//
// A chunk view is a Cons (eco/runtime/shape/Chunk<x> extends Cons<x>): its head field is the first
// element of its run a[off, end), and its tail field is null while the run continues, Cons.tail()
// then allocating the view one element on. A loop that walks a chunk with `list_tail` therefore makes
// one view per element, and escape analysis cannot remove it (the view is loop-carried; R4 §B.3). This
// file lowers such loops to carry a cursor instead: the loop's list value is the node, and a hidden
// int local beside it (list_idx) is the index into the node's run, 0 for a cell and for the first
// element of a chunk. Positions stay normalised: idx is non-zero only inside a chunk view, before the
// end of its run, so the node's tag is the position's tag and a node with idx 0 is the list itself.
//
// - A `list_head` of a walked position reads the node's head field when idx is 0 (a cell, or a view's
//   first element), else `a[off + idx]` of the Chunk<x> of the head's letter.
// - A `list_tail` step reads the node's tail field: not null (a cell, or the last element of a run) is
//   (tail, 0); null is a chunk whose run continues, giving (node, idx + 1) inside the run and (next, 0)
//   at its end (the walk's Chunk<x> fields when its element letter is known, else ListChunk.run() /
//   next()). No view is made.
// - `get_tag`, and an `eco.case` dispatching on the list, read the node: its tag is the position's.
// - A used result of the loop at a carried position becomes a list value after the loop: the node when
//   idx is 0, else ListChunk.viewAt(idx) (one view per loop exit, not per element).
//
// The analysis is EcoListCursor's (its file comment has the definitions), on eco ops: a walk is an
// !eco.value argument of the scf.while that the condition forwards at its own position and that the
// yield steps along a step tree, whose leaves are the after-region argument itself or a `list_tail` of
// it with one use, and whose interior nodes are results of eco.case / scf.if with one use, each region
// yielding a subtree at the same result index (a region ending in a terminator that leaves, such as
// eco.crash, contributes nothing). Every other use of the argument, in either region, must be the
// condition operand, a tree leaf, an escape-tree leaf, a get_tag, an eco.case scrutinee (ctor
// dispatch, Rt.getTag), a list_head, or a look-ahead list_tail whose result is itself only read so
// (get_tag, ctor eco.case, list_head: the `x :: y :: _` patterns), which is a step kept as a position
// of its own (an extension of native's analysis). An escape slot is an !eco.value argument that only carries a
// value out of the loop (its before-region argument used only by the condition at its position, its
// after-region argument only as a leaf of its escape tree); it carries an index too when an accepted
// walk is one of its leaves. Non-loop sites (non-tail recursion, one-off destructures) keep the
// allocating Cons.tail() (EcoToJvmHeap.cpp).
//
// The index values are ordinary method locals: yields copy them beside the values they carry
// (storeCursorIndices: a carried value's index, else 0), so eco.case and scf.if on a tree need no
// rewrite. ECO_JVM_LIST_CURSOR=0 turns the lowering off (A/B); ECO_JVM_LIST_CURSOR_DEBUG prints, per
// function, the loops seen and rewritten and the reasons for rejected arguments to stderr.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>

namespace eco::jvm {

namespace {

bool cursorEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_LIST_CURSOR");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

bool cursorDebug() {
    static const bool on = std::getenv("ECO_JVM_LIST_CURSOR_DEBUG") != nullptr;
    return on;
}

bool isList(mlir::Value v) {
    std::optional<SsaKind> k = ssaKind(v.getType());
    return k && *k == SsaKind::Ref;
}

bool isYield(mlir::Operation *t) {
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.yield" || n == "scf.yield";
}

// A terminator that leaves its region without yielding to the parent (EcoToJvmFunction.cpp
// lowerLeavingTerminator): such a region contributes no value to a tree.
bool isLeaving(mlir::Operation *t) {
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.crash" || n == "eco.jump" || n == "eco.return" || n == "func.return";
}

// An op whose regions each yield one value per result: a tree's interior node.
bool isBranchOp(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    return n == "eco.case" || n == "scf.if";
}

// Every region of `op` a single block ending in a yield with more than `idx` operands, or leaving.
bool regionsShaped(mlir::Operation *op, unsigned idx) {
    for (mlir::Region &r : op->getRegions()) {
        if (!r.hasOneBlock()) {
            return false;
        }
        mlir::Operation *t = r.front().getTerminator();
        if (!t || !(isLeaving(t) || (isYield(t) && t->getNumOperands() > idx))) {
            return false;
        }
    }
    return true;
}

// One accepted walk of a loop.
struct Walk {
    unsigned pos = 0;
    llvm::SmallVector<mlir::Operation *, 4> tails;    // The step tree's list_tail leaves.
    llvm::SmallVector<mlir::Operation *, 4> heads;    // list_head reads of the walked position.
    llvm::SmallVector<mlir::Operation *, 2> peeks;    // Other list_tails of it, read only as positions.
    llvm::SmallPtrSet<mlir::OpOperand *, 8> ident;    // Yield operands that are the argument itself.
    llvm::SmallPtrSet<mlir::OpOperand *, 8> tail_slots; // Yield operands that are one of `tails`.
    llvm::SmallPtrSet<mlir::Operation *, 8> interior; // eco.case / scf.if on the step tree.
    llvm::SmallVector<unsigned, 2> escapes;           // Escape candidates (indices) it is a leaf of.
    bool any_step = false;
};

// One escape candidate.
struct Escape {
    unsigned pos = 0;
    llvm::SmallPtrSet<mlir::OpOperand *, 8> leaves;
    llvm::SmallPtrSet<mlir::Operation *, 8> interior;
};

struct Stats {
    unsigned whiles = 0, rewritten = 0, list_args = 0, cond_fwd = 0, bad_use = 0, no_step = 0, tree_fail = 0,
             tree_fail_tail = 0, escapes = 0;
    std::map<std::string, unsigned> bad_ops;
};

bool walkStep(mlir::Value v, mlir::Value arg, mlir::OpOperand &slot, Walk &w) {
    if (v == arg) {
        w.ident.insert(&slot);
        return true;
    }
    mlir::Operation *def = v.getDefiningOp();
    if (!def) {
        return false;
    }
    if (def->getName().getStringRef() == "eco.project.list_tail") {
        // One tail may be a leaf in several branches (`if p x then go x rest else go acc rest`); its
        // other uses are checked once the tree is known.
        if (def->getOperand(0) == arg) {
            if (!llvm::is_contained(w.tails, def)) {
                w.tails.push_back(def);
            }
            w.tail_slots.insert(&slot);
            w.any_step = true;
            return true;
        }
        return false;
    }
    if (isBranchOp(def)) {
        unsigned idx = llvm::cast<mlir::OpResult>(v).getResultNumber();
        if (!v.hasOneUse() || !regionsShaped(def, idx)) {
            return false;
        }
        w.interior.insert(def);
        for (mlir::Region &r : def->getRegions()) {
            mlir::Operation *t = r.front().getTerminator();
            if (isYield(t) && !walkStep(t->getOperand(idx), arg, t->getOpOperand(idx), w)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

void walkEscape(mlir::Value v, mlir::OpOperand &slot, mlir::Region &after, Escape &e) {
    mlir::Operation *def = v.getDefiningOp();
    if (def && isBranchOp(def) && v.hasOneUse() && after.isAncestor(def->getParentRegion())) {
        unsigned idx = llvm::cast<mlir::OpResult>(v).getResultNumber();
        if (regionsShaped(def, idx)) {
            e.interior.insert(def);
            for (mlir::Region &r : def->getRegions()) {
                mlir::Operation *t = r.front().getTerminator();
                if (isYield(t)) {
                    walkEscape(t->getOperand(idx), t->getOpOperand(idx), after, e);
                }
            }
            return;
        }
    }
    e.leaves.insert(&slot);
}

// A use of a position that reads only its node or its element: get_tag, an eco.case dispatching on its
// constructor (Rt.getTag), list_head (recorded in `heads`).
bool positionUse(mlir::OpOperand &u, llvm::SmallVectorImpl<mlir::Operation *> &heads) {
    mlir::Operation *own = u.getOwner();
    llvm::StringRef on = own->getName().getStringRef();
    if (on == "eco.get_tag") {
        return true;
    }
    if (on == "eco.project.list_head") {
        heads.push_back(own);
        return true;
    }
    if (on == "eco.case" && u.getOperandNumber() == 0) {
        auto k = own->getAttrOfType<mlir::StringAttr>("case_kind");
        return k && k.getValue() == "ctor";
    }
    return false;
}

// The slot letter of a list_head's result (EcoToJvmHeap.cpp emitProjection's `by_result`).
char headLetter(mlir::Operation *head) {
    std::optional<SsaKind> k = ssaKind(head->getResult(0).getType());
    if (!k || *k == SsaKind::I1) {
        return 'O';
    }
    return shapes::letterOf(*k);
}

} // namespace

void FunctionConverter::analyseListCursors() {
    if (!cursorEnabled()) {
        return;
    }
    Stats st;
    llvm::SmallVector<mlir::Operation *, 8> loops;
    fn.op->walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() == "scf.while") {
            loops.push_back(op);
        }
    });
    for (mlir::Operation *w : loops) {
        st.whiles++;
        if (w->getNumRegions() != 2 || !w->getRegion(0).hasOneBlock() || !w->getRegion(1).hasOneBlock()) {
            continue;
        }
        mlir::Block &before = w->getRegion(0).front();
        mlir::Block &after = w->getRegion(1).front();
        mlir::Operation *cond = before.getTerminator();
        mlir::Operation *yield = after.getTerminator();
        if (!cond || !yield || cond->getName().getStringRef() != "scf.condition" ||
            yield->getName().getStringRef() != "scf.yield") {
            continue;
        }
        unsigned n = w->getNumOperands();
        if (before.getNumArguments() != n || yield->getNumOperands() != n) {
            continue;
        }
        unsigned m = after.getNumArguments();
        auto forwarded = [&](unsigned p) {
            return p < m && p + 1 < cond->getNumOperands() && cond->getOperand(p + 1) == before.getArgument(p);
        };

        // Escape candidates, and the candidate each of their leaves belongs to. A candidate's after-region
        // argument may only be a leaf of the candidates' trees (its own, or another's: a slot holding the
        // best position so far that a result slot then takes), so it only ever carries values out.
        llvm::SmallVector<Escape, 2> all;
        for (unsigned q = 0; q < n; ++q) {
            mlir::Value b = before.getArgument(q);
            if (!isList(b) || !forwarded(q) || !b.hasOneUse()) {
                continue;
            }
            Escape e;
            e.pos = q;
            walkEscape(yield->getOperand(q), yield->getOpOperand(q), w->getRegion(1), e);
            all.push_back(std::move(e));
        }
        llvm::SmallVector<bool, 4> keep(all.size(), true);
        for (bool changed = true; changed;) {
            changed = false;
            llvm::SmallPtrSet<mlir::OpOperand *, 16> leaves;
            for (unsigned c = 0; c < all.size(); ++c) {
                if (keep[c]) {
                    leaves.insert(all[c].leaves.begin(), all[c].leaves.end());
                }
            }
            for (unsigned c = 0; c < all.size(); ++c) {
                mlir::Value a = after.getArgument(all[c].pos);
                if (keep[c] && !llvm::all_of(a.getUses(), [&](mlir::OpOperand &u) { return leaves.contains(&u); })) {
                    keep[c] = false;
                    changed = true;
                }
            }
        }
        llvm::SmallVector<Escape, 2> cands;
        llvm::DenseMap<mlir::OpOperand *, unsigned> escape_leaf;
        for (unsigned c = 0; c < all.size(); ++c) {
            if (keep[c]) {
                for (mlir::OpOperand *leaf : all[c].leaves) {
                    escape_leaf[leaf] = static_cast<unsigned>(cands.size());
                }
                cands.push_back(std::move(all[c]));
            }
        }

        llvm::SmallVector<Walk, 2> walks;
        for (unsigned p = 0; p < n; ++p) {
            mlir::Value b = before.getArgument(p);
            if (!isList(b)) {
                continue;
            }
            st.list_args++;
            if (!forwarded(p)) {
                st.cond_fwd++;
                continue;
            }
            mlir::Value a = after.getArgument(p);
            Walk wk;
            wk.pos = p;
            if (!walkStep(yield->getOperand(p), a, yield->getOpOperand(p), wk)) {
                st.tree_fail++;
                // Of those, the arguments some list_tail reads (list walks of another shape).
                if (llvm::any_of(a.getUsers(), [](mlir::Operation *u) {
                        return u->getName().getStringRef() == "eco.project.list_tail";
                    })) {
                    st.tree_fail_tail++;
                }
                continue;
            }
            if (!wk.any_step) {
                st.no_step++;
                continue;
            }
            bool ok = true;
            // A tail leaf's every use is a slot of the tree, a leaf of an escape tree, or a read of the
            // position (`case rest of [] -> ..`: the step's (node, idx) is a position like any other).
            for (mlir::Operation *t : wk.tails) {
                for (mlir::OpOperand &u : t->getResult(0).getUses()) {
                    if (wk.tail_slots.contains(&u) || positionUse(u, wk.heads)) {
                        continue;
                    }
                    if (auto it = escape_leaf.find(&u); it != escape_leaf.end()) {
                        wk.escapes.push_back(it->second);
                        continue;
                    }
                    ok = false;
                }
            }
            if (!ok) {
                st.tree_fail++;
                continue;
            }
            auto classify = [&](mlir::Value arg) {
                for (mlir::OpOperand &u : arg.getUses()) {
                    mlir::Operation *own = u.getOwner();
                    llvm::StringRef on = own->getName().getStringRef();
                    if (own == cond) {
                        if (u.getOperandNumber() != p + 1) {
                            ok = false;
                        }
                    } else if (wk.ident.contains(&u)) {
                    } else if (auto it = escape_leaf.find(&u); it != escape_leaf.end()) {
                        wk.escapes.push_back(it->second);
                    } else if (on == "eco.project.list_tail" && llvm::is_contained(wk.tails, own)) {
                    } else if (positionUse(u, wk.heads)) {
                    } else if (on == "eco.project.list_tail" && !llvm::is_contained(wk.peeks, own) &&
                               llvm::all_of(own->getResult(0).getUses(),
                                            [&](mlir::OpOperand &pu) { return positionUse(pu, wk.heads); })) {
                        // A look one element ahead (`x :: y :: _` patterns): the step, kept as a position.
                        wk.peeks.push_back(own);
                    } else {
                        ok = false;
                        if (cursorDebug()) {
                            st.bad_ops[on.str()]++;
                        }
                    }
                    if (!ok) {
                        return;
                    }
                }
            };
            classify(b);
            if (ok) {
                classify(a);
            }
            if (!ok) {
                st.bad_use++;
                continue;
            }
            walks.push_back(std::move(wk));
        }
        if (walks.empty()) {
            continue;
        }
        st.rewritten++;

        // The carried positions: the walks, then the escape candidates some walk ends at.
        llvm::SmallVector<unsigned, 4> carried;
        llvm::SmallPtrSet<mlir::Operation *, 16> interior;
        for (const Walk &wk : walks) {
            carried.push_back(wk.pos);
            interior.insert(wk.interior.begin(), wk.interior.end());
        }
        // Active: an escape tree with a leaf that is a carried value (a walk's argument or tail, or an
        // active slot's argument), to a fixed point, so no inactive slot ever receives a position.
        llvm::SmallVector<bool, 4> active(cands.size(), false);
        for (const Walk &wk : walks) {
            for (unsigned c : wk.escapes) {
                active[c] = true;
            }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (unsigned c = 0; c < cands.size(); ++c) {
                if (!active[c]) {
                    continue;
                }
                mlir::Value a = after.getArgument(cands[c].pos);
                for (mlir::OpOperand &u : a.getUses()) {
                    auto it = escape_leaf.find(&u);
                    if (it != escape_leaf.end() && !active[it->second]) {
                        active[it->second] = true;
                        changed = true;
                    }
                }
            }
        }
        for (unsigned c = 0; c < cands.size(); ++c) {
            if (active[c]) {
                carried.push_back(cands[c].pos);
                interior.insert(cands[c].interior.begin(), cands[c].interior.end());
                st.escapes++;
            }
        }
        auto newIdx = [&](mlir::Value v) {
            if (!list_idx.count(v)) {
                list_idx[v] = cb.newLocal(JType::Int);
            }
        };
        for (unsigned pos : carried) {
            newIdx(before.getArgument(pos));
            newIdx(after.getArgument(pos));
        }
        // The results of interior ops that a tree runs through carry an index beside them.
        std::function<void(mlir::Value)> collect = [&](mlir::Value v) {
            mlir::Operation *def = v.getDefiningOp();
            if (!def || !interior.contains(def) || list_idx.count(v)) {
                return;
            }
            newIdx(v);
            unsigned r = llvm::cast<mlir::OpResult>(v).getResultNumber();
            for (mlir::Region &reg : def->getRegions()) {
                mlir::Operation *t = reg.front().getTerminator();
                if (isYield(t)) {
                    collect(t->getOperand(r));
                }
            }
        };
        for (unsigned pos : carried) {
            collect(yield->getOperand(pos));
        }
        for (Walk &wk : walks) {
            // The walk's element letter: its heads' (all one letter), else unknown (ListChunk calls).
            char letter = 0;
            bool mixed = false;
            for (mlir::Operation *h : wk.heads) {
                char l = headLetter(h);
                if (letter && l != letter) {
                    mixed = true;
                }
                letter = l;
                cursor_heads.insert(h);
                sinkable.erase(h);
            }
            walk_letter[after.getArgument(wk.pos)] = mixed ? 0 : letter;
            for (mlir::Operation *t : llvm::concat<mlir::Operation *const>(wk.tails, wk.peeks)) {
                newIdx(t->getResult(0));
                cursor_steps.insert(t);
                sinkable.erase(t);
            }
        }
    }
    if (cursorDebug() && st.whiles) {
        std::fprintf(stderr,
                     "[eco-jvm-list-cursor] @%s whiles=%u rewritten=%u listArgs=%u condFwd=%u badUse=%u noStep=%u "
                     "treeFail=%u (with a list_tail: %u) escapes=%u\n",
                     fn.name.c_str(), st.whiles, st.rewritten, st.list_args, st.cond_fwd, st.bad_use, st.no_step,
                     st.tree_fail, st.tree_fail_tail, st.escapes);
        for (auto &[name, count] : st.bad_ops) {
            std::fprintf(stderr, "[eco-jvm-list-cursor] @%s bad-use %s %u\n", fn.name.c_str(), name.c_str(), count);
        }
    }
}

void FunctionConverter::storeCursorIndices(mlir::ValueRange vals, mlir::ValueRange dests) {
    if (list_idx.empty()) {
        return;
    }
    for (auto [v, d] : llvm::zip(vals, dests)) {
        auto it = list_idx.find(d);
        if (it == list_idx.end()) {
            continue;
        }
        auto src = list_idx.find(v);
        if (src != list_idx.end()) {
            cb.load(src->second);
        } else {
            cb.iconst(0);
        }
        cb.store(it->second);
    }
}

void FunctionConverter::materialiseCursorResults(mlir::Operation *op) {
    if (list_idx.empty() || op->getNumRegions() != 2) {
        return;
    }
    mlir::Block &after = op->getRegion(1).front();
    for (auto [r, a] : llvm::zip(op->getResults(), after.getArguments())) {
        auto it = list_idx.find(a);
        if (it == list_idx.end() || r.use_empty()) {
            continue;
        }
        // (node, idx) -> the list value: the node at idx 0, else the view from element idx of its run.
        Label done = cb.newLabel();
        cb.load(it->second);
        cb.ifZero(Cond::Eq, done);
        push(a);
        cb.checkcast(rt::ListChunk);
        cb.load(it->second);
        cb.invokeInterface(rt::ListChunk, "viewAt", "(I)Leco/runtime/Cons;");
        pop(a);
        cb.bind(done);
    }
}

bool FunctionConverter::lowerListCursorOp(mlir::Operation *op, bool &handled) {
    handled = false;
    if (cursor_heads.empty() && cursor_steps.empty()) {
        return true;
    }
    if (cursor_heads.contains(op)) {
        handled = true;
        mlir::Value list = op->getOperand(0);
        mlir::Value r = op->getResult(0);
        Local idx = list_idx.lookup(list);
        char l = headLetter(op);
        SsaKind rk = kindOf(r, op);
        auto toResult = [&]() {
            if (l == 'O') {
                unbox(rk);
            } else if (rk == SsaKind::Ref) {
                box(shapes::kindOfLetter(l));
            }
        };
        Label chunk = cb.newLabel(), done = cb.newLabel();
        cb.load(idx);
        cb.ifZero(Cond::Ne, chunk);
        // idx 0: a cell, or a view's first element (its head field).
        std::string cell = shapes::consClass(l);
        push(list);
        cb.checkcast(cell);
        cb.getField(cell, "head", shapes::descOf(l));
        toResult();
        pop(r);
        cb.goTo(done);
        // Inside a run: a[off + idx].
        cb.bind(chunk);
        std::string ch = shapes::chunkClass(l);
        push(list);
        cb.checkcast(ch);
        cb.getField(ch, "a", shapes::chunkArrayDesc(l));
        push(list);
        cb.checkcast(ch);
        cb.getField(ch, "off", "I");
        cb.load(idx);
        cb.op(Op::IAdd);
        cb.op(shapes::chunkArrayLoad(l));
        toResult();
        pop(r);
        cb.bind(done);
        return true;
    }
    if (cursor_steps.contains(op)) {
        handled = true;
        mlir::Value list = op->getOperand(0);
        mlir::Value r = op->getResult(0);
        Local idx = list_idx.lookup(list);
        Local ridx = list_idx.lookup(r);
        char l = walk_letter.lookup(list);
        Local t = cb.newLocal(JType::Ref);
        Label slow = cb.newLabel(), last = cb.newLabel(), done = cb.newLabel();
        // The tail field: not null for a cell or a run's last element, so the step is (tail, 0).
        push(list);
        cb.checkcast(rt::Cons);
        cb.getField(rt::Cons, "tail", rt::ObjDesc);
        cb.store(t);
        cb.load(t);
        cb.ifNull(slow);
        cb.load(t);
        pop(r);
        cb.iconst(0);
        cb.store(ridx);
        cb.goTo(done);
        // Null: a chunk view whose run continues past idx. (node, idx + 1) while off + idx + 1 < end.
        cb.bind(slow);
        std::string ch = l ? shapes::chunkClass(l) : std::string();
        cb.load(idx);
        cb.iconst(1);
        cb.op(Op::IAdd);
        if (l) {
            push(list);
            cb.checkcast(ch);
            cb.getField(ch, "end", "I");
            push(list);
            cb.checkcast(ch);
            cb.getField(ch, "off", "I");
            cb.op(Op::ISub);
        } else {
            push(list);
            cb.checkcast(rt::ListChunk);
            cb.invokeInterface(rt::ListChunk, "run", "()I");
        }
        cb.ifICmp(Cond::Ge, last);
        push(list);
        pop(r);
        cb.load(idx);
        cb.iconst(1);
        cb.op(Op::IAdd);
        cb.store(ridx);
        cb.goTo(done);
        // The run's end: (next, 0).
        cb.bind(last);
        push(list);
        if (l) {
            cb.checkcast(ch);
            cb.getField(ch, "next", rt::ObjDesc);
        } else {
            cb.checkcast(rt::ListChunk);
            cb.invokeInterface(rt::ListChunk, "next", "()Ljava/lang/Object;");
        }
        pop(r);
        cb.iconst(0);
        cb.store(ridx);
        cb.bind(done);
        return true;
    }
    return true;
}

} // namespace eco::jvm
