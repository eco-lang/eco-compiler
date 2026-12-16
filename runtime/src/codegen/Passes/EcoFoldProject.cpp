//===- EcoFoldProject.cpp - Fold eco.project.*/get_tag of eco.construct.* -===//
//
// A field read of an object built in the same function can often be answered without reading the object: when
// the operand of `eco.project.*` (or of `eco.list.head`/`eco.list.tail`) is defined directly by an
// `eco.construct.*`, the result is the operand that was stored, and when the operand of `eco.get_tag` is defined
// directly by an `eco.construct.custom`, the result is that construct's constant tag. The ops' own `fold()` hooks in
// EcoOps.cpp decide each such fold and its conditions (equal SSA types; the list folds only with
// `ECO_MLIR_FOLD_LIST` set to a non-empty value other than `0`). This pass applies them.
//
// It exists because nothing else at its point in the pipeline would: MLIR's CSE does not call `fold()`, and no
// canonicalizer runs there. It is one walk over each function, in program order.
//
// A value result replaces every use of the folded op. An attribute result, the tag, is materialized as an
// `arith.constant` just before the folded op. Folded ops are erased only after the walk. Every change is confined to
// the function being folded, so functions are folded in parallel chunks with `eco::forEachChunk`.
//
// After folding it erases every op of the function that is trivially dead (MLIR's `isOpTriviallyDead`: no uses and
// no side effects, an allocation of its own result counting as none). Nothing else erases dead ops before the
// lowering: a construct whose projections were all folded (`case (a, b) of`), or a capture-free `eco.papCreate` left
// behind when a template that used it as its callback expanded (EcoSpanTemplate runs just before), would otherwise
// be lowered to an allocation or an `eco_intern_closure0` call (plans/native-perf-gaps-from-jvm-study.md P3.3).
// This is not CSE: no two ops are merged, so object identity (CSE's problem, EcoPipeline.cpp) is not touched.
//
// It also threads joins (P5.2): when a result of an `scf.if` or `scf.index_switch` is used only by `eco.get_tag` and
// `eco.project.custom`, and every branch yields a value whose tag is known where it is defined (an
// `eco.construct.custom`, or an `eco.constant`), each such use becomes an extra result of the join, computed in every
// branch from that branch's own value: the tag as a constant, a field as the construct's operand. A branch whose
// value has no such field (a `Nothing`) yields a placeholder of the field's type (zero, or the Empty constant for a
// boxed value, never `undef`, which the GC would trace); a projection is only reached under the tag that has the
// field. The joined value is then unused, and the construct in its branch dies with it, so a `Maybe` built in a
// branch and matched right after the join is never allocated. No op moves between regions, so no GC point is
// moved into a span-builder stretch (HEAP_034 N6). `ECO_MLIR_THREAD_JOINS` set to exactly `0` turns it off.
//
// The dead ops include an unused `eco.call` of a CAF (an `eco.caf_memo` thunk) whose body cannot log, crash or loop:
// one without regions whose every op but the return `wouldOpBeTriviallyDead` accepts (no call, no crash, nothing
// but allocation). Such a call left behind by a fused Bytes decoder (P5.3) would otherwise stay a GC point between
// the decoder's reads. Dropping it only defers the CAF's first evaluation: every read of its slot (`__eco_caf$`) is
// the guarded call site that EcoToLLVMGlobals builds, which computes the value when the slot is empty.
// `ECO_MLIR_DROP_CAF_CALLS` set to exactly `0` keeps them.
//
// Environment: `ECO_MLIR_FOLD` set to exactly `0` makes the pass do nothing, and set to `census` makes it print its
// totals to stderr. `ECO_MLIR_DCE` set to exactly `0` keeps the dead ops. `ECO_MLIR_FOLD_BLOCK_LOCAL` set to a non-empty value other than `0` limits folding to ops whose
// operand is defined in the same block.
//
//===----------------------------------------------------------------------===//

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoParallel.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Transforms/RegionUtils.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "../../allocator/Heap.hpp" // CONSTANT_TAG

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
#include <cstdlib>

using namespace mlir;
using namespace ::eco;

