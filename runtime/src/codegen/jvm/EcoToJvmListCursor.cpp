//===- EcoToJvmListCursor.cpp - (node, idx) cursors for scf.while list walks ===//
//
// Walking a list with `Cons.tail()` can allocate an object for each element. This file recognises `scf.while` loops
// that walk a list, and lowers them so that their steps allocate nothing.
//
// A list is a chain of nodes, and there are two kinds of node besides the empty list. A cell holds one element. A
// chunk view (`shapes::chunkClass`, the Java interface `ListChunk`) stands for a run of elements in an array,
// `a[off]` up to but not including `a[end]`, followed by the list `next`. A chunk view is a `Cons` too: its `head`
// field is the first element of the run, and its `tail` field is null while the run goes on after that element.
// `Cons.tail()` then makes a view that starts one element on. The design assumes that the JVM does not remove those
// views by itself when a loop carries them from one iteration to the next.
//
// The loops lowered here carry a position instead, which the names in the code call a cursor: a node, in the variable
// of the list value, and an index into the node's run, in a second int variable (`list_idx`). The index counts from
// the node's own first element, not from the start of the array. It is 0 for a cell, for the empty list and for the
// first element of a run, and non-zero only inside a run, before its end. Two things follow. A node with index 0 is
// the list itself, and the tag of the node is the tag of the list at the position, so a test for the empty list needs
// only the node.
//
// The ops on a position are lowered as follows:
//
//   list_head        If the index is 0, the node's `head` field, and otherwise `a[off + idx]`.
//   list_tail        A step. If the node's `tail` field is not null, the node is a cell or a view of one element, and
//                    the next position is (tail, 0). Otherwise it is (node, idx + 1) if that is inside the run, and
//                    (next, 0) if not.
//   get_tag, and an eco.case on the constructor
//                    Lowered as for any other value, from the node.
//
// If the loop's result for such a list is used, the final position is turned back into a list after the loop. That
// makes a view if the index is not 0, so a loop makes at most one view for each of these results when it ends.
//
// `analyseListCursors` decides which arguments of a loop are held as positions, before the function is lowered. An
// argument of a loop here means the argument of the before region and the one of the after region at the same
// position, taken together, so its uses are those of both. The analysis uses these terms:
//
//   * A walk is an argument that the condition passes on at its own position and that the loop steps along. The value
//     yielded for it is described by its step tree. A leaf of the tree is the argument itself, for a path that does
//     not step, or a `list_tail` of it. The argument is a walk only if at least one leaf is a `list_tail`. An
//     interior node is a result of an `eco.case` or `scf.if` that has no other use, and each region of that op yields
//     a subtree.
//   * An escape slot is an argument that only carries a value out of the loop, such as the rest of the list at which
//     a search stopped. The condition passes it on at its own position, and it has no other use but to be yielded for
//     an escape slot again. The value yielded for it is described by its escape tree. The interior nodes are of the
//     same kind as in a step tree, and any other value is a leaf. The slot is held as a position if a leaf of its
//     tree is a walk, a `list_tail` step of a walk, or another slot held as a position.
//
// Every use of a walk must be one that a position can serve, or the argument is left as it is. Those uses are to be
// passed on by the condition at its own position, to be a leaf of its step tree or of an escape tree, to have its
// head or its tag read by the ops in the table above, and to be the operand of a `list_tail` that is a leaf of its
// step tree or a look-ahead. A look-ahead is a `list_tail` that is not a leaf of the step tree and whose result is
// itself used only for its head and its tag, as a pattern `x :: y :: _` does. The result of a `list_tail` that is a
// leaf may be read for its head and its tag too, and may be a leaf of an escape tree, but any other use of it, such
// as a further `list_tail`, rules the walk out. The results of these leaves and of the look-aheads are themselves
// held as positions.
//
// Where a value moves from one variable to another, its index must move with it. `storeYield` does that, through
// `storeCursorIndices`, for `scf.while`, `scf.if` and `eco.case`, so an `scf.if` or `eco.case` that is an interior
// node of a tree needs no special lowering. `storeParallel`, which serves `eco.jump` and `scf.for`, does not. No
// position reaches it, because an op that passes a list on in that way is not among the uses above.
//
// Any other `list_tail` op becomes a call of `Cons.tail()` if its result is used, and nothing if not
// (EcoToJvmHeap.cpp). The native back end has a pass for the same purpose, Passes/EcoListCursor.cpp, which rewrites
// the module instead.
//
// Two environment variables are read here, each once in a process. `ECO_JVM_LIST_CURSOR=0` turns all of this off.
// With `ECO_JVM_LIST_CURSOR_DEBUG` set to any value, each function that has an `scf.while` gets a line of counts on
// standard error, and a line for each entry of `Stats::bad_ops`. The counts are explained at `Stats`. Nothing is
// printed if the lowering is turned off.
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

