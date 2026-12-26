//===- EcoCapHoistPlan.cpp - Capacity-hoisting plan on the MLIR side ------===//
//
// Capacity-check hoisting makes one check for free nursery space serve several
// allocations, including those of functions called in between. Deciding where
// that is sound takes facts about the whole program: how many bytes a call can
// allocate, and whether every caller of a function is visible. This pass
// computes them on the llvm-dialect module, which is still whole, and writes
// them into it, so that the backend can read a function's plan from the function
// itself, even after the module has been split.
//
// EcoCapHoistCore.h defines a function's budget, and what it means for a
// function to be top, eligible or covered. This file gathers what the solver
// needs and records what it answers. Most of it is the gathering, called Phase
// A; the solver is Phases B and C.
//
// Phase A scans each defined function, in parallel, for four things:
//
// - The bytes it allocates itself, which are the constant sizes of its direct
//   calls, outside loops, to `__eco_alloc_inline`, the marker that stands for an
//   inline allocation. A size that is not an integer constant adds 0; the backend
//   requires a constant.
// - Its direct calls to defined functions that are not interposable (cannot be
//   replaced by another definition at link time), itself included. Callees that
//   count as leaf, meaning that they cannot collect, are left out.
// - Whether something in it makes it top: an allocation marker inside a loop, a
//   call that uses up reserved space or may collect in a way the plan cannot
//   account for, inline assembly, or being interposable itself. A block is
//   inside a loop when it lies on a cycle of the function's control-flow graph
//   that can be reached from the entry block.
// - Whether it is eligible. It is when it is not interposable, its address is not
//   taken, and it is local. With `closedWorld`, local means not one of `roots`,
//   and an address counts as taken only by a symbol that can be reached, or by a
//   top-level operation that is not a symbol. What can be reached is found from
//   `roots` and from what those operations refer to. Without `closedWorld`, local
//   means Internal or Private linkage, and an address counts as taken wherever it
//   is taken.
//
// The scan has to agree with the backend, which repeats it on the LLVM IR and
// rejects a plan that calls a function covered, or gives it a budget of 0, when
// its own scan does not bear that out. By then some markers have been replaced by
// the code they stand for, so calls are classified as they will be at that point,
// by `markers::hoistView` and the other predicates of EcoMarkerFacts.h, and
// callees are resolved as `llvm::CallBase::getCalledFunction` would. The scan
// looks at `llvm.call` and inline assembly only. Other operations that become
// calls, such as `llvm.invoke`, are passed over.
//
// The results are passthrough attributes on every defined `llvm.func`:
// `["eco-cap-budget", "<N>"]` or `"eco-cap-top"`, and also `"eco-cap-covered"`
// when it is covered. The settings the plan was made under go in the module flag
// `eco-cap-plan`, encoded by `caphoist::encodePlanStamp`, so that the backend can
// refuse a plan made under others.
//
//===----------------------------------------------------------------------===//
#include "../Passes.h"
#include "EcoCapHoistCore.h"
#include "EcoMarkerFacts.h"
#include "EcoSymbolGraph.h"
#include "EcoSymbolScan.h"
#include "EcoParallel.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <cstdlib>
#include <string>
#include <vector>

using namespace mlir;

namespace {

/// Returns whether `op`'s `passthrough` attribute holds `key`, either as a
/// bare string or as the first element of a key-value pair.
bool hasPassthrough(Operation *op, llvm::StringRef key) {
    auto pt = op->getAttrOfType<ArrayAttr>("passthrough");
    if (!pt)
        return false;
    for (Attribute a : pt) {
        if (auto s = dyn_cast<StringAttr>(a)) {
            if (s.getValue() == key)
                return true;
        } else if (auto kv = dyn_cast<ArrayAttr>(a)) {
            if (kv.size() >= 1)
                if (auto k = dyn_cast<StringAttr>(kv[0]))
                    if (k.getValue() == key)
                        return true;
        }
    }
    return false;
}
/// Returns whether `op` carries the passthrough `gc-leaf-function`.
bool isGcLeaf(Operation *op) { return hasPassthrough(op, "gc-leaf-function"); }
/// Returns whether `op` carries any of the three `eco-cap-*` attributes that
/// record a function's part of a plan.
bool hasCapAttr(Operation *op) {
    return hasPassthrough(op, eco::caphoist::kAttrBudget) ||
           hasPassthrough(op, eco::caphoist::kAttrTop) ||
           hasPassthrough(op, eco::caphoist::kAttrCovered);
}
/// Returns whether environment variable `n` is set to anything other than an
/// empty string or `"0"`. The variable is read on every call.
bool envOn(const char *n) {
    const char *e = ::getenv(n);
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// One top-level symbol of the module and the symbols it refers to.
///
/// It is copied from the node with the same index in a `symgraph::Graph`, and
/// `refs` and `addrRefs` hold such indices.
struct SymNode {
    /// The symbol operation, not null once this node is filled in. The module
    /// owns it, and it is valid until it is erased, which this pass never does.
    Operation *op = nullptr;
    /// `defined` is set only for a function with a body, not for a global.
    /// `interposable` is as in `symgraph::Node`.
    bool isFunc = false, defined = false, interposable = false;
    std::vector<int> refs;     ///< The targets of its edges in the graph.
    std::vector<int> addrRefs; ///< Those of `refs` whose address it takes.
    /// The function's index in the vector given to `caphoist::solve`, or -1 for
    /// a symbol that is not a defined function.
    int defIdx = -1;
};

/// The pass that `eco::createEcoCapHoistPlanPass` returns.
struct EcoCapHoistPlanPass
    : public PassWrapper<EcoCapHoistPlanPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoCapHoistPlanPass)