namespace {

// Returns whether the pass folds anything: false only when `ECO_MLIR_FOLD` is exactly `0`. The variable is read
// once per process.
bool foldEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_FOLD");
        if (!e || !*e)
            return true;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

// Returns whether `ECO_MLIR_FOLD` is `census`, which asks for the fold totals on stderr. Read on every call.
bool foldCensus() {
    const char *e = ::getenv("ECO_MLIR_FOLD");
    return e && llvm::StringRef(e) == "census";
}

// Returns whether folding is limited to ops whose operand is defined in their own block: true when
// `ECO_MLIR_FOLD_BLOCK_LOCAL` is set to a non-empty value other than `0`. Read on every call.
bool blockLocalOnly() {
    const char *e = ::getenv("ECO_MLIR_FOLD_BLOCK_LOCAL");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/**
 * The number of folds made, and of candidate ops skipped by the block-local limit, over the functions of one
 * chunk.
 */
struct FoldCounts {
    unsigned cafCallsErased = 0;
    unsigned folded = 0, tagFolded = 0, skippedNonLocal = 0, deadErased = 0, joinThreaded = 0;
};

// Returns whether dead ops are erased after folding: false only when `ECO_MLIR_DCE` is exactly `0`. Read once.
bool dceEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_DCE");
        if (!e || !*e)
            return true;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

// Erases the trivially dead ops of `func` until none is left, and adds their number to `c`. Each round collects
// the dead ops in post-order (an op inside a region before the op that holds it) and erases them in that order; an
// op whose only users were erased becomes dead for the next round.
// Returns whether joins are threaded: false only when `ECO_MLIR_THREAD_JOINS` is exactly `0`. Read once.
bool threadJoinsEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_MLIR_THREAD_JOINS");
        return !(e && std::string_view(e) == "0");
    }();
    return on;
}

// Returns the tag `eco.get_tag` reads from `v` when its definition shows it: a construct's constructor index, a
// null-cons constant's declaration index, or an embedded constant's (False 0, True 1, Empty CONSTANT_TAG), as the
// inline get_tag lowering (`expandGetTagMarkers`, EcoBackend.cpp) reads them.
std::optional<int64_t> knownTag(Value v) {
    if (auto c = v.getDefiningOp<CustomConstructOp>())
        return static_cast<int64_t>(c.getTag());
    if (auto n = v.getDefiningOp<ConstantNullConsOp>())
        return static_cast<int64_t>(n.getTag());
    if (auto k = v.getDefiningOp<eco::ConstantOp>()) {
        switch (k.getKind()) {
        case ConstantKind::False: return 0;
        case ConstantKind::True: return 1;
        case ConstantKind::Empty: return CONSTANT_TAG;
        }
    }
    return std::nullopt;
}

// Returns field `idx` of `v` when `v` is a construct with such a field of type `t`, else null.
Value knownField(Value v, int64_t idx, Type t) {
    auto c = v.getDefiningOp<CustomConstructOp>();
    if (!c)
        return {};
    auto fields = c.getFields();
    if (idx < 0 || idx >= static_cast<int64_t>(fields.size()) || fields[idx].getType() != t)
        return {};
    return fields[idx];
}

// Returns whether `v` is known to have no field `idx`: an embedded constant, or a construct with fewer fields. A
// projection of such a field is never reached in that branch.
bool knownNoField(Value v, int64_t idx) {
    if (v.getDefiningOp<eco::ConstantOp>() || v.getDefiningOp<ConstantNullConsOp>())
        return true;
    if (auto c = v.getDefiningOp<CustomConstructOp>())
        return idx >= static_cast<int64_t>(c.getFields().size());
    return false;
}

// Returns a value of type `t` for a branch that never reads it, built at `b`: zero of an integer or float type, the
// Empty constant of a boxed one; null for any other type.
Value placeholder(OpBuilder &b, Location loc, Type t) {
    if (auto it = dyn_cast<IntegerType>(t))
        return arith::ConstantOp::create(b, loc, b.getIntegerAttr(it, 0));
    if (auto ft = dyn_cast<FloatType>(t))
        return arith::ConstantOp::create(b, loc, b.getFloatAttr(ft, 0.0));
    if (isa<eco::ValueType>(t))
        return eco::ConstantOp::create(b, loc, t, ConstantKind::Empty);
    return {};
}

// One use of a joined value that becomes an extra join result: the tag (field -1) or field `field` of type `type`,
// and the ops it replaces.
struct JoinUse {
    int64_t field;
    Type type;
    SmallVector<Operation *, 2> ops;
};

