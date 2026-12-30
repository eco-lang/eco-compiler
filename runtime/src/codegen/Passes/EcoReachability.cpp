//===- EcoReachability.cpp - Closed-world reachability on the MLIR side ---===//
//
// In closed-world output nothing outside the module refers to a symbol that is
// not one of a known set of roots. So a symbol that cannot be reached from the
// roots, or from a top-level operation without a symbol name, is dead, and a
// definition that is not a root need not be visible outside the module. This
// pass acts on both facts in the llvm-dialect module, before it is translated
// to LLVM IR. `eco::createEcoReachabilityPass` in Passes.h states what it does.
//
// Reachability is a breadth-first search over `eco::symgraph::Graph`, whose
// edges model the module as LLVM will see it: an `llvm.mlir.addressof` with no
// uses is no edge, for example. The search starts from the named roots that
// exist and from the symbols that top-level operations without a symbol name
// refer to.
//
// When the environment variable `ECO_REACH_STATS` is set, to anything but the
// empty string or "0", a run that completes the search and the changes writes
// one line of counts and its time to standard error.
//
//===----------------------------------------------------------------------===//
#include "../Passes.h"
#include "EcoSymbolGraph.h"
#include "EcoSymbolScan.h"
#include "EcoDeferredBodies.h"
#include "EcoParallel.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/Threading.h"
#include "mlir/Pass/Pass.h"

#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <string>
#include <vector>

using namespace mlir;

namespace {

/// Returns whether the environment variable `n` is set to a value other than
/// the empty string and "0". `n` must not be null.
bool envOn(const char *n) {
    const char *e = ::getenv(n);
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// The closed-world reachability pass, together with the names of its roots.
struct EcoReachabilityPass
    : public PassWrapper<EcoReachabilityPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoReachabilityPass)

    /// Creates a pass with no roots, which changes nothing.
    EcoReachabilityPass() = default;
    /// Creates a pass whose roots are the symbols named in `roots`.
    EcoReachabilityPass(std::vector<std::string> roots,
                        std::shared_ptr<eco::symscan::ProgramScan> scan)
        : roots(std::move(roots)), scan(std::move(scan)) {}
    /// Creates a pass with the same roots as `o`. MLIR copies a pass to clone it.
    EcoReachabilityPass(const EcoReachabilityPass &o)
        : PassWrapper(o), roots(o.roots) {}

    StringRef getArgument() const final { return "eco-reachability"; }
    StringRef getDescription() const final {
        return "Closed-world reachability + internalization (CGEN_081)";
    }

    /// The roots' symbol names in the MLIR module, which can differ from their
    /// names in the output.
    std::vector<std::string> roots;
    /// The scan shared with other passes, or null.
    std::shared_ptr<eco::symscan::ProgramScan> scan;

    void runOnOperation() override;
};

void EcoReachabilityPass::runOnOperation() {
    ModuleOp module = getOperation();
    MLIRContext *ctx = &getContext();
    auto T0 = std::chrono::steady_clock::now();
    if (roots.empty())
        return;

    eco::symscan::ProgramScan own;
    const eco::symscan::ProgramScan &scans =
        eco::symscan::scanOnce(module, scan.get(), own);
    eco::symgraph::Graph g = eco::symgraph::build(module, scans);

    std::vector<char> isRoot(g.nodes.size(), 0), reached(g.nodes.size(), 0);
    std::vector<uint32_t> q;
    for (const std::string &r : roots) {
        int i = g.lookup(StringAttr::get(ctx, r));
        if (i >= 0 && !isRoot[i]) {
            isRoot[i] = 1;
            reached[i] = 1;
            q.push_back((uint32_t)i);
        }
    }
    // Without a named root the search would start from `extraRoots` alone, and
    // nearly the whole module could be erased.
    if (q.empty())
        return;
    for (uint32_t i : g.extraRoots)
        if (!reached[i]) {
            reached[i] = 1;
            q.push_back(i);
        }

    for (size_t h = 0; h < q.size(); ++h) {
        uint32_t n = q[h];
        for (uint32_t e = g.outBegin[n]; e < g.outBegin[n + 1]; ++e) {
            uint32_t t = g.outTarget[e];
            if (!reached[t]) {
                reached[t] = 1;
                q.push_back(t);
            }
        }
    }

    // Linkages and visibilities that the internalization below does not handle
    // are rejected here, on roots too although it leaves them alone, so that a
    // run that fails has changed nothing.
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        if (!reached[i] || !g.nodes[i].isDef)
            continue;
        Operation *op = g.nodes[i].op;
        LLVM::Linkage l;
        LLVM::Visibility vis;
        if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op)) {
            l = f.getLinkage();
            vis = f.getVisibility_();
        } else if (auto gv = dyn_cast<LLVM::GlobalOp>(op)) {
            l = gv.getLinkage();
            vis = gv.getVisibility_();
        } else {
            continue;
        }
        if (l != LLVM::Linkage::External && l != LLVM::Linkage::Internal &&
            l != LLVM::Linkage::Private) {
            op->emitError("reachability: unsupported linkage on a reached "
                          "definition");
            return signalPassFailure();
        }
        if (vis != LLVM::Visibility::Default) {
            op->emitError("reachability: non-default visibility on a "
                          "reached definition");
            return signalPassFailure();
        }
    }

    // Bodies are dropped in parallel: a worker touches only the regions of its
    // own ops, and no SSA value crosses from one function or global to another.
    // Erasing the emptied ops is serial, because it unlinks them from the one
    // operation list of the module's body.
    std::vector<Operation *> dead;
    for (size_t i = 0; i < g.nodes.size(); ++i)
        if (!reached[i])
            dead.push_back(g.nodes[i].op);
    eco::forEachChunk(ctx, dead.size(), [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i)
            for (Region &r : dead[i]->getRegions()) {
                r.dropAllReferences();
                r.getBlocks().clear();
            }
    });
    for (Operation *op : dead) {
        if (scans.bodies)
            scans.bodies->forget(op);
        op->erase();
    }

    unsigned nInternalized = 0;
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        if (!reached[i] || isRoot[i] || !g.nodes[i].isDef)
            continue;
        Operation *op = g.nodes[i].op;
        if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op)) {
            if (f.getLinkage() == LLVM::Linkage::External) {
                f.setLinkage(LLVM::Linkage::Internal);
                ++nInternalized;
            }
        } else if (auto gv = dyn_cast<LLVM::GlobalOp>(op)) {
            if (gv.getLinkage() == LLVM::Linkage::External) {
                gv.setLinkage(LLVM::Linkage::Internal);
                ++nInternalized;
            }
        }
    }

    // The flag tells later stages that the module has been through this pass.
    auto flag = LLVM::ModuleFlagAttr::get(
        ctx, LLVM::ModFlagBehavior::Warning, StringAttr::get(ctx, "eco-reach"),
        StringAttr::get(ctx, "v1"));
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

    if (envOn("ECO_REACH_STATS"))
        llvm::errs() << "[reach] nodes=" << g.nodes.size()
                     << " reached=" << g.nodes.size() - dead.size()
                     << " erased=" << dead.size()
                     << " internalized=" << nInternalized << " time="
                     << std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - T0)
                            .count()
                     << "s\n";
}

} // namespace

namespace eco {
std::unique_ptr<mlir::Pass>
createEcoReachabilityPass(std::vector<std::string> roots,
                          std::shared_ptr<symscan::ProgramScan> scan) {
    return std::make_unique<EcoReachabilityPass>(std::move(roots),
                                                 std::move(scan));
}
} // namespace eco