    /// Creates a pass that plans without the closed-world assumption.
    EcoCapHoistPlanPass() = default;
    /// Creates a pass with the options that `eco::createEcoCapHoistPlanPass`
    /// describes.
    EcoCapHoistPlanPass(bool closedWorld, std::vector<std::string> roots,
                        std::shared_ptr<eco::symscan::ProgramScan> scan)
        : closedWorld(closedWorld), roots(std::move(roots)),
          scan(std::move(scan)) {}
    /// Creates a pass with the same options as `o`. MLIR uses it to clone a
    /// pass.
    EcoCapHoistPlanPass(const EcoCapHoistPlanPass &o)
        : PassWrapper(o), closedWorld(o.closedWorld), roots(o.roots),
          scan(o.scan) {}

    StringRef getArgument() const final { return "eco-cap-hoist-plan"; }
    StringRef getDescription() const final {
        return "Capacity hoisting Phases A-C on llvm-dialect MLIR (CGEN_074)";
    }

    bool closedWorld = false;
    std::vector<std::string> roots; ///< Has no effect unless `closedWorld` is set.
    /// The scan shared with other passes, or null.
    std::shared_ptr<eco::symscan::ProgramScan> scan;

    /// Plans the module as `eco::createEcoCapHoistPlanPass` describes.
    ///
    /// When `ECO_CAPHOIST_PLAN_STATS` is set to anything other than an empty
    /// string or `"0"`, it also prints one line to standard error for each plan it
    /// makes, with the number of functions that are defined, covered, top, and
    /// given a budget of 0, two of the settings, and the time taken.
    void runOnOperation() override;
};

