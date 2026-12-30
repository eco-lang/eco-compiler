//===- EcoListCursor.cpp - Mixed-spine (node, idx) cursors for while walks ===//
//
// Walking a chunked list one element at a time allocates, and this pass removes that allocation from the `scf.while`
// loops whose uses of the list it can rewrite.
//
// The spine of a chunked list mixes two kinds of node: cons cells, and chunk views, each of which stands for a run of
// consecutive elements stored in one array. As a list value, a position inside a run can only be a chunk view of its
// own, so taking the tail with `__eco_list_tail_inline` makes a new view for every element of a run but the last. This
// pass rewrites an `scf.while` loop that walks a list so that it carries a cursor instead: a pair (node, idx) of the
// spine node and an i64 index into its run. The loop's list argument becomes the node. One i64 loop argument, starting
// at 0, is added for each walked list and for each escape slot (below).
//
// `__eco_*_inline` names are markers: calls that stand for inline code, which EcoBackend puts in their place. The
// rewrite works as follows.
//
// - An element read (`__eco_list_head_inline` or `eco_cons_head_{i64,f64,char}`) on the walked argument becomes the
//   matching `__eco_list_cur*_inline(node, idx)` marker.
// - Each tail call on the walked argument, where a tail call is a call of `__eco_list_tail_inline`, becomes a pair
//   of markers at the same place, `__eco_list_step_node_inline` and `__eco_list_step_idx_inline`, which give the
//   next position. Tag tests and element reads of the tail become tests and reads at that position.
// - A tag test (`__eco_get_tag_inline` or `eco_get_tag`) on the node becomes `__eco_list_cur_tag_inline(node)`, which
//   needs no load: a walked node is the Nil constant, a cons cell or a chunk view, and one bit of the word tells Nil
//   from the others. This is still a test for the empty list because the step markers keep positions normalized: idx
//   is non-zero only inside a run, before its end, so the node is Nil exactly when no element is left.
// - Where the loop's result for a walked list is used, one call `eco_list_pos_view(node, idx)` after the loop turns
//   the final position back into a list value. That function allocates a view when idx is non-zero, so it can collect,
//   and it is not declared gc-leaf (a function that never collects).
// - A walked argument may also be yielded into an escape slot, which is another pointer argument that only carries a
//   value out of the loop. A loop that returns the rest of a list, as `dropWhile` does, has this form when its result
//   travels in an argument of its own. The slot carries an index too. A walked argument yields its own index
//   into it, the slot's own argument keeps the slot's index, and any other value yields 0. The slot's result, if used,
//   gets an `eco_list_pos_view` after the loop, so carrying a walk out through a slot costs at most one view.
//
// EcoBackend expands the cursor markers before RS4GC, the LLVM pass that adds the collector's safepoints, into loads,
// arithmetic and calls that never collect. Stepping therefore allocates nothing and adds no safepoint.
//
// An analysis decides which arguments may be rewritten. A walk is a loop argument of type
// `ptr addrspace(1)` that the condition forwards at its own position and that the yield steps along a step tree.
//
// The step tree is the expression the yield passes at that position. Each leaf is the argument itself (no step on that
// path) or a `__eco_list_tail_inline` call on it, and at least one is a call. Each interior node is a result of an
// `scf.if` or `scf.index_switch` that has one use, and every region of that operation yields a valid subtree at the
// same result index. A tail call may be a leaf at more than one place. Its result may also be tag-tested and its head
// read, which is called a lookahead (`[ x ] -> ...; x :: rest -> ...`). Any other use of it rejects the walk.
//
// Every other use of the argument, in either region, must be an element read, a tag test, the condition's operand at
// the argument's own position, a leaf of an escape tree or, in the after region only, a tail call used only for
// lookahead.
//
// An escape slot is a pointer argument that is not a walk, whose before-region argument is used only by the
// condition at its own position, and whose after-region argument is used only as a leaf of its escape tree. The
// escape tree is the expression the yield passes at the slot's position, read through the results of `scf.if` and
// `scf.index_switch` operations in the after region that have one use and whose regions are single blocks ending in
// `scf.yield`. Anything else is a leaf. A slot is rewritten only when an accepted walk is one of its leaves.
//
// Step trees and escape trees may run through the same `scf.if` or `scf.index_switch`, through different results.
// The rewrite rebuilds each such operation once, with one added i64 result for each of its results that a tree uses.
//
// Two environment variables print diagnostics to stderr. With `ECO_LIST_CURSOR_DEBUG` set to any value, the pass
// prints, for a module that declares `__eco_list_tail_inline`, the number of loops seen and rewritten, of heap-pointer
// arguments seen and rejected by reason, and of escape slots and view calls, and then a histogram of the operations
// behind most rejected uses of the arguments themselves; rejected uses of a tail are not in it. With
// `ECO_LIST_CURSOR_TRACE` set to a non-empty substring of function names, it prints, for each loop in a function that
// matches, which heap-pointer arguments were accepted and why most of the others were not.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "../Passes.h"
#include "../dialect/EcoOps.h"  // eco::getEcoCharType (Char = i32)
#include "EcoParallel.h"