// Threads the joins of `func` (see the file comment) and adds the number of join results threaded to `c`.
void threadJoins(func::FuncOp func, FoldCounts &c) {
    SmallVector<Operation *> joins;
    func.walk([&](Operation *op) {
        if (isa<scf::IfOp, scf::IndexSwitchOp>(op) && op->getNumResults() > 0)
            joins.push_back(op);
    });
    for (Operation *join : joins) {
        SmallVector<scf::YieldOp, 4> yields;
        for (Region &r : join->getRegions()) {
            if (r.empty())
                break;
            yields.push_back(cast<scf::YieldOp>(r.front().getTerminator()));
        }
        if (yields.size() != join->getNumRegions())
            continue;

        // For each result: the uses it threads, or none.
        SmallVector<std::pair<unsigned, SmallVector<JoinUse, 2>>, 2> plan;
        for (unsigned ri = 0; ri < join->getNumResults(); ++ri) {
            Value r = join->getResult(ri);
            if (r.use_empty() || !isa<eco::ValueType>(r.getType()))
                continue;
            SmallVector<JoinUse, 2> uses;
            bool ok = true;
            for (Operation *u : r.getUsers()) {
                int64_t field;
                if (isa<GetTagOp>(u))
                    field = -1;
                else if (auto p = dyn_cast<CustomProjectOp>(u))
                    field = static_cast<int64_t>(p.getFieldIndex());
                else {
                    ok = false;
                    break;
                }
                Type ty = u->getResult(0).getType();
                auto it = llvm::find_if(uses, [&](const JoinUse &ju) { return ju.field == field && ju.type == ty; });
                if (it == uses.end())
                    uses.push_back({field, ty, {u}});
                else
                    it->ops.push_back(u);
            }
            if (!ok || uses.empty())
                continue;
            // Every branch must give every use: its tag known, each field the construct's operand of the same
            // type, or a placeholder where the value has no such field. A field of another type (another
            // constructor's field at that index) is not threaded.
            for (scf::YieldOp y : yields) {
                Value v = y.getOperand(ri);
                if (!knownTag(v))
                    ok = false;
                for (const JoinUse &ju : uses)
                    if (ju.field >= 0 && !knownField(v, ju.field, ju.type) &&
                        !(knownNoField(v, ju.field) && isa<IntegerType, FloatType, eco::ValueType>(ju.type)))
                        ok = false;
            }
            if (ok)
                plan.push_back({ri, std::move(uses)});
        }
        if (plan.empty())
            continue;

        // The join again, without the threaded results (every use of each is threaded, so the values built for
        // them die) and with one more result per threaded use.
        llvm::SmallDenseSet<unsigned, 4> threaded;
        for (auto &pr : plan)
            threaded.insert(pr.first);
        SmallVector<Type> tys;
        SmallVector<int> newIndex(join->getNumResults(), -1);
        for (unsigned i = 0; i < join->getNumResults(); ++i)
            if (!threaded.count(i)) {
                newIndex[i] = static_cast<int>(tys.size());
                tys.push_back(join->getResult(i).getType());
            }
        const unsigned keptN = tys.size();
        for (auto &[ri, uses] : plan)
            for (const JoinUse &ju : uses)
                tys.push_back(ju.type);
        OpBuilder b(join);
        Operation *nj;
        if (auto ifOp = dyn_cast<scf::IfOp>(join)) {
            auto ni = scf::IfOp::create(b, ifOp.getLoc(), tys, ifOp.getCondition(), /*withElseRegion=*/true);
            ni.getThenRegion().takeBody(ifOp.getThenRegion());
            ni.getElseRegion().takeBody(ifOp.getElseRegion());
            nj = ni;
        } else {
            auto sw = cast<scf::IndexSwitchOp>(join);
            auto ns = scf::IndexSwitchOp::create(b, sw.getLoc(), tys, sw.getArg(), sw.getCases(), sw.getCases().size());
            ns.getDefaultRegion().takeBody(sw.getDefaultRegion());
            for (unsigned i = 0; i < sw.getCases().size(); ++i)
                ns.getCaseRegions()[i].takeBody(sw.getCaseRegions()[i]);
            nj = ns;
        }
        for (Region &reg : nj->getRegions()) {
            auto y = cast<scf::YieldOp>(reg.front().getTerminator());
            SmallVector<Value> ops;
            for (unsigned i = 0; i < y.getNumOperands(); ++i)
                if (!threaded.count(i))
                    ops.push_back(y.getOperand(i));
            OpBuilder yb(y);
            for (auto &[ri, uses] : plan) {
                Value v = y.getOperand(ri);
                for (const JoinUse &ju : uses) {
                    Value x;
                    if (ju.field < 0)
                        x = arith::ConstantOp::create(yb, y.getLoc(), yb.getIntegerAttr(ju.type, *knownTag(v)));
                    else if (!(x = knownField(v, ju.field, ju.type)))
                        x = placeholder(yb, y.getLoc(), ju.type);
                    ops.push_back(x);
                }
            }
            scf::YieldOp::create(yb, y.getLoc(), ops);
            y.erase();
        }
        for (unsigned i = 0; i < join->getNumResults(); ++i)
            if (newIndex[i] >= 0)
                join->getResult(i).replaceAllUsesWith(nj->getResult(newIndex[i]));
        unsigned k = keptN;
        for (auto &[ri, uses] : plan)
            for (JoinUse &ju : uses) {
                for (Operation *u : ju.ops) {
                    u->getResult(0).replaceAllUsesWith(nj->getResult(k));
                    u->erase();
                }
                ++k;
                ++c.joinThreaded;
            }
        join->erase();
    }
}