/// Returns whether list walks are lowered with positions. They are unless `ECO_JVM_LIST_CURSOR` was `0` in the
/// environment at the first call.
bool cursorEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_LIST_CURSOR");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

/// Returns whether the counts of the analysis are printed. They are if `ECO_JVM_LIST_CURSOR_DEBUG` was in the
/// environment at the first call, with any value.
bool cursorDebug() {
    static const bool on = std::getenv("ECO_JVM_LIST_CURSOR_DEBUG") != nullptr;
    return on;
}

/// Returns whether `v` is held as an object reference. Every list is, but so are other values, so true does not prove
/// that `v` is a list.
bool isList(mlir::Value v) {
    std::optional<SsaKind> k = ssaKind(v.getType());
    return k && *k == SsaKind::Ref;
}

/// Returns whether `t` is an `eco.yield` or `scf.yield`.
bool isYield(mlir::Operation *t) {
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.yield" || n == "scf.yield";
}

/// Returns whether `t` is a leaving terminator, one of those that `FunctionConverter::lowerLeavingTerminator` lowers.
///
/// A region that ends in one gives its parent no value, so it adds nothing to a tree. The verifier of
/// `eco.case` accepts only an `eco.yield` at the end of a region.
bool isLeaving(mlir::Operation *t) {
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.crash" || n == "eco.jump" || n == "eco.return" || n == "func.return";
}

/// Returns whether `op` is an `eco.case` or `scf.if`, whose results can be interior nodes of a tree.
bool isBranchOp(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    return n == "eco.case" || n == "scf.if";
}

/// Returns whether each region of `op` is a single block that ends in a leaving terminator or in a yield with an
/// operand number `idx`.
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

/// The findings of the analysis about one argument of a loop that may be a walk. They are kept only if it is accepted.
///
/// The pointers refer to ops and operands of the function being converted, which owns them. None is null.
struct Walk {
    unsigned pos = 0;                                 ///< The number of the argument.
    llvm::SmallVector<mlir::Operation *, 4> tails;    ///< The `list_tail` leaves of the step tree, each once.
    /// The `list_head` ops on the argument, on a leaf in `tails` or on a look-ahead.
    llvm::SmallVector<mlir::Operation *, 4> heads;
    llvm::SmallVector<mlir::Operation *, 2> peeks;    ///< The look-aheads.
    llvm::SmallPtrSet<mlir::OpOperand *, 8> ident;    ///< The yield operands where a leaf is the argument itself.
    llvm::SmallPtrSet<mlir::OpOperand *, 8> tail_slots; ///< The yield operands where a leaf is one of `tails`.
    llvm::SmallPtrSet<mlir::Operation *, 8> interior; ///< The ops of the interior nodes of the step tree.
    /// The escape slots that have the argument or one of `tails` as a leaf, as indices into `cands`, the candidates
    /// that `analyseListCursors` keeps. An index appears once for each such leaf.
    llvm::SmallVector<unsigned, 2> escapes;
    bool any_step = false;                            ///< Whether a leaf of the step tree is a `list_tail`.
};

/// An argument of a loop that may be an escape slot, with its escape tree. The pointers are as in `Walk`.
struct Escape {
    unsigned pos = 0;                                 ///< The number of the argument.
    llvm::SmallPtrSet<mlir::OpOperand *, 8> leaves;   ///< The yield operands where the leaves are.
    llvm::SmallPtrSet<mlir::Operation *, 8> interior; ///< The ops of the interior nodes of the tree.
};