void EcoCapHoistPlanPass::runOnOperation() {
    using namespace eco;
    ModuleOp module = getOperation();
    MLIRContext *ctx = &getContext();
    auto T0 = std::chrono::steady_clock::now();

    // The backend applies hoisting only when hoisting is on and GC-free functions
    // are stamped, so any other setting needs no plan.
    if (capHoistMode() != CapHoistMode::On ||
        gcFreeLeafMode() != GcFreeMode::Stamp)
        return;

    bool hasStamp = false;
    for (auto mf : module.getOps<LLVM::ModuleFlagsOp>())
        for (Attribute a : mf.getFlags())
            if (auto f = dyn_cast<LLVM::ModuleFlagAttr>(a))
                if (f.getKey().getValue() == caphoist::kPlanFlag)
                    hasStamp = true;
    if (hasStamp)
        return;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        if (hasCapAttr(f)) {
            f.emitError("eco-cap attributes without a plan stamp");
            return signalPassFailure();
        }

    symscan::ProgramScan own;
    const symscan::ProgramScan &scans =
        symscan::scanOnce(module, scan.get(), own);

    // Phase A skips a direct call to a gc-leaf function without counting what the
    // callee allocates, so a definition may be gc-leaf here only under a trusted
    // name.
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        if (scans.defines(f.getSymNameAttr()) && isGcLeaf(f) &&
            !markers::isTrustedLeafDecl(f.getSymName())) {
            f.emitError("defined function already gc-leaf before capacity "
                        "hoisting planning (R2)");
            return signalPassFailure();
        }

    symgraph::Graph sg = symgraph::build(module, scans);
    std::vector<SymNode> nodes(sg.nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const symgraph::Node &gn = sg.nodes[i];
        SymNode &n = nodes[i];
        n.op = gn.op;
        n.isFunc = gn.isFunc;
        n.defined = gn.isFunc && gn.isDef;
        n.interposable = gn.interposable;
        for (uint32_t e = sg.outBegin[i]; e < sg.outBegin[i + 1]; ++e) {
            n.refs.push_back((int)sg.outTarget[e]);
            if (symgraph::takesAddress(sg.outKind[e]))
                n.addrRefs.push_back((int)sg.outTarget[e]);
        }
    }
    auto lookup = [&](StringAttr s) { return sg.lookup(s); };

    // `__eco_value_eq` counts as leaf when the environment says so, or when
    // the module itself marks `Elm_Kernel_Utils_equal` gc-leaf.
    bool valueEqLeaf = valueEqGcLeafEnv();
    {
        int ue = lookup(StringAttr::get(ctx, "Elm_Kernel_Utils_equal"));
        if (ue >= 0 && isGcLeaf(nodes[ue].op))
            valueEqLeaf = true;
    }
    std::vector<std::vector<int>> nonSymRefs(1), nonSymTakes(1);
    for (uint32_t r : sg.extraRoots)
        nonSymRefs[0].push_back((int)r);
    for (uint32_t t : sg.extraTakes)
        nonSymTakes[0].push_back((int)t);

    std::vector<char> isRoot(nodes.size(), 0), reached(nodes.size(), 0),
        addrTaken(nodes.size(), 0);
    for (const std::string &r : roots) {
        int i = lookup(StringAttr::get(ctx, r));
        if (i >= 0)
            isRoot[i] = 1;
    }
    if (closedWorld) {
        std::vector<int> q;
        auto push = [&](int i) {
            if (i >= 0 && !reached[i]) {
                reached[i] = 1;
                q.push_back(i);
            }
        };
        for (size_t i = 0; i < nodes.size(); ++i)
            if (isRoot[i])
                push((int)i);
        for (auto &v : nonSymRefs)
            for (int i : v)
                push(i);
        for (size_t h = 0; h < q.size(); ++h)
            for (int r : nodes[q[h]].refs)
                push(r);
    }
    for (size_t i = 0; i < nodes.size(); ++i)
        if (!closedWorld || reached[i])
            for (int g : nodes[i].addrRefs)
                addrTaken[g] = 1;
    for (auto &v : nonSymTakes)
        for (int g : v)
            addrTaken[g] = 1;

    // Phase A. The calls of `phaseA` run in parallel. Each writes only its own
    // entry of `cn`, and what they share is not changed while they run.
    std::vector<int> defs;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].isFunc && nodes[i].defined) {
            nodes[i].defIdx = (int)defs.size();
            defs.push_back((int)i);
        }
    std::vector<caphoist::Node> cn(defs.size());
    auto phaseA = [&](int self) {
        SymNode &sn = nodes[self];
        caphoist::Node &nd = cn[sn.defIdx];
        auto fn = cast<LLVM::LLVMFuncOp>(sn.op);
        auto setTop = [&](caphoist::Reason r) {
            nd.top = true;
            if (nd.reason == caphoist::Reason::None)
                nd.reason = r;
        };
        bool local;
        if (closedWorld) {
            local = !isRoot[self];
        } else {
            auto l = fn.getLinkage();
            local = l == LLVM::Linkage::Internal || l == LLVM::Linkage::Private;
        }
        nd.eligible = !sn.interposable && !addrTaken[self] && local;
        if (sn.interposable)
            setTop(caphoist::Reason::Other);

        const symscan::SymbolScan &scan = *scans.find(sg.nodes[self].name);
        nd.ownBytes = scan.ownBytes;
        for (const symscan::Call &call : scan.calls) {
            if (call.name == symscan::kNoName) {
                setTop(caphoist::Reason::Other);
                continue;
            }
            const StringAttr callee = scan.names[call.name];
            const StringRef cname = callee.getValue();
            const int ci = lookup(callee);
            const bool inLoop = call.bits & symscan::CallInLoop;
            // A call through the address of a function of another type is leaf
            // if that function is gc-leaf.
            if (!(call.bits & symscan::CallDirect)) {
                if (ci < 0 || !isGcLeaf(nodes[ci].op))
                    setTop(caphoist::Reason::Other);
                continue;
            }
            if (cname == "__eco_alloc_inline") {
                if (inLoop)
                    setTop(caphoist::Reason::Loop);
                continue; // `ownBytes` has the others.
            }
            if (markers::isHeadroomBreaker(cname)) {
                setTop(caphoist::Reason::Other);
                continue;
            }
            markers::Hoist h = markers::hoistView(cname, valueEqLeaf);
            if (h == markers::Hoist::Leaf)
                continue;
            if (h == markers::Hoist::NotLeaf) {
                setTop(caphoist::Reason::Other);
                continue;
            }
            if (ci >= 0 && isGcLeaf(nodes[ci].op))
                continue; // the callee's own attribute decides
            if (ci >= 0 && !nodes[ci].defined && markers::isLibmLeaf(cname))
                continue; // leaf whatever its declaration says
            if (ci >= 0 && nodes[ci].isFunc && nodes[ci].defined &&
                !nodes[ci].interposable) {
                nd.callees.push_back({(uint32_t)nodes[ci].defIdx, inLoop});
                if (ci == self)
                    nd.selfEdge = true;
                continue;
            }
            setTop(caphoist::Reason::Other);
        }
        // Inline assembly is a call in LLVM IR, and the backend's scan does not
        // count it as leaf, so the plan must not either.
        if (scan.inlineAsm)
            setTop(caphoist::Reason::Other);
    };
    eco::forEachChunk(ctx, defs.size(), [&](size_t lo, size_t hi) {
        for (size_t k = lo; k < hi; ++k)
            phaseA(defs[k]);
    });

    // Phases B and C.
    const unsigned K = capHoistMaxBytes();
    caphoist::solve(cn, K);

    unsigned nCovered = 0, nTop = 0, nZero = 0;
    for (size_t k = 0; k < defs.size(); ++k) {
        auto fn = cast<LLVM::LLVMFuncOp>(nodes[defs[k]].op);
        const caphoist::Node &nd = cn[k];
        SmallVector<Attribute> pt;
        if (auto old = fn->getAttrOfType<ArrayAttr>("passthrough"))
            pt.append(old.begin(), old.end());
        if (nd.top) {
            pt.push_back(StringAttr::get(ctx, caphoist::kAttrTop));
            ++nTop;
        } else {
            pt.push_back(ArrayAttr::get(
                ctx, {StringAttr::get(ctx, caphoist::kAttrBudget),
                      StringAttr::get(ctx, std::to_string(nd.budget))}));
            if (nd.budget == 0)
                ++nZero;
        }
        if (nd.covered) {
            pt.push_back(StringAttr::get(ctx, caphoist::kAttrCovered));
            ++nCovered;
        }
        fn->setAttr("passthrough", ArrayAttr::get(ctx, pt));
    }

    caphoist::PlanStamp stamp;
    stamp.K = K;
    stamp.m2 = capHoistFoldOwnMarkers();
    stamp.closedWorld = closedWorld;
    stamp.valueEqLeaf = valueEqLeaf;
    auto flag = LLVM::ModuleFlagAttr::get(
        ctx, LLVM::ModFlagBehavior::Warning,
        StringAttr::get(ctx, caphoist::kPlanFlag),
        StringAttr::get(ctx, caphoist::encodePlanStamp(stamp)));
    LLVM::ModuleFlagsOp existing;
    for (auto mf : module.getOps<LLVM::ModuleFlagsOp>())
        existing = mf;
    if (existing) {
        SmallVector<Attribute> flags(existing.getFlags().begin(),
                                     existing.getFlags().end());
        flags.push_back(flag);
        existing.setFlagsAttr(ArrayAttr::get(ctx, flags));
    } else {
        OpBuilder b = OpBuilder::atBlockEnd(module.getBody());
        LLVM::ModuleFlagsOp::create(b, module.getLoc(),
                                      ArrayAttr::get(ctx, {flag}));
    }

    if (envOn("ECO_CAPHOIST_PLAN_STATS"))
        llvm::errs() << "[caphoist-plan] defined=" << defs.size()
                     << " covered=" << nCovered << " top=" << nTop
                     << " budget0=" << nZero << " closed_world=" << closedWorld
                     << " value_eq_leaf=" << valueEqLeaf << " time="
                     << std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - T0)
                            .count()
                     << "s\n";
}

} // namespace

namespace eco {
std::unique_ptr<mlir::Pass>
createEcoCapHoistPlanPass(bool closedWorld, std::vector<std::string> roots,
                          std::shared_ptr<symscan::ProgramScan> scan) {
    return std::make_unique<EcoCapHoistPlanPass>(closedWorld, std::move(roots),
                                                 std::move(scan));
}
} // namespace eco