// The CAFs whose unused calls are dead (see the file comment), by symbol name.
using PureCafs = llvm::DenseSet<StringAttr>;

// Returns whether unused calls of pure CAFs are erased: false only when `ECO_MLIR_DROP_CAF_CALLS` is exactly `0`.
bool dropCafCallsEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_DROP_CAF_CALLS");
        return !(e && std::string_view(e) == "0");
    }();
    return on;
}

// Returns whether the body of the CAF `f` cannot log, crash or loop: no op has a region, and every op but the
// return would be trivially dead without uses.
bool cafBodyPure(func::FuncOp f) {
    bool pure = true;
    f.walk([&](Operation *op) {
        if (op == f.getOperation())
            return WalkResult::advance();
        if (op->getNumRegions() > 0 ||
            (!op->hasTrait<OpTrait::IsTerminator>() && !wouldOpBeTriviallyDead(op))) {
            pure = false;
            return WalkResult::interrupt();
        }
        return WalkResult::advance();
    });
    return pure;
}

// Returns whether `op` is an unused call of one of `pureCafs`.
bool isDeadCafCall(Operation *op, const PureCafs &pureCafs) {
    auto call = dyn_cast<eco::CallOp>(op);
    if (!call || !op->use_empty() || op->getNumOperands() != 0)
        return false;
    auto callee = call.getCalleeAttr();
    return callee && pureCafs.contains(callee.getAttr());
}

void eraseDeadOps(func::FuncOp func, FoldCounts &c, const PureCafs &pureCafs) {
    for (;;) {
        SmallVector<Operation *> dead;
        func.walk<WalkOrder::PostOrder>([&](Operation *op) {
            if (op != func.getOperation() && !op->hasTrait<OpTrait::IsTerminator>() && isOpTriviallyDead(op))
                dead.push_back(op);
            else if (isDeadCafCall(op, pureCafs)) {
                dead.push_back(op);
                ++c.cafCallsErased;
            }
        });
        if (dead.empty())
            return;
        // An op nested in a dead region-holding op is erased with it: erase only the outermost dead ops.
        llvm::SmallPtrSet<Operation *, 16> deadSet(dead.begin(), dead.end());
        for (Operation *op : dead) {
            bool nested = false;
            for (Operation *p = op->getParentOp(); p && p != func.getOperation(); p = p->getParentOp())
                if (deadSet.count(p)) {
                    nested = true;
                    break;
                }
            if (!nested) {
                op->erase();
                ++c.deadErased;
            }
        }
    }
}

