//===- EcoListTemplate.cpp - Cons-accumulation loops to scratch chunks ----===//
//
// Building an Elm list one prepend at a time allocates one cons cell per
// element. This pass rewrites list builders of that kind, in programs compiled
// for chunked lists, so that they push each element onto the runtime's list
// scratch stack and build the whole list with one call at the end. That call
// can put runs of elements into one object, a chunk, instead of a cell each.
//
// The list scratch stack is a per-thread runtime stack of pending list
// elements. Its functions (`eco_scratch_mark`, `eco_scratch_push_boxed`,
// `eco_scratch_push_scalar`, `eco_scratch_finish`, `eco_scratch_finish_fwd`)
// are declared in `allocator/RuntimeExports.h`, which states what each does.
// A builder takes a mark, which is the depth of the stack, pushes elements,
// and finishes with the mark. What matters here is the order:
// `eco_scratch_finish` puts the entries in front of a given list in reverse
// push order, and `eco_scratch_finish_fwd` puts them in front of it in push
// order. Boxed entries are GC roots, so code between pushes may allocate. A
// builder nested inside another is balanced if its own mark and finish both
// run between two of the outer builder's pushes.
//
// A prepend is either `eco.construct.list` or a direct `eco.call` of
// `Elm_Kernel_List_cons` or its `_Int`, `_Float` and `_Char` variants. Both
// carry the head as operand 0 and the tail as operand 1. The element kind of
// a prepend is the slot kind of its head: 0 boxed (`!eco.value`), 1 Int
// (`i64`), 2 Float (`f64`), 3 Char (`i32`). A head of kind 1 to 3 is pushed as
// a 64-bit pattern together with its kind.
//
// The pass does nothing unless some `func.func` in the module has the
// `eco.list_chunks` attribute. When one does, it considers every function in
// the module that has a body. It has two rewrites, called Phase 1 and Phase 2
// in the code:
//
// - Phase 1 rewrites `scf.while` loops that have a cons-accumulator: an
//   iteration argument that every path through the loop body either passes
//   on unchanged or extends with prepends, possibly through the results of
//   `scf.if`, `scf.index_switch` or `eco.case`. Each prepend becomes a push
//   at the same place, the accumulator is passed on unchanged, and
//   `eco_scratch_finish` after the loop builds the list in front of the
//   loop's initial value. Pushes run in the order the prepends ran, and the
//   finish reverses them, as prepending does. Some loops that this gives a
//   wrong result are not rejected (see `walkChain` and `tryRewrite`).
// - Phase 2 rewrites unwind-cons recursion: a function that returns a chain of
//   prepends which ends, on at least one path, at a call to the function
//   itself. The chain needs a prepend somewhere, not necessarily on that path.
//   Each prepend becomes a push. It has to run before the pushes for the rest
//   of the chain under it, and only when its path is taken. Neither is checked,
//   and for some functions the finished list has its elements in the wrong
//   order or has extra ones (see `walkUnwind`). The function returns what lies
//   under the prepends, and every call from outside the function is wrapped in
//   a mark and an `eco_scratch_finish_fwd`.
//
// `eco.list.map` and the other list ops that take a callback are not handled
// here. The pass from `createEcoSpanTemplatePass` expands them.
//
// The pass declares the runtime functions its rewrites call as private kernel
// functions. Two read-only scans run in parallel through `eco::forEachChunk`;
// every rewrite runs on the calling thread. When `ECO_LIST_TEMPLATE_DEBUG` is
// set to any value, the pass prints to stderr how many candidates each phase
// rewrote and why it rejected others.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/BuiltinOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoParallel.h"
#include "EcoSymbolGraph.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringSwitch.h"
#include <cstdlib>
#include <map>
#include <string>

using namespace mlir;
using namespace ::eco;