#include <cstdlib>
#include <functional>
#include <map>
#include <string>

using namespace mlir;

namespace {

/// The marker that returns a list's tail. A call to it can be a step of a walk, and its declaration in a module turns
/// the pass on.
constexpr const char *kTailMarker = "__eco_list_tail_inline";
/// The marker that returns a list's head as a heap word. On a walk it is an element read, and becomes
/// `__eco_list_cur_inline`.
constexpr const char *kHeadMarker = "__eco_list_head_inline";
/// The marker that returns the tag of a walked node, found without a load.
constexpr const char *kCurTag = "__eco_list_cur_tag_inline";
/// The marker that returns the node of the position after (node, idx).
constexpr const char *kStepNode = "__eco_list_step_node_inline";
/// The marker that returns the index of the position after (node, idx).
constexpr const char *kStepIdx = "__eco_list_step_idx_inline";
/// The runtime function that returns the list value at position (node, idx), allocating when idx is non-zero.
constexpr const char *kPosView = "eco_list_pos_view";

/// Returns the name of the cursor-read marker that replaces a head read through `callee`, or null if `callee` is not
/// one of the four head reads. The name is a string literal, so it stays valid.
const char *curMarkerFor(StringRef callee) {
    if (callee == kHeadMarker) return "__eco_list_cur_inline";
    if (callee == "eco_cons_head_i64") return "__eco_list_cur_i64_inline";
    if (callee == "eco_cons_head_f64") return "__eco_list_cur_f64_inline";
    if (callee == "eco_cons_head_char") return "__eco_list_cur_char_inline";
    return nullptr;
}

/// Returns whether `callee` is one of the two functions that read a value's tag.
bool isGetTagCallee(StringRef callee) {
    return callee == "__eco_get_tag_inline" || callee == "eco_get_tag";
}

/// One walk in a loop: a list argument of the `scf.while`, with the operations on it that the rewrite replaces,
/// apart from the tag tests, which the rewrite finds itself.
///
/// The analysis fills one in for an argument that may be a walk and keeps those it accepts. The pointers refer into
/// that loop and must not be used once it has been rewritten.
struct WalkArg {
    unsigned pos;                              ///< Position of the argument among the loop's inits.
    SmallVector<LLVM::CallOp, 4> tailCalls;    ///< Leaf tail calls of the step tree, each once.
    /// The yield operands at which a tail call is the step tree's leaf.
    SmallPtrSet<OpOperand *, 8> tailSlots;
    /// Tail calls of the argument outside the step tree, whose results are only tag-tested and read.
    SmallVector<LLVM::CallOp, 2> lookTails;
    SmallVector<LLVM::CallOp, 4> headCalls;    ///< Element reads of the argument, in either region.
    /// The yield operands at which the step tree's leaf is the argument itself.
    SmallPtrSet<OpOperand *, 8> identSlots;
    /// Every operation on the step tree: tail calls and interior `scf.if` / `scf.index_switch`.
    SmallPtrSet<Operation *, 8> treeOps;
    /// The escape candidates that have this argument as a leaf, as indices into the local list `cands` of `analyze`,
    /// not into the list of escape slots it returns. An index appears once for each such leaf.
    SmallVector<unsigned, 2> escapeSlots;
    /// Whether the step tree has at least one tail call. A walk with none never steps and is not rewritten.
    bool anyStep = false;
};

/// One escape slot of a loop, as the file comment defines it: a pointer argument that carries a value, possibly a
/// walked position, out of the loop.
///
/// The pointers refer into the loop being analysed and must not be used once that loop has been rewritten.
struct EscapeSlot {
    unsigned pos;                              ///< Position of the argument among the loop's inits.
    SmallPtrSet<OpOperand *, 8> leaves;        ///< The yield operands that are leaves of the escape tree.
    SmallPtrSet<Operation *, 8> interior;      ///< The tree's interior `scf.if` / `scf.index_switch` operations.
};

/// The module pass that rewrites list-walking `scf.while` loops to carry (node, idx) cursors, as the file comment
/// describes.
struct EcoListCursorPass
    : public PassWrapper<EcoListCursorPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoListCursorPass)

    StringRef getArgument() const override { return "eco-list-cursor"; }
    StringRef getDescription() const override {
        return "Rewrite list-walking scf.while loops to non-allocating "
               "(node, idx) cursors (chunked lists)";
    }

    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, LLVM::LLVMDialect,
                        scf::SCFDialect>();
    }

    /// Returns the `llvm.func` named `name` in `m`, first declaring it at the end of the module with result `res`
    /// and arguments `args` if there is none. An existing function is returned whatever its type.
    ///
    /// A declaration made here is not marked `gc-leaf-function`.
    LLVM::LLVMFuncOp ensureFn(ModuleOp m, StringRef name, Type res,
                              ArrayRef<Type> args) {
        if (auto f = m.lookupSymbol<LLVM::LLVMFuncOp>(name))
            return f;
        OpBuilder b(m.getContext());
        b.setInsertionPointToEnd(m.getBody());
        auto ft = LLVM::LLVMFunctionType::get(res, args);
        return LLVM::LLVMFuncOp::create(b, m.getLoc(), name, ft);
    }

    /// Rewrites each loop in the module that has an accepted walk, in module order, inner loops before the loops that
    /// contain them.
    void runOnOperation() override {
        ModuleOp m = getOperation();
        if (!m.lookupSymbol<LLVM::LLVMFuncOp>(kTailMarker))
            return;

        bool debug = std::getenv("ECO_LIST_CURSOR_DEBUG") != nullptr;
        unsigned whiles = 0, rewritten = 0;
        dbg = debug;
        traceFn = std::getenv("ECO_LIST_CURSOR_TRACE");
        if (traceFn && !*traceFn)
            traceFn = nullptr;
        declsMade = false;

        // Only the search for loops runs in parallel. Each top-level op has a list of its own, so joining the lists
        // gives module order whatever the threads did. Analysis and rewriting are serial.
        SmallVector<Operation *> tops;
        for (Operation &op : *m.getBody())
            if (op.getNumRegions() && !op.getRegion(0).empty())
                tops.push_back(&op);
        std::vector<SmallVector<scf::WhileOp, 0>> perTop(tops.size());
        eco::forEachChunk(&getContext(), tops.size(),
                          [&](size_t lo, size_t hi) {
                              for (size_t i = lo; i < hi; ++i)
                                  tops[i]->walk([&](scf::WhileOp w) {
                                      perTop[i].push_back(w);
                                  });
                          });
        SmallVector<scf::WhileOp, 32> loops;
        for (auto &v : perTop)
            loops.append(v.begin(), v.end());

        for (scf::WhileOp w : loops) {
            whiles++;
            SmallVector<WalkArg, 2> walks;
            SmallVector<EscapeSlot, 2> escapes;
            analyze(w, walks, escapes);
            if (!walks.empty()) {
                rewrite(m, w, walks, escapes);
                rewritten++;
            }
        }
        if (debug) {
            fprintf(stderr,
                    "[eco-list-cursor] whiles=%u rewritten=%u ptrArgs=%u "
                    "condFwd=%u badUse=%u noStep=%u treeFail=%u\n",
                    whiles, rewritten, cPtrArgs, cCondFwd, cBadUse, cNoStep,
                    cTreeFail);
            fprintf(stderr, "[eco-list-cursor] escapes=%u posViews=%u\n", cEscapes, cPosViews);
            std::map<std::string, unsigned> hist;
            for (Operation *op : badUseOps)
                hist[op->getName().getStringRef().str()]++;
            for (auto &kv : hist)
                fprintf(stderr, "[eco-list-cursor] bad-use %-28s %u\n",
                        kv.first.c_str(), kv.second);
        }
    }

    bool dbg = false;       ///< Whether `ECO_LIST_CURSOR_DEBUG` is set, so that rejected uses are recorded.
    /// The value of `ECO_LIST_CURSOR_TRACE`, a substring of the names of the functions to trace, or null for no trace.
    /// `runOnOperation` sets it. It points into the process's environment.
    const char *traceFn = nullptr;
    /// Whether this run has declared the cursor markers and `eco_list_pos_view`. They are declared once, at the first
    /// rewrite, so that the module is not searched for them again at every loop.
    bool declsMade = false;

    // Counts for `ECO_LIST_CURSOR_DEBUG`. They are not reset between runs of one pass object. The first five count
    // heap-pointer loop arguments: all of them, then those rejected because the condition does not forward them, for a
    // use of another kind, for having no step, and for an invalid step tree or tail use. The last two count the escape
    // slots carried by rewritten loops and the calls of `eco_list_pos_view` inserted.
    unsigned cPtrArgs = 0, cCondFwd = 0, cBadUse = 0, cNoStep = 0,
             cTreeFail = 0, cEscapes = 0, cPosViews = 0;
    /// For most of the arguments counted by `cBadUse`, the operation whose use of the argument was rejected, recorded
    /// only when `dbg` is set. The module owns these operations, and a later rewrite may erase one, which leaves its
    /// pointer dangling.
    SmallVector<Operation *, 16> badUseOps;
    std::map<std::string, unsigned> badCallees;   ///< Never written or read.

    /// Returns whether `v`, the value passed at the yield operand `slot`, is a valid step tree for the after-region
    /// argument `argP`, except that the other uses of its tail calls and the presence of a step are not checked. Adds
    /// the tree's leaves and operations to `wa`, which keeps the address of `slot` if `v` is a leaf. On failure `wa`
    /// may hold part of the tree.
    bool walkStep(Value v, Value argP, OpOperand &slot, WalkArg &wa) {
        if (v == argP) {
            wa.identSlots.insert(&slot);
            return true;
        }
        Operation *def = v.getDefiningOp();
        if (!def)
            return false;
        if (auto call = dyn_cast<LLVM::CallOp>(def)) {
            if (call.getCallee() && *call.getCallee() == kTailMarker &&
                call.getArgOperands().size() == 1 &&
                call.getArgOperands()[0] == argP) {
                // Its other uses can be judged only once the whole tree is known (`tailUsesOk`).
                if (!llvm::is_contained(wa.tailCalls, call))
                    wa.tailCalls.push_back(call);
                wa.tailSlots.insert(&slot);
                wa.treeOps.insert(call);
                wa.anyStep = true;
                return true;
            }
            return false;
        }
        if (isa<scf::IfOp, scf::IndexSwitchOp>(def)) {
            if (!v.hasOneUse())
                return false;
            wa.treeOps.insert(def);
            unsigned idx = cast<OpResult>(v).getResultNumber();
            for (Region &r : def->getRegions()) {
                if (!r.hasOneBlock())
                    return false;
                Operation *term = r.front().getTerminator();
                if (!isa<scf::YieldOp>(term) ||
                    term->getNumOperands() <= idx)
                    return false;
                if (!walkStep(term->getOperand(idx), argP,
                              term->getOpOperand(idx), wa))
                    return false;
            }
            return true;
        }
        return false;
    }

    /// Returns whether `use`, of a tail call's result, is a lookahead: a tag test or a head read.
    static bool isLookaheadUse(OpOperand &use) {
        auto c = dyn_cast<LLVM::CallOp>(use.getOwner());
        if (!c || !c.getCallee() || use.getOperandNumber() != 0 || c.getArgOperands().size() != 1 ||
            c.getNumResults() != 1)
            return false;
        StringRef callee = *c.getCallee();
        return isGetTagCallee(callee) || curMarkerFor(callee) != nullptr;
    }

    /// Returns whether every use of each tail call in `wa`'s step tree is a leaf of that tree or a lookahead.
    static bool tailUsesOk(const WalkArg &wa) {
        for (LLVM::CallOp tc : wa.tailCalls)
            for (OpOperand &u : tc->getResult(0).getUses())
                if (!wa.tailSlots.count(&u) && !isLookaheadUse(u))
                    return false;
        return true;
    }

    /// Adds to `es` the leaves and interior operations of the escape tree below `v`, the value passed at the yield
    /// operand `slot`, as the file comment defines it. `after` is the loop's after region. `es` keeps the address of
    /// `slot` if `v` is a leaf.
    void walkEscape(Value v, OpOperand &slot, Region &after, EscapeSlot &es) {
        Operation *def = v.getDefiningOp();
        if (def && isa<scf::IfOp, scf::IndexSwitchOp>(def) && v.hasOneUse() &&
            after.isAncestor(def->getParentRegion())) {
            unsigned idx = cast<OpResult>(v).getResultNumber();
            bool shaped = llvm::all_of(def->getRegions(), [&](Region &r) {
                return r.hasOneBlock() && isa<scf::YieldOp>(r.front().getTerminator()) &&
                       r.front().getTerminator()->getNumOperands() > idx;
            });
            if (shaped) {
                es.interior.insert(def);
                for (Region &r : def->getRegions()) {
                    Operation *term = r.front().getTerminator();
                    walkEscape(term->getOperand(idx), term->getOpOperand(idx), after, es);
                }
                return;
            }
        }
        es.leaves.insert(&slot);
    }

    /// Appends to `walks` each argument of `w` that can be walked with a cursor, and to `escapes` each escape slot that
    /// has one of them as a leaf, both in argument order. Also updates the debug counters and prints the trace. `w` is
    /// not changed. It must have at least as many results as inits.
    void analyze(scf::WhileOp w, SmallVectorImpl<WalkArg> &walks, SmallVectorImpl<EscapeSlot> &escapes) {
        auto condOp = w.getConditionOp();
        auto yieldOp = w.getYieldOp();
        unsigned n = w.getInits().size();

        std::string fnName;
        if (traceFn)
            if (auto sym = w->getParentOfType<SymbolOpInterface>())
                fnName = sym.getName().str();
        const bool tr = traceFn && fnName.find(traceFn) != std::string::npos;
        auto trace = [&](unsigned p, const char *why, Operation *op) {
            if (!tr)
                return;
            llvm::errs() << "[eco-list-cursor] " << fnName << " " << w.getLoc() << " arg " << p << ": " << why;
            if (op) {
                llvm::errs() << ": ";
                op->print(llvm::errs(), OpPrintingFlags().skipRegions().elideLargeElementsAttrs());
            }
            llvm::errs() << "\n";
        };

        // The escape candidates, and the candidate each of their leaves belongs to.
        SmallVector<EscapeSlot, 2> cands;
        DenseMap<OpOperand *, unsigned> escapeLeafOf;
        for (unsigned q = 0; q < n; ++q) {
            auto pt = dyn_cast<LLVM::LLVMPointerType>(w.getInits()[q].getType());
            if (!pt || pt.getAddressSpace() != 1)
                continue;
            Value beforeArg = w.getBefore().getArgument(q);
            Value afterArg = w.getAfterArguments()[q];
            if (condOp.getArgs()[q] != beforeArg || !beforeArg.hasOneUse())
                continue;
            EscapeSlot es;
            es.pos = q;
            walkEscape(yieldOp->getOperand(q), yieldOp->getOpOperand(q), w.getAfter(), es);
            bool onlyLeaves = llvm::all_of(afterArg.getUses(), [&](OpOperand &u) {
                return es.leaves.count(&u) != 0;
            });
            if (!onlyLeaves)
                continue;
            for (OpOperand *leaf : es.leaves)
                escapeLeafOf[leaf] = cands.size();
            cands.push_back(std::move(es));
        }

        for (unsigned p = 0; p < n; ++p) {
            Type t = w.getInits()[p].getType();
            auto pt = dyn_cast<LLVM::LLVMPointerType>(t);
            if (!pt || pt.getAddressSpace() != 1)
                continue;
            cPtrArgs++;

            Value beforeArg = w.getBefore().getArgument(p);
            Value afterArg = w.getAfterArguments()[p];
            if (condOp.getArgs()[p] != beforeArg) {
                cCondFwd++;
                trace(p, "condition does not forward it", condOp.getArgs()[p].getDefiningOp());
                continue;
            }

            WalkArg wa;
            wa.pos = p;

            if (!walkStep(yieldOp->getOperand(p), afterArg,
                          yieldOp->getOpOperand(p), wa)) {
                cTreeFail++;
                trace(p, "no step tree (yielded value)", yieldOp->getOperand(p).getDefiningOp());
                if (tr)
                    for (OpOperand &u : afterArg.getUses())
                        if (auto c = dyn_cast<LLVM::CallOp>(u.getOwner()))
                            if (c.getCallee() && *c.getCallee() == kTailMarker &&
                                !c.getResult().hasOneUse()) {
                                trace(p, "  tail call with uses", c);
                                for (OpOperand &tu : c.getResult().getUses())
                                    trace(p, "    used by", tu.getOwner());
                            }
                continue;
            }
            if (!wa.anyStep) {
                cNoStep++;
                trace(p, "no step", nullptr);
                continue;
            }
            if (!tailUsesOk(wa)) {
                cTreeFail++;
                for (LLVM::CallOp tc : wa.tailCalls)
                    for (OpOperand &u : tc->getResult(0).getUses())
                        if (!wa.tailSlots.count(&u) && !isLookaheadUse(u))
                            trace(p, "tail used other than as a leaf or lookahead", u.getOwner());
                continue;
            }

            bool ok = true;
            auto classify = [&](Value arg) {
                for (OpOperand &u : arg.getUses()) {
                    if (!ok)
                        return;
                    Operation *own = u.getOwner();
                    if (own == condOp.getOperation()) {
                        if (u.getOperandNumber() != p + 1)
                            ok = false;
                        continue;
                    }
                    if (wa.identSlots.count(&u))
                        continue;
                    if (auto it = escapeLeafOf.find(&u); it != escapeLeafOf.end()) {
                        wa.escapeSlots.push_back(it->second);
                        continue;
                    }
                    auto call = dyn_cast<LLVM::CallOp>(own);
                    if (call && llvm::is_contained(wa.tailCalls, call))
                        continue;
                    // Only in the after region, because `makeStep` steps from that region's index.
                    if (call && arg == afterArg && call.getCallee() && *call.getCallee() == kTailMarker &&
                        call.getArgOperands().size() == 1 && u.getOperandNumber() == 0 &&
                        llvm::all_of(call->getResult(0).getUses(),
                                     [](OpOperand &tu) { return isLookaheadUse(tu); })) {
                        if (!llvm::is_contained(wa.lookTails, call))
                            wa.lookTails.push_back(call);
                        continue;
                    }
                    if (!call || !call.getCallee() ||
                        u.getOperandNumber() != 0 ||
                        call.getArgOperands().size() != 1) {
                        if (dbg) badUseOps.push_back(own);
                        trace(p, "rejected use", own);
                        ok = false;
                        return;
                    }
                    StringRef callee = *call.getCallee();
                    if (isGetTagCallee(callee))
                        continue;
                    if (curMarkerFor(callee)) {
                        wa.headCalls.push_back(call);
                        continue;
                    }
                    if (dbg) badUseOps.push_back(own);
                    trace(p, "rejected call", own);
                    ok = false;
                    return;
                }
            };
            classify(beforeArg);
            if (ok)
                classify(afterArg);
            if (!ok) {
                cBadUse++;
                continue;
            }
            trace(p, "accepted", nullptr);
            walks.push_back(wa);
        }

        SmallVector<bool, 4> active(cands.size(), false);
        for (const WalkArg &wa : walks)
            for (unsigned c : wa.escapeSlots)
                active[c] = true;
        for (unsigned c = 0; c < cands.size(); ++c)
            if (active[c]) {
                escapes.push_back(std::move(cands[c]));
                cEscapes++;
            }
    }

    /// Replaces `w` with a loop that carries one i64 index per walk in `walks` and per escape slot in `escapes`, all
    /// starting at 0. Each walk's element reads, tag tests, tail calls and step tree, and the escape trees, are
    /// rewritten to use the cursor. A used result at a carried position is replaced by an `eco_list_pos_view` call
    /// after the loop. `w` is erased.
    ///
    /// `walks` and `escapes` must come from `analyze` on `w`, with `w` unchanged since. `w` must have as many results
    /// as inits, because the first index result is looked up at the position given by the number of inits, and uses of
    /// any further result would not be replaced.
    void rewrite(ModuleOp m, scf::WhileOp w, ArrayRef<WalkArg> walks,
                 ArrayRef<EscapeSlot> escapes) {
        MLIRContext *ctx = m.getContext();
        Location loc = w.getLoc();
        OpBuilder b(w);
        Type i64 = b.getI64Type();
        auto as1 = LLVM::LLVMPointerType::get(ctx, 1);

        if (!declsMade) {
            declsMade = true;
            ensureFn(m, kStepNode, as1, {as1, i64});
            ensureFn(m, kStepIdx, i64, {as1, i64});
            ensureFn(m, "__eco_list_cur_inline", as1, {as1, i64});
            ensureFn(m, "__eco_list_cur_i64_inline", i64, {as1, i64});
            ensureFn(m, "__eco_list_cur_f64_inline", b.getF64Type(),
                     {as1, i64});
            ensureFn(m, "__eco_list_cur_char_inline", eco::getEcoCharType(b.getContext()),
                     {as1, i64});
            ensureFn(m, kPosView, as1, {as1, i64});
            ensureFn(m, kCurTag, b.getI32Type(), {as1});
        }

        unsigned n = w.getInits().size();
        // The positions that get an index, walks first: index argument i belongs to position carried[i].
        SmallVector<unsigned, 4> carried;
        for (const WalkArg &wa : walks)
            carried.push_back(wa.pos);
        for (const EscapeSlot &es : escapes)
            carried.push_back(es.pos);
        unsigned k = carried.size();

        Value c0 = arith::ConstantOp::create(b, loc, b.getI64IntegerAttr(0));
        SmallVector<Value> inits(w.getInits().begin(), w.getInits().end());
        SmallVector<Type> resTys(w.getResultTypes().begin(),
                                 w.getResultTypes().end());
        for (unsigned i = 0; i < k; ++i) {
            inits.push_back(c0);
            resTys.push_back(i64);
        }

        auto nw = scf::WhileOp::create(b, loc, resTys, inits);
        nw.getBefore().takeBody(w.getBefore());
        nw.getAfter().takeBody(w.getAfter());
        SmallVector<Value, 4> beforeIdx, afterIdx;
        for (unsigned i = 0; i < k; ++i) {
            beforeIdx.push_back(
                nw.getBefore().front().addArgument(i64, loc));
            afterIdx.push_back(nw.getAfter().front().addArgument(i64, loc));
        }

        auto condOp = nw.getConditionOp();
        {
            OpBuilder cb(condOp);
            SmallVector<Value> args(condOp.getArgs().begin(),
                                    condOp.getArgs().end());
            for (unsigned i = 0; i < k; ++i)
                args.push_back(beforeIdx[i]);
            scf::ConditionOp::create(cb, condOp.getLoc(),
                                        condOp.getCondition(), args);
            condOp.erase();
        }

        // Element reads, each with the index argument of the region it is in.
        for (unsigned i = 0; i < walks.size(); ++i) {
            const WalkArg &wa = walks[i];
            Value beforeArg = nw.getBefore().getArgument(wa.pos);
            Value afterArg = nw.getAfterArguments()[wa.pos];
            for (LLVM::CallOp hc : wa.headCalls) {
                bool inAfter =
                    nw.getAfter().isAncestor(hc->getParentRegion()) ||
                    hc->getParentRegion() == &nw.getAfter();
                Value node = inAfter ? afterArg : beforeArg;
                Value idx = inAfter ? afterIdx[i] : beforeIdx[i];
                OpBuilder hb(hc);
                auto cur = LLVM::CallOp::create(hb,
                    hc.getLoc(), TypeRange{hc->getResult(0).getType()},
                    SymbolRefAttr::get(ctx, curMarkerFor(*hc.getCallee())),
                    ValueRange{node, idx});
                hc->getResult(0).replaceAllUsesWith(cur->getResult(0));
                hc->erase();
            }
        }

        for (const WalkArg &wa : walks)
            for (Value arg : {nw.getBefore().getArgument(wa.pos), nw.getAfterArguments()[wa.pos]})
                for (OpOperand &use : llvm::make_early_inc_range(arg.getUses())) {
                    auto tc = dyn_cast<LLVM::CallOp>(use.getOwner());
                    if (!tc || !tc.getCallee() || !isGetTagCallee(*tc.getCallee()) || tc.getNumResults() != 1)
                        continue;
                    OpBuilder tb(tc);
                    auto nt = LLVM::CallOp::create(tb, tc.getLoc(), TypeRange{tc->getResult(0).getType()},
                                                   SymbolRefAttr::get(ctx, kCurTag), ValueRange{arg});
                    tc->getResult(0).replaceAllUsesWith(nt->getResult(0));
                    tc->erase();
                }

        // The index argument that goes with each carried after-region argument.
        DenseMap<Value, Value> argIdx;
        for (unsigned i = 0; i < k; ++i)
            argIdx[nw.getAfterArguments()[carried[i]]] = afterIdx[i];

        // The step pair of each tail call. `makeStep` creates it at the call's place and rewrites the call's lookahead
        // uses. The leaf uses are rewritten with the trees below, and only then is the call erased.
        DenseMap<Operation *, std::pair<Value, Value>> stepOf;
        auto makeStep = [&](LLVM::CallOp call) {
            Value node = call.getArgOperands()[0];
            Value cur = argIdx.lookup(node);
            OpBuilder cb(call);
            auto sn = LLVM::CallOp::create(cb, call.getLoc(), TypeRange{as1},
                                           SymbolRefAttr::get(ctx, kStepNode), ValueRange{node, cur});
            auto si = LLVM::CallOp::create(cb, call.getLoc(), TypeRange{i64},
                                           SymbolRefAttr::get(ctx, kStepIdx), ValueRange{node, cur});
            Value snv = sn->getResult(0), siv = si->getResult(0);
            for (OpOperand &u : llvm::make_early_inc_range(call->getResult(0).getUses())) {
                if (!isLookaheadUse(u))
                    continue;
                auto lc = cast<LLVM::CallOp>(u.getOwner());
                OpBuilder lb(lc);
                StringRef callee = *lc.getCallee();
                Operation *nr;
                if (isGetTagCallee(callee))
                    nr = LLVM::CallOp::create(lb, lc.getLoc(), TypeRange{lc->getResult(0).getType()},
                                              SymbolRefAttr::get(ctx, kCurTag), ValueRange{snv});
                else
                    nr = LLVM::CallOp::create(lb, lc.getLoc(), TypeRange{lc->getResult(0).getType()},
                                              SymbolRefAttr::get(ctx, curMarkerFor(callee)), ValueRange{snv, siv});
                lc->getResult(0).replaceAllUsesWith(nr->getResult(0));
                lc->erase();
            }
            stepOf[call] = {snv, siv};
        };
        for (const WalkArg &wa : walks) {
            for (LLVM::CallOp tc : wa.tailCalls)
                makeStep(tc);
            for (LLVM::CallOp tc : wa.lookTails)
                makeStep(tc);
        }
        SmallPtrSet<Operation *, 16> tails, interior;
        for (const WalkArg &wa : walks) {
            for (LLVM::CallOp tc : wa.tailCalls)
                tails.insert(tc);
            for (Operation *op : wa.treeOps)
                if (!isa<LLVM::CallOp>(op))
                    interior.insert(op);
        }
        for (const EscapeSlot &es : escapes)
            interior.insert(es.interior.begin(), es.interior.end());

        // The results of each interior op that a tree uses, as an interior node or as a leaf. Each gets an index result
        // as well.
        auto yieldOp = nw.getYieldOp();
        DenseMap<Operation *, SmallVector<unsigned, 2>> needed;
        std::function<void(Value)> collect = [&](Value v) {
            Operation *def = v.getDefiningOp();
            if (!def || !interior.count(def))
                return;
            unsigned r = cast<OpResult>(v).getResultNumber();
            auto &rs = needed[def];
            if (llvm::is_contained(rs, r))
                return;
            rs.push_back(r);
            for (Region &reg : def->getRegions())
                collect(reg.front().getTerminator()->getOperand(r));
        };
        for (unsigned pos : carried)
            collect(yieldOp->getOperand(pos));

        // Inner ops before the ops whose regions yield their results.
        SmallVector<Operation *, 8> order;
        SmallPtrSet<Operation *, 8> seen;
        std::function<void(Operation *)> post = [&](Operation *op) {
            if (!seen.insert(op).second)
                return;
            for (unsigned r : needed.find(op)->second)
                for (Region &reg : op->getRegions()) {
                    Operation *d = reg.front().getTerminator()->getOperand(r).getDefiningOp();
                    if (d && needed.count(d))
                        post(d);
                }
            order.push_back(op);
        };
        for (unsigned pos : carried)
            if (Operation *d = yieldOp->getOperand(pos).getDefiningOp(); d && needed.count(d))
                post(d);

        // The index result of each result in `needed`, keyed by the rebuilt op and the result number.
        DenseMap<std::pair<Operation *, unsigned>, Value> idxOf;
        // Returns the (node, index) that replace `o`, an operand of the terminator `term` on a tree. A carried argument
        // has its own index, a tail call its step pair, and a rebuilt op's result its index result. Anything else is an
        // ordinary list value, at index 0.
        auto resolve = [&](Value o, Operation *term) -> std::pair<Value, Value> {
            if (Value idx = argIdx.lookup(o))
                return {o, idx};
            Operation *def = o.getDefiningOp();
            if (def && tails.count(def))
                return stepOf.find(def)->second;
            if (def)
                if (auto it = idxOf.find({def, cast<OpResult>(o).getResultNumber()}); it != idxOf.end())
                    return {o, it->second};
            OpBuilder zb(term);
            return {o, arith::ConstantOp::create(zb, term->getLoc(), zb.getI64IntegerAttr(0))};
        };

        // Each interior op is replaced by one with an added i64 result per needed result, in the order of `rs`.
        for (Operation *def : order) {
            SmallVector<unsigned, 2> rs = needed.find(def)->second;
            llvm::sort(rs);
            unsigned oldN = def->getNumResults();
            SmallVector<Type> newTys(def->getResultTypes().begin(),
                                     def->getResultTypes().end());
            newTys.append(rs.size(), i64);
            OpBuilder ob(def);
            Operation *nd = nullptr;
            if (auto ifOp = dyn_cast<scf::IfOp>(def)) {
                auto ni = scf::IfOp::create(ob, ifOp.getLoc(), newTys,
                                               ifOp.getCondition(),
                                               /*withElseRegion=*/true);
                ni.getThenRegion().takeBody(ifOp.getThenRegion());
                ni.getElseRegion().takeBody(ifOp.getElseRegion());
                nd = ni;
            } else {
                auto sw = cast<scf::IndexSwitchOp>(def);
                auto ns = scf::IndexSwitchOp::create(ob,
                    sw.getLoc(), newTys, sw.getArg(), sw.getCases(),
                    sw.getCases().size());
                ns.getDefaultRegion().takeBody(sw.getDefaultRegion());
                for (unsigned i = 0; i < sw.getCases().size(); ++i)
                    ns.getCaseRegions()[i].takeBody(sw.getCaseRegions()[i]);
                nd = ns;
            }
            for (Region &r : nd->getRegions()) {
                auto term = cast<scf::YieldOp>(r.front().getTerminator());
                SmallVector<Value> ops(term->getOperands().begin(),
                                       term->getOperands().end());
                for (unsigned rr : rs) {
                    auto pr = resolve(ops[rr], term);
                    ops[rr] = pr.first;
                    ops.push_back(pr.second);
                }
                OpBuilder yb(term);
                scf::YieldOp::create(yb, term.getLoc(), ops);
                term.erase();
            }
            for (unsigned i = 0; i < oldN; ++i)
                def->getResult(i).replaceAllUsesWith(nd->getResult(i));
            for (unsigned j = 0; j < rs.size(); ++j)
                idxOf[{nd, rs[j]}] = nd->getResult(oldN + j);
            def->erase();
        }

        SmallVector<Value> yields(yieldOp.getOperands().begin(),
                                  yieldOp.getOperands().end());
        for (unsigned i = 0; i < k; ++i) {
            auto pr = resolve(yields[carried[i]], yieldOp);
            yields[carried[i]] = pr.first;
            yields.push_back(pr.second);
        }
        {
            OpBuilder yb(yieldOp);
            scf::YieldOp::create(yb, yieldOp.getLoc(), yields);
            yieldOp.erase();
        }
        // The leaf uses were in the terminators replaced above, and `makeStep` rewrote the lookahead uses.
        for (auto &kv : stepOf) {
            kv.first->getResult(0).replaceAllUsesWith(kv.second.first);
            kv.first->erase();
        }

        OpBuilder rb(w);
        rb.setInsertionPointAfter(nw);
        for (unsigned p = 0; p < n; ++p) {
            Value oldRes = w.getResult(p);
            Value newRes = nw.getResult(p);
            auto it = llvm::find(carried, p);
            if (it != carried.end() && !oldRes.use_empty()) {
                Value idx = nw.getResult(n + static_cast<unsigned>(it - carried.begin()));
                auto pv = LLVM::CallOp::create(rb,
                    loc, TypeRange{as1}, SymbolRefAttr::get(ctx, kPosView),
                    ValueRange{newRes, idx});
                oldRes.replaceAllUsesWith(pv->getResult(0));
                cPosViews++;
            } else {
                oldRes.replaceAllUsesWith(newRes);
            }
        }
        w.erase();
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoListCursorPass() {
    return std::make_unique<EcoListCursorPass>();
}