// Folds the projections, list heads and tails, and `eco.get_tag` ops in `func` whose `fold()` succeeds with one
// result, except those skipped by the block-local limit, and adds the folds and skips to `c`.
//
// Every change stays inside `func`: uses are replaced, folded ops are erased, and the only op created is an
// `arith.constant` in the folded op's block. An attribute result that is not a `TypedAttr` is not applied.
void foldFunction(func::FuncOp func, FoldCounts &c, const PureCafs &pureCafs) {
    SmallVector<Operation *> dead;

    // walk() visits ops in program order within a block, so in a chain
    // `%b = project(%a); %c = project(%b)` the uses of %b have already been
    // replaced when %c is visited, and the chain collapses in one walk.
    // Erasure is deferred so that the walk is not invalidated.
    func.walk([&](Operation *op) {
        if (!isa<CustomProjectOp, RecordProjectOp, Tuple2ProjectOp,
                 Tuple3ProjectOp, ListHeadOp, ListTailOp, GetTagOp>(op))
            return;
        if (blockLocalOnly()) {
            Operation *def = op->getOperand(0).getDefiningOp();
            if (!def || def->getBlock() != op->getBlock()) {
                ++c.skippedNonLocal;
                return;
            }
        }
        SmallVector<OpFoldResult, 1> results;
        if (failed(op->fold(results)) || results.size() != 1)
            return;
        if (auto v = dyn_cast_if_present<Value>(results[0])) {
            op->getResult(0).replaceAllUsesWith(v);
            dead.push_back(op);
            ++c.folded;
            return;
        }
        // A fold hook may not create ops, so an attribute result is
        // materialized here, as an arith.constant just before the op.
        if (auto attr = dyn_cast_if_present<Attribute>(results[0])) {
            auto typed = dyn_cast<TypedAttr>(attr);
            if (!typed)
                return;
            OpBuilder b(op);
            Value cst = arith::ConstantOp::create(b, op->getLoc(), typed);
            op->getResult(0).replaceAllUsesWith(cst);
            dead.push_back(op);
            ++c.tagFolded;
        }
    });

    for (Operation *op : dead)
        op->erase();
    if (threadJoinsEnabled())
        threadJoins(func, c);
    if (dceEnabled())
        eraseDeadOps(func, c, pureCafs);
}

/**
 * The `eco-fold-project` pass: a module pass that folds every function with a body, in parallel chunks.
 *
 * It is a module pass rather than one nested on functions so that the pass manager runs it once per module instead
 * of once per function.
 */
struct EcoFoldProjectPass
    : public PassWrapper<EcoFoldProjectPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoFoldProjectPass)

    StringRef getArgument() const override { return "eco-fold-project"; }
    StringRef getDescription() const override {
        return "Fold eco.project.*/eco.get_tag of a dominating "
               "eco.construct.* to the field operand / constant tag";
    }

    void runOnOperation() override {
        if (!foldEnabled())
            return;
        SmallVector<func::FuncOp> funcs;
        for (func::FuncOp f : getOperation().getOps<func::FuncOp>())
            if (!f.isExternal())
                funcs.push_back(f);

        std::atomic<uint64_t> folded{0}, tagFolded{0}, skippedNonLocal{0}, deadErased{0}, joinThreaded{0};
        std::atomic<uint64_t> cafCallsErased{0};
        // Read-only from here on, so the chunks share it.
        PureCafs pureCafs;
        if (dceEnabled() && dropCafCallsEnabled())
            for (func::FuncOp f : getOperation().getOps<func::FuncOp>())
                if (!f.isExternal() && f->hasAttr("eco.caf_memo") && cafBodyPure(f))
                    pureCafs.insert(f.getSymNameAttr());
        eco::forEachChunk(&getContext(), funcs.size(),
                          [&](size_t lo, size_t hi) {
                              FoldCounts c;
                              for (size_t i = lo; i < hi; ++i)
                                  foldFunction(funcs[i], c, pureCafs);
                              folded += c.folded;
                              tagFolded += c.tagFolded;
                              skippedNonLocal += c.skippedNonLocal;
                              deadErased += c.deadErased;
                              cafCallsErased += c.cafCallsErased;
                              joinThreaded += c.joinThreaded;
                          });

        if (foldCensus())
            llvm::errs() << "[eco-fold-project] total folded=" << folded.load()
                         << " tag_folded=" << tagFolded.load()
                         << " skipped_nonlocal=" << skippedNonLocal.load()
                         << " dead_erased=" << deadErased.load()
                         << " caf_calls_erased=" << cafCallsErased.load()
                         << " join_threaded=" << joinThreaded.load() << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoFoldProjectPass() {
    return std::make_unique<EcoFoldProjectPass>();
}
