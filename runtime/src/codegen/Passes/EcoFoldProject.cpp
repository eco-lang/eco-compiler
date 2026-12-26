//===- EcoFoldProject.cpp - Fold eco.project.*/get_tag of eco.construct.* -===//
//
// An object that is built and taken apart in the same function need not exist. Reading a field of it can yield the
// operand that was stored, reading its tag can yield a constant, and once nothing reads the object its construction can
// be erased. This pass does that for each function, in three steps.
//
// Folding. The ops' own `fold()` hooks, in EcoOps.cpp, decide which projections and `eco.get_tag` ops have a known
// answer and under what conditions; reads of a list's head and tail are not folded by default. MLIR's usual way to
// apply such hooks is a canonicalizer pass, and the pipeline has none at this point, so this pass calls them itself,
// in one walk over the function.
//
// Threading joins. A fold needs the construct to be the direct definition of the operand. It is not when the object is
// built in the branches of an `scf.if` or `scf.index_switch`, called a join here, and read after it. When the join's
// result is only read by `eco.get_tag` and `eco.project.custom`, and the definition of the value each branch yields
// shows its tag and, for each field read, either the field or that there is none, the join is threaded: it yields the
// tag and those fields in place of the object. For example,
//
//   %m = scf.if %c { yield construct.custom(%x) {tag = 0} } else { yield constant Empty }
//   %t = get_tag %m    ...    %v = project.custom %m[0]
//
// becomes
//
//   %t, %v = scf.if %c { yield 0, %x } else { yield CONSTANT_TAG, 0 }
//
// `CONSTANT_TAG` stands for the tag that `eco.get_tag` gives for the Empty constant. The 0 yielded for `%v` is a
// placeholder, because the second branch's value has no field. The pass relies on the program projecting a field only
// after testing for a tag that has it, so a placeholder is never used. The placeholder of a boxed field is the Empty
// constant and not an undefined value, because the garbage collector may read it.
//
// Threading moves no allocation or call past another op. The branches go whole into the new join, which stands where
// the old one stood, and gain only constants. So it brings no op that may collect in between the allocation of a String
// and the writes that fill it, where a collection is not allowed.
//
// Erasing dead ops. Constructs whose reads are all gone, and closures that an earlier rewrite left without uses,
// would otherwise be lowered to allocations or runtime calls. An unused call of a CAF (a top-level constant, compiled
// to a function without parameters that is marked `eco.caf_memo` and caches its value in a slot) is erased too if the
// CAF is pure in the sense of `cafBodyPure`. MLIR would keep it, because a call without the attribute `eco.cse_safe`
// counts as having side effects, and it would stay a point where a collection may run. For a body that returns a
// value, erasing the call at most delays the first evaluation: a later call that finds the slot empty computes the
// value.
//
// The pass never merges two constructs. Making them one object could change the answer of `==`, as
// EcoPipeline.cpp explains where it turns CSE off.
//
// Each function is changed on its own, so chunks of functions are processed in parallel with `eco::forEachChunk`.
//
// Environment variables control the steps, and the function that reads each one describes it: `ECO_MLIR_FOLD`,
// `ECO_MLIR_FOLD_BLOCK_LOCAL`, `ECO_MLIR_THREAD_JOINS`, `ECO_MLIR_DCE` and `ECO_MLIR_DROP_CAF_CALLS` here, and
// `ECO_MLIR_FOLD_LIST`, which turns the list folds on, in EcoOps.cpp.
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

/// Returns whether the pass does anything at all: false only when `ECO_MLIR_FOLD` is exactly `0`. The variable is read
/// once per process.
bool foldEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_FOLD");
        if (!e || !*e)
            return true;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether `ECO_MLIR_FOLD` is `census`, which asks for the pass's totals on stderr. The variable is read on
/// every call.
bool foldCensus() {
    const char *e = ::getenv("ECO_MLIR_FOLD");
    return e && llvm::StringRef(e) == "census";
}