/// The counts that `ECO_JVM_LIST_CURSOR_DEBUG` prints for one function.
///
/// `whiles` counts the loops and `rewritten` those with at least one accepted walk. The others count arguments of the
/// loops that have the expected form. `list_args` counts those that `isList` accepts, whether or not they are lists.
/// Of these, an argument that is not accepted as a walk is counted under the first reason found: `cond_fwd` if the
/// condition does not pass it on at its own position, `tree_fail` if the yielded value is not a step tree or a
/// `list_tail` leaf of the tree has a use that is not allowed, `no_step` if no leaf is a `list_tail`, and `bad_use`
/// if the argument itself has a use that is not allowed. `tree_fail_tail` counts the arguments in `tree_fail` that
/// have no step tree although a `list_tail` in the loop takes the after-region argument. `escapes` counts the escape
/// slots held as positions.
struct Stats {
    unsigned whiles = 0, rewritten = 0, list_args = 0, cond_fwd = 0, bad_use = 0, no_step = 0, tree_fail = 0,
             tree_fail_tail = 0, escapes = 0;
    /// By the name of the op, how many arguments in `bad_use` were rejected for a use by such an op. A use by the
    /// loop's condition is left out. Filled only if `cursorDebug()` is true.
    std::map<std::string, unsigned> bad_ops;
};

/// Adds to `w` the part of the step tree of `arg` that has the value `v` at its root. Returns false if `v` is not the
/// root of such a tree, and `w` may then hold a part of it.
///
/// `slot` is the yield operand that passes `v`. The other uses of the `list_tail` leaves are not checked.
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
        // One tail may be a leaf in several branches, as in `if p x then go x rest else go acc rest`.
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

/// Adds to `e` the part of an escape tree that has the value `v` at its root.
///
/// `slot` is the yield operand that passes `v`. Only a result of an op inside `after`, the after region of the loop,
/// can be an interior node. This cannot fail: a value that is not an interior node is a leaf, whatever it is.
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

/// Returns whether `u` is a use that reads only the tag or the head of a list: an `eco.get_tag`, a `list_head`, or an
/// `eco.case` on the constructor. Adds the op to `heads` if it is a `list_head`.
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

/// Returns the slot letter (EcoToJvmShapes.h) by which the `list_head` op `head` reads its element, which follows from
/// the type of its result.
///
/// It must be the letter that `FunctionConverter::emitProjection` uses, since both read the same objects. A Bool gives
/// `O`, because it is stored boxed.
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

        // The candidates for escape slots. The after-region argument of one may only be a leaf of a candidate's
        // tree, its own or another's. The latter occurs when one slot holds the best position so far and a result
        // slot then takes it. Dropping a candidate drops its leaves, which can rule out others, hence the loop.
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
            // The result of a step is a position like any other, so it may also be read, as in `case rest of [] -> ..`.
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

        // The arguments held as positions: the walks, then the active escape slots.
        llvm::SmallVector<unsigned, 4> carried;
        llvm::SmallPtrSet<mlir::Operation *, 16> interior;
        for (const Walk &wk : walks) {
            carried.push_back(wk.pos);
            interior.insert(wk.interior.begin(), wk.interior.end());
        }
        // A slot is active if a leaf of its tree is a position: a walk's argument or tail, or the argument of an
        // active slot. This runs to a fixed point, because a slot without an index must never receive a position.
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
        // A position reaches the yield through the results of the interior ops, so those need an index too.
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
            // The letter is known only if the walk has heads and they agree on it.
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
        // `r` and `a` share a variable (`lowerWhile`), so this replaces the node by the list in `r` too.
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
        // The index is 0: a cell, or the first element of a view.
        std::string cell = shapes::consClass(l);
        push(list);
        cb.checkcast(cell);
        cb.getField(cell, "head", shapes::descOf(l));
        toResult();
        pop(r);
        cb.goTo(done);
        // Inside a run.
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
        // This reads the field and not `Cons.tail()`, which could make a view. A view whose field is not null has one
        // element, so the index is 0 there.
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
        // The node is a view of more than one element. Its fields can be read directly only if the letter is known.
        // It is not if the walk has no heads, if they disagree, or for a look-ahead in the before region, since
        // `walk_letter` has only after-region arguments.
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
        // The run has ended.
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