namespace {

/// The runtime function that returns the current scratch-stack mark.
constexpr const char *kMarkFn = "eco_scratch_mark";
/// The runtime function that pushes one boxed element.
constexpr const char *kPushBoxedFn = "eco_scratch_push_boxed";
/// The runtime function that pushes one scalar element as its 64-bit pattern and element kind.
constexpr const char *kPushScalarFn = "eco_scratch_push_scalar";
/// The runtime function that builds the entries above a mark, in reverse push order, in front of a tail.
constexpr const char *kFinishFn = "eco_scratch_finish";
/// The runtime function that builds the entries above a mark, in push order, in front of a rest.
constexpr const char *kFinishFwdFn = "eco_scratch_finish_fwd";

/// Counts of what Phase 1 examined and rewrote, and of the reasons it rejected
/// candidates, printed when `ECO_LIST_TEMPLATE_DEBUG` is set.
///
/// `whiles` and `rewritten` count loops. `valueArgs` counts the `!eco.value`
/// iteration arguments examined, and the reasons from `beforeFwd` to `kinds`
/// each count such arguments.
struct BailStats {
    unsigned whiles = 0, valueArgs = 0, beforeFwd = 0, beforeUses = 0,
             chainFail = 0, chainEmpty = 0, baseUses = 0, kinds = 0,
             rewritten = 0;
    // Reasons `walkChain` rejected a chain.
    unsigned wcBlockArg = 0, wcConsUses = 0, wcHeadTy = 0,
             wcRegionShape = 0, wcMultiUse = 0, wcOtherOp = 0;
    /// Prints the counts to stderr.
    void dump() {
        fprintf(stderr,
                "[eco-list-template] whiles=%u valueArgs=%u bail{beforeFwd=%u "
                "beforeUses=%u chainFail=%u chainEmpty=%u baseUses=%u "
                "kinds=%u} rewritten=%u\n"
                "[eco-list-template] walkChain{blockArg=%u consUses=%u "
                "headTy=%u regionShape=%u multiUse=%u "
                "otherOp=%u}\n",
                whiles, valueArgs, beforeFwd, beforeUses, chainFail,
                chainEmpty, baseUses, kinds, rewritten, wcBlockArg,
                wcConsUses, wcHeadTy, wcRegionShape, wcMultiUse,
                wcOtherOp);
    }
};

/// Counts of functions Phase 2 considered and the reasons it rejected them,
/// printed when `ECO_LIST_TEMPLATE_DEBUG` is set.
///
/// The pass keeps two: one over every function with a body, and one over those
/// whose name contains `List_foldrHelper_$_`. Counting has no effect on the
/// output.
struct UnwindBailStats {
    unsigned seen = 0, multiBlock = 0, retShape = 0, walkFail = 0,
             noLinks = 0, noSelfCalls = 0, kindMix = 0, selfEscape = 0,
             domFail = 0, useShape = 0, noOuter = 0, ok = 0;
    /// Prints the counts to stderr, labelled with `what`, which must not be null.
    void tally(const char *what) {
        fprintf(stderr,
                "[eco-list-template] unwind-bail(%s) seen=%u ok=%u "
                "bail{multiBlock=%u retShape=%u walkFail=%u noLinks=%u "
                "noSelfCalls=%u kindMix=%u selfEscape=%u domFail=%u "
                "useShape=%u noOuter=%u}\n",
                what, seen, ok, multiBlock, retShape, walkFail, noLinks,
                noSelfCalls, kindMix, selfEscape, domFail, useShape, noOuter);
    }
};

/// One prepend found in a cons chain, with its element kind.
///
/// `op` points into the IR being rewritten and is valid until the rewrite
/// erases it.
struct ConsLink {
    Operation *op;
    int64_t kind;  // 2-bit element kind (0 boxed, 1 Int, 2 Float, 3 Char)
};

/// Returns the element kind of `op` if it is a direct call of
/// `Elm_Kernel_List_cons` or one of its typed variants with two operands and
/// one result, and -1 otherwise.
int64_t kernelConsKind(Operation *op) {
    auto call = dyn_cast<eco::CallOp>(op);
    if (!call)
        return -1;
    auto callee = call.getCalleeAttr();
    if (!callee || call->getNumOperands() != 2 ||
        call->getNumResults() != 1)
        return -1;
    return llvm::StringSwitch<int64_t>(callee.getValue())
        .Case("Elm_Kernel_List_cons", 0)
        .Case("Elm_Kernel_List_cons_Int", 1)
        .Case("Elm_Kernel_List_cons_Float", 2)
        .Case("Elm_Kernel_List_cons_Char", 3)
        .Default(-1);
}

/// The prepends found by `walkChain` and `walkChainQ` for one `scf.while`
/// iteration argument and its secondary slots (see `tryRewrite`), and whether
/// the walks accepted them.
///
/// The pointers into the IR are valid until the loop is rewritten.
struct Chain {
    SmallVector<ConsLink, 8> conses;
    // The operands through which the walks reached the base, which is the
    // argument's after-region block argument. The loop can be rewritten only
    // if every use of the base is one of these.
    SmallPtrSet<OpOperand *, 8> baseUses;
    // False once a walk has rejected the chain; later walks then do nothing.
    bool ok = true;
    // Where to count rejection reasons, or null when not counting.
    BailStats *bs = nullptr;
    llvm::SmallVector<Operation *, 4> otherOps;  // Operations that ended a walk, kept only when counting.
};

/// Follows `v` back towards `base` and records it in `ch` if `v` is `base`
/// with zero or more prepends in front, of which some may be conditional.
///
/// `slot` is the operand that consumes `v`. Each operand through which `base`
/// is reached is added to `ch.baseUses`, and each prepend to `ch.conses`. The
/// walk passes through a single-use result of `scf.if`, `scf.index_switch` or
/// `eco.case` by following the same result of every region's single-block
/// yield. Any other defining operation, a region of another shape, a block
/// argument other than `base`, a prepend whose result has more than one use, or
/// a head whose type does not match its element kind sets `ch.ok` to false.
/// `altBase`, when not null, is accepted wherever `base` is, and is not
/// recorded.
///
/// The walk does not check that a prepend is inside the region whose yield uses
/// it. A prepend placed before an `scf.if` and yielded by one branch is accepted,
/// and the push that replaces it runs whichever branch is taken. When another
/// branch is taken, the finished list has an element that it should not have.
void walkChain(Value v, Value base, OpOperand &slot, Chain &ch,
               Value altBase = nullptr) {
    if (!ch.ok)
        return;
    if (v == base) {
        ch.baseUses.insert(&slot);
        return;
    }
    // A secondary slot (see tryRewrite) may pass its own argument on unchanged.
    if (altBase && v == altBase)
        return;
    Operation *def = v.getDefiningOp();
    if (!def) {
        if (ch.bs) ch.bs->wcBlockArg++;
        ch.ok = false;
        return;
    }
    int64_t consKind = -1;
    if (auto c = dyn_cast<eco::ListConstructOp>(def)) {
        consKind = c.getHeadKind();
    } else {
        consKind = kernelConsKind(def);
    }
    if (consKind >= 0) {
        if (!def->getResult(0).hasOneUse()) {
            if (ch.bs) ch.bs->wcConsUses++;
            ch.ok = false;
            return;
        }
        Type ht = def->getOperand(0).getType();
        bool htOk = (consKind == 0 && isa<eco::ValueType>(ht)) ||
                    (consKind == 1 && ht.isInteger(64)) ||
                    (consKind == 2 && ht.isF64()) ||
                    (consKind == 3 && eco::isEcoCharType(ht));
        if (!htOk) {
            if (ch.bs) ch.bs->wcHeadTy++;
            ch.ok = false;
            return;
        }
        ch.conses.push_back(ConsLink{def, consKind});
        walkChain(def->getOperand(1), base, def->getOpOperand(1), ch,
                  altBase);
        return;
    }
    if (isa<scf::IfOp, scf::IndexSwitchOp, eco::CaseOp>(def)) {
        if (!v.hasOneUse()) {
            if (ch.bs) ch.bs->wcMultiUse++;
            ch.ok = false;
            return;
        }
        unsigned idx = cast<OpResult>(v).getResultNumber();
        for (Region &r : def->getRegions()) {
            if (!r.hasOneBlock()) {
                if (ch.bs) ch.bs->wcRegionShape++;
                ch.ok = false;
                return;
            }
            Operation *term = r.front().getTerminator();
            if (!isa<scf::YieldOp, eco::YieldOp>(term) ||
                term->getNumOperands() <= idx) {
                if (ch.bs) ch.bs->wcRegionShape++;
                ch.ok = false;
                return;
            }
            walkChain(term->getOperand(idx), base, term->getOpOperand(idx),
                      ch, altBase);
            if (!ch.ok)
                return;
        }
        return;
    }
    if (ch.bs) {
        ch.bs->wcOtherOp++;
        ch.otherOps.push_back(def);
    }
    ch.ok = false;
}

/// Walks a secondary slot of a loop (see `tryRewrite`), as `walkChain` does,
/// but taking account of the loop's done flag.
///
/// `vq` is the value yielded in the slot, `slotQ` the operand that yields it,
/// and `vd` the done flag yielded alongside it. Where `vd` is the constant
/// false, any value is accepted, and a direct yield of `base` is recorded in
/// `ch.baseUses`. The walk does not check that the next iteration leaves the
/// slot unread. If `base` is yielded there and the next iteration reads the
/// slot, it reads a list without the pushed elements. Where `vd` is the
/// constant true, or is not known, `vq` must be a chain of zero or more
/// prepends rooted at `base` or at `baseQ`, the slot's own after-region
/// argument. A constant there, such as an empty list returned on exit, rejects
/// the chain. Where `vq` and `vd` are results of the same `scf.if`,
/// `scf.index_switch` or `eco.case`, each region's yields are walked in turn.
void walkChainQ(Value vq, Value vd, Value base, Value baseQ,
                OpOperand &slotQ, Chain &ch) {
    if (!ch.ok)
        return;
    if (auto cst = vd.getDefiningOp<arith::ConstantOp>()) {
        bool isFalse = false, isBool = false;
        if (auto ba = dyn_cast<BoolAttr>(cst.getValue())) {
            isBool = true;
            isFalse = !ba.getValue();
        } else if (auto ia = dyn_cast<IntegerAttr>(cst.getValue())) {
            if (ia.getType().isInteger(1)) {
                isBool = true;
                isFalse = ia.getValue().isZero();
            }
        }
        if (isBool) {
            if (isFalse) {
                // Any value is accepted, but a direct yield of the base is a
                // use that the caller must find recorded.
                if (vq == base)
                    ch.baseUses.insert(&slotQ);
                return;
            }
            walkChain(vq, base, slotQ, ch, baseQ);
            return;
        }
    }
    Operation *dq = vq.getDefiningOp();
    Operation *dd = vd.getDefiningOp();
    if (dq && dq == dd &&
        isa<scf::IfOp, scf::IndexSwitchOp, eco::CaseOp>(dq)) {
        if (!vq.hasOneUse()) {
            ch.ok = false;
            return;
        }
        unsigned qi = cast<OpResult>(vq).getResultNumber();
        unsigned di = cast<OpResult>(vd).getResultNumber();
        for (Region &r : dq->getRegions()) {
            if (!r.hasOneBlock()) {
                ch.ok = false;
                return;
            }
            Operation *term = r.front().getTerminator();
            if (!isa<scf::YieldOp, eco::YieldOp>(term) ||
                term->getNumOperands() <= std::max(qi, di)) {
                ch.ok = false;
                return;
            }
            walkChainQ(term->getOperand(qi), term->getOperand(di), base,
                       baseQ, term->getOpOperand(qi), ch);
            if (!ch.ok)
                return;
        }
        return;
    }
    walkChain(vq, base, slotQ, ch, baseQ);
}

/// Adds a private declaration of `name` with type `ft` to the end of `m`,
/// marked as a kernel function with the given logical parameter and result
/// types, unless `m` already has a `func.func` of that name.
void ensureDecl(ModuleOp m, StringRef name, FunctionType ft,
                ArrayRef<StringRef> paramKinds,
                ArrayRef<StringRef> resultKinds) {
    if (m.lookupSymbol<func::FuncOp>(name))
        return;
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto f = func::FuncOp::create(b, m.getLoc(), name, ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
    f->setAttr("eco.logical_param_types", b.getStrArrayAttr(paramKinds));
    f->setAttr("eco.logical_result_types", b.getStrArrayAttr(resultKinds));
}

/// The `eco-list-template` pass: the two rewrites this file describes.
///
/// The data members are the Phase 2 symbol-use index and flags, which
/// `runOnOperation` resets at the start of Phase 2, and the debug lists, which
/// are never cleared.
struct EcoListTemplatePass
    : public PassWrapper<EcoListTemplatePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoListTemplatePass)