/// Returns whether folding is limited to ops whose operand is defined in their own block: true when
/// `ECO_MLIR_FOLD_BLOCK_LOCAL` is set to a non-empty value other than `0`. The variable is read on every call.
///
/// The limit does not apply to threading joins or to erasing dead ops.
bool blockLocalOnly() {
    const char *e = ::getenv("ECO_MLIR_FOLD_BLOCK_LOCAL");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// What the pass did to the functions of one chunk, for the census.
///
/// `folded` counts ops replaced by an existing value, and `tagFolded` those replaced by a new constant.
/// `skippedNonLocal` counts the ops that the block-local limit kept from being tried, whether or not they would have
/// folded. `deadErased` includes the calls in `cafCallsErased`, and counts an op erased together with its regions as
/// one. `joinThreaded` counts the results added to joins.
struct FoldCounts {
    unsigned cafCallsErased = 0;
    unsigned folded = 0, tagFolded = 0, skippedNonLocal = 0, deadErased = 0, joinThreaded = 0;
};

/// Returns whether dead ops, unused CAF calls included, are erased: false only when `ECO_MLIR_DCE` is exactly `0`. The
/// variable is read once per process.
bool dceEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_DCE");
        if (!e || !*e)
            return true;
        return !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether joins are threaded: false only when `ECO_MLIR_THREAD_JOINS` is exactly `0`. The variable is read
/// once per process.
bool threadJoinsEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_MLIR_THREAD_JOINS");
        return !(e && std::string_view(e) == "0");
    }();
    return on;
}

/// Returns the tag that `eco.get_tag` gives for `v`, or `std::nullopt` when the op that defines `v` does not show it.
///
/// The defining op must be an `eco.construct.custom`, an `eco.constant.null_cons` (a constructor without fields, held
/// as a constant that carries its index) or an `eco.constant`. The numbers for the last must agree with the code that
/// `expandGetTagMarkers` in EcoBackend.cpp generates to read a tag at run time.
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

/// Returns the operand stored in field `idx` of `v`, or a null value unless `v` is defined directly by an
/// `eco.construct.custom` that has such a field, of type `t`.
Value knownField(Value v, int64_t idx, Type t) {
    auto c = v.getDefiningOp<CustomConstructOp>();
    if (!c)
        return {};
    auto fields = c.getFields();
    if (idx < 0 || idx >= static_cast<int64_t>(fields.size()) || fields[idx].getType() != t)
        return {};
    return fields[idx];
}

/// Returns whether the op that defines `v` shows that `v` has no field `idx`: it is an `eco.constant`, an
/// `eco.constant.null_cons`, or an `eco.construct.custom` with at most `idx` fields.
bool knownNoField(Value v, int64_t idx) {
    if (v.getDefiningOp<eco::ConstantOp>() || v.getDefiningOp<ConstantNullConsOp>())
        return true;
    if (auto c = v.getDefiningOp<CustomConstructOp>())
        return idx >= static_cast<int64_t>(c.getFields().size());
    return false;
}

/// Creates, at `b`, a constant of type `t` to stand for a field that the program does not read: zero for an integer or
/// float type, and the Empty constant for `!eco.value`. Returns a null value, and creates nothing, for any other type.
Value placeholder(OpBuilder &b, Location loc, Type t) {
    if (auto it = dyn_cast<IntegerType>(t))
        return arith::ConstantOp::create(b, loc, b.getIntegerAttr(it, 0));
    if (auto ft = dyn_cast<FloatType>(t))
        return arith::ConstantOp::create(b, loc, b.getFloatAttr(ft, 0.0));
    if (isa<eco::ValueType>(t))
        return eco::ConstantOp::create(b, loc, t, ConstantKind::Empty);
    return {};
}

/// One thing that is read from a join's result, the tag or a field, which becomes a result of the threaded join.
///
/// Reads of the same field with different result types are separate `JoinUse`s.
struct JoinUse {
    int64_t field; ///< The field's index, or -1 for the tag.
    Type type;
    SmallVector<Operation *, 2> ops; ///< The reads, never null. `threadJoins` erases them when it threads the join.
};