    StringRef getArgument() const override { return "eco-list-template"; }
    StringRef getDescription() const override {
        return "Rewrite cons-accumulation loops to scratch-stack chunk "
               "builds (chunked lists Tier B)";
    }

    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, func::FuncDialect,
                        scf::SCFDialect, eco::EcoDialect>();
    }

    explicit EcoListTemplatePass(eco::UnwindExchange *exchange = nullptr)
        : exchange(exchange) {}

    /// Where Phase 2 gets and leaves its facts when the module is a part of a
    /// program, or null when it is a whole one. Not owned.
    eco::UnwindExchange *exchange;

    void runOnOperation() override {
        ModuleOp m = getOperation();

        bool enabled = exchange && exchange->listChunks;
        for (auto f : m.getBody()->getOps<func::FuncOp>()) {
            if (f->hasAttr("eco.list_chunks")) {
                enabled = true;
                break;
            }
        }
        if (!enabled)
            return;

        bool declsMade = false;
        BailStats bs;
        bool debug = std::getenv("ECO_LIST_TEMPLATE_DEBUG") != nullptr;

        // Finds the functions that hold an scf.while, so that the serial walk
        // below visits only those, in module order.
        SmallVector<func::FuncOp> withWhile;
        {
            SmallVector<func::FuncOp> all;
            for (auto f : m.getBody()->getOps<func::FuncOp>())
                if (!f.getBody().empty())
                    all.push_back(f);
            std::vector<uint8_t> flags(all.size(), 0);
            eco::forEachChunk(m.getContext(), all.size(),
                              [&](size_t lo, size_t hi) {
                                  for (size_t i = lo; i < hi; ++i)
                                      all[i].walk([&](Operation *op) {
                                          if (isa<scf::WhileOp>(op))
                                              flags[i] |= 2;
                                      });
                              });
            for (size_t i = 0; i < all.size(); ++i) {
                if (flags[i])
                    withWhile.push_back(all[i]);
            }
        }
        // The walk is post-order, so the operations inside a loop have been
        // visited before a rewrite of that loop erases some of them.
        for (func::FuncOp f : withWhile)
            f.walk([&](scf::WhileOp w) {
                bs.whiles++;
                if (tryRewrite(m, w, declsMade, debug ? &bs : nullptr))
                    bs.rewritten++;
            });

        // Phase 2. The functions are listed first because a rewrite can add
        // declarations to the module.
        SmallVector<func::FuncOp, 64> fns;
        for (auto f : m.getBody()->getOps<func::FuncOp>())
            if (!f.getBody().empty())
                fns.push_back(f);
        unsigned unwindRewritten = 0;
        useIndexBuilt = useIndexFailed = finishFwdMade = false;
        useIndex.clear();
        UnwindBailStats ubAll, ubFoldrHelper;
        // Three steps, so that a part of a program can be rewritten alone when
        // the second is decided elsewhere: what a body allows, what the uses in
        // the whole program allow, and the rewrite.
        std::vector<UnwindCandidate> chosen;
        for (auto f : fns) {
            bool isFh =
                f.getSymName().contains("List_foldrHelper_$_");
            UnwindBailStats *all = debug ? &ubAll : nullptr;
            UnwindBailStats *fh = (debug && isFh) ? &ubFoldrHelper : nullptr;
            UnwindCandidate c;
            c.f = f;
            if (!analyseUnwindBody(c, all, fh))
                continue;
            if (!exchange) {
                if (decideUnwind(m, c, all, fh))
                    chosen.push_back(std::move(c));
            } else if (!exchange->apply) {
                exchange->candidates[f.getSymName()] = c.kind;
            } else if (exchange->chosen.contains(f.getSymName())) {
                chosen.push_back(std::move(c));
            }
        }
        if (exchange && !exchange->apply)
            noteUnwindUses(fns);
        // The calls, with their kinds. All bodies are rewritten before any call
        // is wrapped, so that the result does not depend on the order of the
        // functions.
        SmallVector<std::pair<eco::CallOp, int64_t>> sites;
        for (UnwindCandidate &c : chosen)
            for (eco::CallOp call : c.outerSites)
                sites.push_back({call, c.kind});
        if (exchange && exchange->apply && !exchange->chosen.empty())
            for (func::FuncOp f : fns)
                f.walk([&](eco::CallOp call) {
                    auto callee = call.getCalleeAttr();
                    if (!callee || callee.getValue() == f.getSymName())
                        return;
                    auto it = exchange->chosen.find(callee.getValue());
                    if (it != exchange->chosen.end())
                        sites.push_back({call, it->second});
                });
        if (!chosen.empty() || !sites.empty())
            declareUnwindFunctions(m, declsMade);
        for (UnwindCandidate &c : chosen) {
            rewriteUnwindBody(c);
            unwindRewritten++;
        }
        for (auto &[call, kind] : sites)
            wrapUnwindCall(call, kind);
        if (debug) {
            fprintf(stderr, "[eco-list-template] unwind rewritten=%u\n",
                    unwindRewritten);
            ubAll.tally("all");
            ubFoldrHelper.tally("foldrHelper");
        }

        if (debug) {
            bs.dump();
            std::map<std::string, unsigned> hist;
            for (Operation *op : debugOtherOps)
                hist[op->getName().getStringRef().str()]++;
            for (auto &kv : hist)
                fprintf(stderr, "[eco-list-template] breaker %-28s %u\n",
                        kv.first.c_str(), kv.second);
            std::map<std::string, unsigned> bhist;
            for (Operation *op : debugBaseUseOwners)
                bhist[op->getName().getStringRef().str()]++;
            for (auto &kv : bhist)
                fprintf(stderr, "[eco-list-template] base-use %-28s %u\n",
                        kv.first.c_str(), kv.second);
        }
    }

    /// The Phase 2 index: for each symbol, the operations that refer to it. It is
    /// built at most once per run, by the first `decideUnwind` call, and must not
    /// be read once a function has been rewritten, because the rewrite erases
    /// prepends that it points to.
    /// `useIndexFailed` is never set to true. `finishFwdMade` records that
    /// `eco_scratch_finish_fwd` has been declared.
    bool useIndexBuilt = false, useIndexFailed = false, finishFwdMade = false;
    llvm::DenseMap<StringAttr, SmallVector<Operation *, 2>> useIndex;

    /// Operations that ended a chain, and owners of unaccounted base uses, kept
    /// for the debug histograms. An entry of `debugBaseUseOwners` can be a
    /// prepend that a later rewrite in the same run erases. Neither list is
    /// cleared between runs, so entries from an earlier run may dangle too. The
    /// histograms read the entries without checking.
    llvm::SmallVector<Operation *, 16> debugOtherOps;
    llvm::SmallVector<Operation *, 16> debugBaseUseOwners;

    /// Rewrites the first cons-accumulator iteration argument of `w` that
    /// qualifies, and returns whether it rewrote one.
    ///
    /// An `!eco.value` argument qualifies when its before-region argument is
    /// used only to forward it through `scf.condition` in the same position,
    /// the value yielded for it is its after-region argument with zero or more
    /// prepends in front (see `walkChain`), every prepend found has the same
    /// element kind, and at least one is found. The prepends found include
    /// those in the secondary slots described next, so the argument's own chain
    /// may have none. A use of the after-region argument that is not part of
    /// the chain is allowed only where it is yielded, possibly through region
    /// results, into another position, which is then a secondary slot. The slot
    /// can be an ordinary argument of the loop, not only one that carries a
    /// result out of it. The before-region argument of such a slot must also be
    /// used only to forward it through `scf.condition` in the same position,
    /// and the slot is checked with `walkChainQ` against the loop's `i1`
    /// argument if there is exactly one, and with `walkChain` otherwise. Only
    /// one argument per loop is rewritten.
    ///
    /// Other uses of a secondary slot's after-region argument are not examined, so
    /// a loop whose body reads the slot is accepted. After the rewrite the
    /// accumulator argument holds the loop's initial value in every iteration, so
    /// a body that reads the accumulator through such a slot gets a list without
    /// the pushed elements.
    ///
    /// `declsMade` records whether the shared runtime declarations have been added.
    /// Counts go to `bs` when it is not null.
    bool tryRewrite(ModuleOp m, scf::WhileOp w, bool &declsMade,
                    BailStats *bs) {
        auto condOp = w.getConditionOp();
        auto yieldOp = w.getYieldOp();
        unsigned n = w.getInits().size();

        for (unsigned p = 0; p < n; ++p) {
            if (!isa<eco::ValueType>(w.getInits()[p].getType()))
                continue;
            if (bs) bs->valueArgs++;

            // The arguments of scf.condition start at operand 1. Operand 0 is
            // the i1 condition.
            Value beforeArg = w.getBefore().getArgument(p);
            if (condOp.getArgs()[p] != beforeArg) {
                if (bs) bs->beforeFwd++;
                continue;
            }
            bool beforeOk = true;
            for (OpOperand &u : beforeArg.getUses()) {
                if (u.getOwner() != condOp || u.getOperandNumber() != p + 1) {
                    beforeOk = false;
                    break;
                }
            }
            if (!beforeOk) {
                if (bs) bs->beforeUses++;
                continue;
            }

            Value base = w.getAfterArguments()[p];
            Chain ch;
            ch.bs = bs;
            walkChain(yieldOp->getOperand(p), base, yieldOp->getOpOperand(p),
                      ch);
            if (bs)
                for (Operation *op : ch.otherOps)
                    debugOtherOps.push_back(op);
            if (!ch.ok) {
                if (bs) bs->chainFail++;
                continue;
            }

            // A loop made from a tail-recursive function can carry a done flag
            // and a result slot: the iteration that ends the loop yields the
            // accumulated list into slot q, and the code after the loop reads
            // result q, not p. A base use yielded at any other position makes
            // that position a secondary slot, whether or not it is a result slot.
            SmallVector<unsigned, 2> qSlots;
            bool basesOk = true;
            for (OpOperand &u : base.getUses()) {
                if (ch.baseUses.count(&u))
                    continue;
                // Ascend from the use through single-use region results to the
                // yield operand of the loop that it feeds.
                OpOperand *cur = &u;
                int q = -1;
                while (true) {
                    Operation *own = cur->getOwner();
                    if (own == yieldOp.getOperation()) {
                        q = static_cast<int>(cur->getOperandNumber());
                        break;
                    }
                    if (isa<scf::YieldOp, eco::YieldOp>(own)) {
                        Operation *parent = own->getParentOp();
                        if (!isa<scf::IfOp, scf::IndexSwitchOp, eco::CaseOp>(
                                parent))
                            break;
                        unsigned idx = cur->getOperandNumber();
                        if (idx >= parent->getNumResults())
                            break;
                        Value r = parent->getResult(idx);
                        if (!r.hasOneUse())
                            break;
                        cur = &*r.getUses().begin();
                        continue;
                    }
                    break;
                }
                if (q >= 0 && static_cast<unsigned>(q) != p) {
                    if (!llvm::is_contained(qSlots, static_cast<unsigned>(q)))
                        qSlots.push_back(static_cast<unsigned>(q));
                    continue;
                }
                basesOk = false;
                if (bs) debugBaseUseOwners.push_back(u.getOwner());
                break;
            }
            if (!basesOk) {
                if (bs) bs->baseUses++;
                continue;
            }
            for (unsigned q : qSlots) {
                if (!ch.ok)
                    break;
                Value beforeArgQ = w.getBefore().getArgument(q);
                bool qFwd = condOp.getArgs()[q] == beforeArgQ;
                if (qFwd) {
                    for (OpOperand &u : beforeArgQ.getUses()) {
                        if (u.getOwner() != condOp ||
                            u.getOperandNumber() != q + 1) {
                            qFwd = false;
                            break;
                        }
                    }
                }
                if (!qFwd) {
                    ch.ok = false;
                    break;
                }
                // The done flag is taken to be the only i1 argument; -2 means
                // that there are several.
                int done = -1;
                for (unsigned i = 0; i < n; ++i) {
                    if (w.getInits()[i].getType().isInteger(1)) {
                        done = (done == -1) ? static_cast<int>(i) : -2;
                    }
                }
                if (done >= 0) {
                    walkChainQ(yieldOp->getOperand(q),
                               yieldOp->getOperand(static_cast<unsigned>(done)),
                               base, w.getAfterArguments()[q],
                               yieldOp->getOpOperand(q), ch);
                } else {
                    walkChain(yieldOp->getOperand(q), base,
                              yieldOp->getOpOperand(q), ch,
                              w.getAfterArguments()[q]);
                }
            }
            if (!ch.ok) {
                if (bs) bs->chainFail++;
                continue;
            }
            if (ch.conses.empty()) {
                if (bs) bs->chainEmpty++;
                continue;
            }
            // The secondary walks may have recorded the base uses that the
            // first check left open. Now every use must be recorded.
            for (OpOperand &u : base.getUses()) {
                if (!ch.baseUses.count(&u)) {
                    basesOk = false;
                    break;
                }
            }
            if (!basesOk) {
                if (bs) bs->baseUses++;
                continue;
            }

            int64_t kind = ch.conses.front().kind;
            bool kindsOk = true;
            for (auto &c : ch.conses) {
                if (c.kind != kind) {
                    kindsOk = false;
                    break;
                }
            }
            if (!kindsOk) {
                if (bs) bs->kinds++;
                continue;
            }

            rewrite(m, w, p, qSlots, ch, kind, declsMade);
            return true;  // Pushes of two accumulators would mix on the one scratch stack.
        }
        return false;
    }

    /// Rewrites argument `p` of `w` to use the scratch stack: a mark before the
    /// loop, a push in place of each prepend in `ch`, and an
    /// `eco_scratch_finish` of the loop's result `p` after it with element kind
    /// `kind`. Erases the prepends, which leaves the pointers in `ch.conses`
    /// dangling. Declares the shared runtime functions first unless `declsMade`
    /// is already true.
    ///
    /// Uses of result `p` and of each secondary slot in `qSlots` are replaced by
    /// the finished list. That is right only if the loop would have ended with the
    /// accumulated list in each of those slots. A loop that can end with a slot's
    /// initial value is not detected. Nor is a loop whose body reads a secondary
    /// slot. If the slot was given the accumulator, such a read gets a list without
    /// the pushed elements, whatever the results are replaced with.
    ///
    /// `ch` can hold prepends made onto a secondary slot's own argument. These
    /// become pushes too, so the list that replaces result `p` can gain
    /// elements that the loop did not put there.
    void rewrite(ModuleOp m, scf::WhileOp w, unsigned p,
                 ArrayRef<unsigned> qSlots, Chain &ch, int64_t kind,
                 bool &declsMade) {
        MLIRContext *ctx = m.getContext();
        OpBuilder b(w);
        Location loc = w.getLoc();
        Type i64 = b.getI64Type();
        Type value = eco::ValueType::get(ctx);

        if (!declsMade) {
            declsMade = true;
            ensureDecl(m, kMarkFn, FunctionType::get(ctx, {}, {i64}), {},
                       {"i64"});
            ensureDecl(m, kPushBoxedFn, FunctionType::get(ctx, {value}, {}),
                       {"value"}, {});
            ensureDecl(m, kPushScalarFn,
                       FunctionType::get(ctx, {i64, i64}, {}), {"i64", "i64"},
                       {});
            ensureDecl(m, kFinishFn,
                       FunctionType::get(ctx, {i64, value, i64}, {value}),
                       {"i64", "value", "i64"}, {"value"});
        }

        auto mark = eco::CallOp::create(b,
            loc, TypeRange{i64}, ValueRange{},
            FlatSymbolRefAttr::get(ctx, kMarkFn), nullptr, nullptr);

        for (auto &link : ch.conses) {
            Operation *c = link.op;
            OpBuilder cb(c);
            Location cl = c->getLoc();
            Value h = c->getOperand(0);
            if (isa<eco::ValueType>(h.getType())) {
                eco::CallOp::create(cb,
                    cl, TypeRange{}, ValueRange{h},
                    FlatSymbolRefAttr::get(ctx, kPushBoxedFn), nullptr,
                    nullptr);
            } else {
                Value bits = h;
                if (h.getType().isF64())
                    bits = arith::BitcastOp::create(cb, cl, i64, h);
                else if (eco::isEcoCharType(h.getType()))
                    bits = arith::ExtUIOp::create(cb, cl, i64, h);
                Value kc = arith::ConstantOp::create(cb,
                    cl, cb.getI64IntegerAttr(kind));
                eco::CallOp::create(cb,
                    cl, TypeRange{}, ValueRange{bits, kc},
                    FlatSymbolRefAttr::get(ctx, kPushScalarFn), nullptr,
                    nullptr);
            }
            c->getResult(0).replaceAllUsesWith(c->getOperand(1));
            c->erase();
        }

        b.setInsertionPointAfter(w);
        Value res = w.getResult(p);
        Value kc =
            arith::ConstantOp::create(b, loc, b.getI64IntegerAttr(kind));
        auto fin = eco::CallOp::create(b,
            loc, TypeRange{value}, ValueRange{mark.getResults()[0], res, kc},
            FlatSymbolRefAttr::get(ctx, kFinishFn), nullptr, nullptr);
        res.replaceAllUsesExcept(fin.getResults()[0], fin);
        // The loop no longer carries the list in the secondary slots either.
        for (unsigned q : qSlots)
            w.getResult(q).replaceAllUsesWith(fin.getResults()[0]);
    }

    //===------------------------------------------------------------------===//
    // Phase 2: unwind-cons recursion.
    //
    // A candidate is a single-block function whose return value is a chain of
    // prepends that ends, on each path, at either a call to the function itself
    // (the recursion) or any other value (the rest). The chain may pass through
    // the results of scf.if, scf.index_switch and eco.case.
    //
    // A push has to run before those of the recursion below it, so it cannot
    // always stay where the prepend was. It goes before the self-call for
    // prepends at the same level, and before the region operation for prepends
    // at a level that ends at one. If the pushes run in the order of descent,
    // finish_fwd after the outermost call builds entry[mark] :: ... ::
    // entry[top-1] :: rest. They need not run in that order when a self-call
    // or a prepend in a region's part of the chain was made before the region
    // operation (see walkUnwind).
    //===------------------------------------------------------------------===//

    /// One prepend in a Phase 2 chain and where its push goes.
    ///
    /// The pointers refer to the IR being rewritten. `cons` is valid until the
    /// rewrite erases it, and so is `pushAt` where it is a prepend.
    struct UnwindLink {
        Operation *cons;
        Operation *pushAt;  // The push goes just before this. Null until assigned.
        int64_t kind;
    };

    /// The prepends and self-calls found in a function's return chain by
    /// `walkUnwind`, and whether it accepted the chain.
    struct UnwindPlan {
        SmallVector<UnwindLink, 16> links;
        SmallVector<Operation *, 4> selfCalls;  // Only those that end the chain.
        bool ok = true;
    };

    /// Sets the push position of each prepend in `run` that has none to before
    /// `barrier`, then empties `run`.
    void setRunBarrier(SmallVectorImpl<Operation *> &run, Operation *barrier,
                       UnwindPlan &plan) {
        for (Operation *c : run) {
            for (auto &l : plan.links) {
                if (l.cons == c && !l.pushAt)
                    l.pushAt = barrier;
            }
        }
        run.clear();
    }

    /// Collects into `plan` the prepends and self-calls of the chain ending in
    /// `v`, inside a function named `selfName`, recursing into region results.
    ///
    /// A self-call ends the chain and must be single-use and not musttail. A
    /// region result ends this level and the walk continues into each region's
    /// yield. A block argument, a call of another function or any other
    /// operation is the rest. Prepends at one level get their push before the
    /// self-call or region operation that ends the level, or, when the level
    /// ends at the rest, before the outermost prepend. Sets `plan.ok` to false
    /// for a self-call that breaks that rule, a prepend or region result that
    /// does not have exactly one use, a head whose type does not match its
    /// element kind, and a region that is not a single block ending in a yield
    /// of the result.
    ///
    /// Like `walkChain`, it does not check that a prepend or a self-call is
    /// inside the region whose yield uses it. Two things can go wrong when one
    /// is not:
    ///
    /// - A self-call outside the region that yields its result runs whichever
    ///   region is taken. So do a region's pushes if the operation they go
    ///   before is outside that region. When another region is taken, what was
    ///   pushed this way stays on the scratch stack, and the finished list has
    ///   elements that it should not have.
    /// - A prepend onto the result of a region operation is pushed before that
    ///   operation. If a self-call or a prepend in a region's part of the chain
    ///   was made earlier still, its pushes run first, and the finished list
    ///   can have its elements in the wrong order. Examples are `let rest = f t
    ///   in h :: (if c then rest else [])` and `let r = k :: ys in h :: (if c
    ///   then r else f t)`, when the `let` value is computed before the `if`.
    void walkUnwind(Value v, StringRef selfName, UnwindPlan &plan) {
        SmallVector<Operation *, 8> run;  // The prepends of this level, outermost first.
        while (plan.ok) {
            Operation *def = v.getDefiningOp();
            if (!def)
                break;  // A block argument is the rest.
            int64_t ck = -1;
            if (auto c = dyn_cast<eco::ListConstructOp>(def)) {
                ck = c.getHeadKind();
            } else {
                ck = kernelConsKind(def);
            }
            if (ck >= 0) {
                if (!def->getResult(0).hasOneUse()) {
                    plan.ok = false;
                    return;
                }
                Type ht = def->getOperand(0).getType();
                bool htOk = (ck == 0 && isa<eco::ValueType>(ht)) ||
                            (ck == 1 && ht.isInteger(64)) ||
                            (ck == 2 && ht.isF64()) ||
                            (ck == 3 && eco::isEcoCharType(ht));
                if (!htOk) {
                    plan.ok = false;
                    return;
                }
                run.push_back(def);
                plan.links.push_back(UnwindLink{def, nullptr, ck});
                v = def->getOperand(1);
                continue;
            }
            if (auto call = dyn_cast<eco::CallOp>(def)) {
                auto callee = call.getCalleeAttr();
                if (callee && callee.getValue() == selfName) {
                    bool mt = call.getMusttail() && *call.getMusttail();
                    if (!def->getResult(0).hasOneUse() || mt) {
                        plan.ok = false;
                        return;
                    }
                    plan.selfCalls.push_back(def);
                    setRunBarrier(run, def, plan);
                    return;
                }
                break;  // The result of another call is the rest.
            }
            if (isa<scf::IfOp, scf::IndexSwitchOp, eco::CaseOp>(def)) {
                if (!v.hasOneUse()) {
                    plan.ok = false;
                    return;
                }
                unsigned idx = cast<OpResult>(v).getResultNumber();
                setRunBarrier(run, def, plan);
                for (Region &r : def->getRegions()) {
                    if (!r.hasOneBlock()) {
                        plan.ok = false;
                        return;
                    }
                    Operation *term = r.front().getTerminator();
                    if (!isa<scf::YieldOp, eco::YieldOp>(term) ||
                        term->getNumOperands() <= idx) {
                        plan.ok = false;
                        return;
                    }
                    walkUnwind(term->getOperand(idx), selfName, plan);
                    if (!plan.ok)
                        return;
                }
                return;
            }
            break;  // Any other value is the rest.
        }
        // The level ends at the rest, so its pushes go at its outermost prepend.
        if (plan.ok && !run.empty())
            setRunBarrier(run, run.front(), plan);
    }

    /// A function that Phase 2 may rewrite.
    struct UnwindCandidate {
        func::FuncOp f;
        /// The return chain of `f`.
        UnwindPlan plan;
        /// The element kind of every prepend in the chain.
        int64_t kind = 0;
        /// The calls of `f` from other functions. `decideUnwind` fills it.
        SmallVector<eco::CallOp, 8> outerSites;
    };

    /// Returns whether the body of `c.f` allows the Phase 2 rewrite, and fills
    /// `c.plan` and `c.kind`. Nothing outside the function is read.
    ///
    /// The body allows it when it is one block returning one `!eco.value`, the
    /// return chain (see `walkUnwind`) has at least one prepend and one
    /// self-call, every prepend has the same element kind and a push position,
    /// every self-call in the body ends the chain, and every head that an
    /// operation defines is defined by one that dominates the push position.
    ///
    /// Counts go to `all` and `fh` when they are not null.
    bool analyseUnwindBody(UnwindCandidate &c, UnwindBailStats *all,
                           UnwindBailStats *fh) {
        func::FuncOp f = c.f;
        UnwindPlan &plan = c.plan;
        // Adds one to the same counter of both.
        auto bump = [&](unsigned UnwindBailStats::*slot) {
            if (all)
                all->*slot += 1;
            if (fh)
                fh->*slot += 1;
        };
        bump(&UnwindBailStats::seen);

        if (!llvm::hasSingleElement(f.getBody())) {
            bump(&UnwindBailStats::multiBlock);
            return false;
        }
        Operation *term = f.getBody().front().getTerminator();
        if (!term || term->getNumOperands() != 1 ||
            !isa<eco::ValueType>(term->getOperand(0).getType())) {
            bump(&UnwindBailStats::retShape);
            return false;
        }
        if (!isa<eco::ReturnOp, func::ReturnOp>(term)) {
            bump(&UnwindBailStats::retShape);
            return false;
        }
        StringRef name = f.getSymName();

        walkUnwind(term->getOperand(0), name, plan);
        if (!plan.ok) {
            bump(&UnwindBailStats::walkFail);
            return false;
        }
        if (plan.links.empty()) {
            bump(&UnwindBailStats::noLinks);
            return false;
        }
        if (plan.selfCalls.empty()) {
            bump(&UnwindBailStats::noSelfCalls);
            return false;
        }

        const int64_t kind = c.kind = plan.links.front().kind;
        for (auto &l : plan.links)
            if (l.kind != kind || !l.pushAt) {
                bump(&UnwindBailStats::kindMix);
                return false;
            }

        // The result of any other self-call would lack the elements that the
        // callee now leaves on the scratch stack.
        unsigned selfCallsInBody = 0;
        f.walk([&](eco::CallOp c) {
            auto callee = c.getCalleeAttr();
            if (callee && callee.getValue() == name)
                selfCallsInBody++;
        });
        if (selfCallsInBody != plan.selfCalls.size()) {
            bump(&UnwindBailStats::selfEscape);
            return false;
        }

        DominanceInfo dom(f);
        for (auto &l : plan.links) {
            Value h = l.cons->getOperand(0);
            if (Operation *hd = h.getDefiningOp()) {
                if (!dom.properlyDominates(hd, l.pushAt)) {
                    bump(&UnwindBailStats::domFail);
                    return false;
                }
            }
        }

        return true;
    }

    /// Returns whether the uses of `c.f` in the whole module allow the Phase 2
    /// rewrite, and lists its calls from other functions in `c.outerSites`.
    ///
    /// Every operation that refers to the symbol must be a direct `eco.call` of
    /// it. At least one of these calls must be outside the function, and each of
    /// those must return one `!eco.value` and not be musttail. A function
    /// referred to in any other way, such as by a closure, is left alone. The
    /// visibility of the function is not tested, so callers outside the module
    /// are not considered.
    ///
    /// Counts go to `all` and `fh` when they are not null.
    bool decideUnwind(ModuleOp m, UnwindCandidate &c, UnwindBailStats *all,
                      UnwindBailStats *fh) {
        func::FuncOp f = c.f;
        StringRef name = f.getSymName();
        auto bump = [&](unsigned UnwindBailStats::*slot) {
            if (all)
                all->*slot += 1;
            if (fh)
                fh->*slot += 1;
        };
        // One index of every symbol's uses serves all candidates. No candidate is
        // rewritten before all have been decided.
        if (!useIndexBuilt) {
            useIndexBuilt = true;
            // Collected in parallel and merged in module order.
            SmallVector<Operation *> tops;
            for (Operation &op : *m.getBody())
                tops.push_back(&op);
            std::vector<std::vector<std::pair<StringAttr, Operation *>>> per(
                tops.size());
            eco::forEachChunk(
                m.getContext(), tops.size(), [&](size_t lo, size_t hi) {
                    for (size_t i = lo; i < hi; ++i)
                        tops[i]->walk([&](Operation *op) {
                            eco::symgraph::forEachSymbolRef(
                                op, [&](SymbolRefAttr r, bool) {
                                    per[i].push_back(
                                        {r.getRootReference(), op});
                                });
                        });
                });
            for (auto &v : per)
                for (auto &[sym, user] : v)
                    useIndex[sym].push_back(user);
        }
        if (useIndexFailed) {
            bump(&UnwindBailStats::useShape);
            return false;
        }
        auto usersIt = useIndex.find(f.getSymNameAttr());
        ArrayRef<Operation *> users;
        if (usersIt != useIndex.end())
            users = usersIt->second;
        for (Operation *user : users) {
            auto call = dyn_cast<eco::CallOp>(user);
            if (!call || !call.getCalleeAttr() ||
                call.getCalleeAttr().getValue() != name) {
                bump(&UnwindBailStats::useShape);
                return false;
            }
            if (call->getParentOfType<func::FuncOp>() == f)
                continue;  // A self-call, already checked against the chain.
            if (call.getMusttail() && *call.getMusttail()) {
                bump(&UnwindBailStats::useShape);
                return false;
            }
            if (call->getNumResults() != 1 ||
                !isa<eco::ValueType>(call->getResult(0).getType())) {
                bump(&UnwindBailStats::useShape);
                return false;
            }
            c.outerSites.push_back(call);
        }
        if (c.outerSites.empty()) {
            bump(&UnwindBailStats::noOuter);
            return false;  // Nothing outside the function calls it.
        }
        bump(&UnwindBailStats::ok);
        return true;
    }

    /// Fills `barred` and `called` of `exchange` from the uses in `fns`, by the
    /// rules of `decideUnwind`.
    void noteUnwindUses(ArrayRef<func::FuncOp> fns) {
        for (func::FuncOp f : fns)
            f.walk([&](Operation *op) {
                if (op == f.getOperation())
                    return;
                eco::symgraph::forEachSymbolRef(op, [&](SymbolRefAttr r, bool) {
                    StringRef name = r.getRootReference().getValue();
                    auto call = dyn_cast<eco::CallOp>(op);
                    if (!call || !call.getCalleeAttr() ||
                        call.getCalleeAttr().getValue() != name) {
                        exchange->barred.insert(name);
                        return;
                    }
                    if (name == f.getSymName())
                        return;
                    if ((call.getMusttail() && *call.getMusttail()) ||
                        call->getNumResults() != 1 ||
                        !isa<eco::ValueType>(call->getResult(0).getType()))
                        exchange->barred.insert(name);
                    else
                        exchange->called.insert(name);
                });
            });
    }

    /// Declares the runtime functions that the Phase 2 rewrite calls. `declsMade`
    /// records whether those shared with Phase 1 have been declared.
    void declareUnwindFunctions(ModuleOp m, bool &declsMade) {
        MLIRContext *ctx = m.getContext();
        Type i64 = IntegerType::get(ctx, 64);
        Type value = eco::ValueType::get(ctx);
        if (!declsMade) {
            declsMade = true;
            ensureDecl(m, kMarkFn, FunctionType::get(ctx, {}, {i64}), {},
                       {"i64"});
            ensureDecl(m, kPushBoxedFn, FunctionType::get(ctx, {value}, {}),
                       {"value"}, {});
            ensureDecl(m, kPushScalarFn,
                       FunctionType::get(ctx, {i64, i64}, {}), {"i64", "i64"},
                       {});
            ensureDecl(m, kFinishFn,
                       FunctionType::get(ctx, {i64, value, i64}, {value}),
                       {"i64", "value", "i64"}, {"value"});
        }
        // The flag saves a call of ensureDecl for each later function that
        // qualifies: its lookup scans the module, and the declaration is at the
        // end.
        if (!finishFwdMade && (finishFwdMade = true))
            ensureDecl(m, kFinishFwdFn,
                       FunctionType::get(ctx, {i64, value, i64}, {value}),
                       {"i64", "value", "i64"}, {"value"});
    }

    /// Makes the body of `c.f` push its elements on the scratch stack instead of
    /// prepending them. Its callers must be changed too (`wrapUnwindCall`).
    void rewriteUnwindBody(UnwindCandidate &c) {
        UnwindPlan &plan = c.plan;
        const int64_t kind = c.kind;
        MLIRContext *ctx = c.f.getContext();
        Type i64 = IntegerType::get(ctx, 64);
        // All pushes are made before any prepend is erased, because a push
        // position can be a prepend. Links are listed outermost first, so
        // pushes at one position run outermost first.
        for (auto &l : plan.links) {
            OpBuilder cb(l.pushAt);
            Location cl = l.cons->getLoc();
            Value h = l.cons->getOperand(0);
            if (isa<eco::ValueType>(h.getType())) {
                eco::CallOp::create(cb,
                    cl, TypeRange{}, ValueRange{h},
                    FlatSymbolRefAttr::get(ctx, kPushBoxedFn), nullptr,
                    nullptr);
            } else {
                Value bits = h;
                if (h.getType().isF64())
                    bits = arith::BitcastOp::create(cb, cl, i64, h);
                else if (eco::isEcoCharType(h.getType()))
                    bits = arith::ExtUIOp::create(cb, cl, i64, h);
                Value kc = arith::ConstantOp::create(cb,
                    cl, cb.getI64IntegerAttr(kind));
                eco::CallOp::create(cb,
                    cl, TypeRange{}, ValueRange{bits, kc},
                    FlatSymbolRefAttr::get(ctx, kPushScalarFn), nullptr,
                    nullptr);
            }
        }
        for (auto &l : plan.links) {
            l.cons->getResult(0).replaceAllUsesWith(l.cons->getOperand(1));
            l.cons->erase();
        }

    }

    /// Puts `call`, a call from outside of a function that `rewriteUnwindBody`
    /// changed, between a mark of the scratch stack and the building of the list
    /// from what the call left above it. `kind` is the element kind.
    void wrapUnwindCall(eco::CallOp call, int64_t kind) {
        MLIRContext *ctx = call.getContext();
        Type i64 = IntegerType::get(ctx, 64);
        Type value = eco::ValueType::get(ctx);
        OpBuilder b(call);
        Location loc = call.getLoc();
        auto mark = eco::CallOp::create(b,
            loc, TypeRange{i64}, ValueRange{},
            FlatSymbolRefAttr::get(ctx, kMarkFn), nullptr, nullptr);
        b.setInsertionPointAfter(call);
        Value kc =
            arith::ConstantOp::create(b, loc, b.getI64IntegerAttr(kind));
        auto fin = eco::CallOp::create(b,
            loc, TypeRange{value},
            ValueRange{mark.getResults()[0], call->getResult(0), kc},
            FlatSymbolRefAttr::get(ctx, kFinishFwdFn), nullptr, nullptr);
        call->getResult(0).replaceAllUsesExcept(fin.getResults()[0], fin);
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoListTemplatePass(UnwindExchange *unwind) {
    return std::make_unique<EcoListTemplatePass>(unwind);
}