/// Threads the joins of `func`, as the file comment describes, and adds the number of results it added to joins to
/// `c.joinThreaded`.
///
/// Each result of a join is considered separately, and one that does not qualify is kept as it is. A result that
/// another join yields does not qualify, because a yield is neither a tag read nor a projection. The objects that the
/// branches built stay in place, no longer used by the yield, for `eraseDeadOps`.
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

        // The index of each result to thread, with what is read from it.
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
            // Every branch must be able to supply every use. A field that is there but has another type, for example
            // because it belongs to another constructor, cannot be supplied, and gets no placeholder either.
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

        // The new join has the results that are kept, followed by one for each `JoinUse` in the order of `plan`. The
        // yields and the replacement of the reads below rely on that order.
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

/// The symbol names of the CAFs whose unused calls may be erased: those that `cafBodyPure` accepts, or none when
/// erasing them is switched off.
using PureCafs = llvm::DenseSet<StringAttr>;

/// Returns whether unused calls of pure CAFs are erased: false only when `ECO_MLIR_DROP_CAF_CALLS` is exactly `0`. The
/// variable is read once per process. With `ECO_MLIR_DCE=0` they are kept in any case.
bool dropCafCallsEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_MLIR_DROP_CAF_CALLS");
        return !(e && std::string_view(e) == "0");
    }();
    return on;
}

/// Returns whether no op in the body of `f` has a region and every op that is not a terminator could be erased if it
/// were unused, by MLIR's `wouldOpBeTriviallyDead`.
///
/// This is meant to accept only bodies that cannot log, crash or loop. A body with an ordinary call is refused; a call
/// marked `eco.cse_safe` is allowed, since it has no effects. Terminators are not examined, so a body that ends in
/// `eco.crash`, or that loops through branches between blocks, is accepted.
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

/// Returns whether `op` is a direct `eco.call`, without operands or uses, of a function in `pureCafs`.
bool isDeadCafCall(Operation *op, const PureCafs &pureCafs) {
    auto call = dyn_cast<eco::CallOp>(op);
    if (!call || !op->use_empty() || op->getNumOperands() != 0)
        return false;
    auto callee = call.getCalleeAttr();
    return callee && pureCafs.contains(callee.getAttr());
}

/// Erases the ops of `func` that are trivially dead (unused, and without side effects that prevent erasing), and the
/// unused calls of `pureCafs`, until none is left. Adds the numbers erased to `c`.
///
/// It works in rounds, because erasing an op can leave the ops that defined its operands without uses.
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
        // Erasing an op also erases the ops in its regions, so only the outermost dead ops are erased here.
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

/// Runs the pass's steps on `func`: folds its projections and `eco.get_tag` ops, then threads its joins and erases its
/// dead ops, unless those steps are turned off. Adds what was done to `c`.
///
/// It changes nothing outside `func`, so different functions may be processed on different threads if each thread has a
/// `c` of its own and none changes `pureCafs`.
void foldFunction(func::FuncOp func, FoldCounts &c, const PureCafs &pureCafs) {
    SmallVector<Operation *> dead;

    // The walk visits the ops of a block in order, so in a chain `%b = project(%a); %c = project(%b)` the uses of `%b`
    // have been replaced when `%c` is visited, and one walk folds the whole chain. The folded ops are erased after the
    // walk, so that it is not invalidated.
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
        // The hook of `eco.get_tag` returns the tag as an attribute, and leaves it to its caller to make a constant.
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

/// The `eco-fold-project` pass, which runs `foldFunction` on every function of the module that has a body.
///
/// It is a module pass, not one nested on functions, because it needs the bodies of the module's CAFs before it changes
/// any function, and because it divides the functions into parallel chunks itself.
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
        // Filled before the chunks start and only read by them, so they can share it. When a part of a program is lowered
        // alone, a CAF of another part is only declared, and `eco.caf_pure` on the declaration says what its body would.
        PureCafs pureCafs;
        if (dceEnabled() && dropCafCallsEnabled())
            for (func::FuncOp f : getOperation().getOps<func::FuncOp>())
                if (f.isExternal() ? f->hasAttr("eco.caf_pure") : f->hasAttr("eco.caf_memo") && cafBodyPure(f))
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

bool eco::isPureCafBody(func::FuncOp f) { return cafBodyPure(f); }

std::unique_ptr<Pass> eco::createEcoFoldProjectPass() {
    return std::make_unique<EcoFoldProjectPass>();
}
