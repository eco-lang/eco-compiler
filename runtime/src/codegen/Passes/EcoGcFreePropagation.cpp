//===- EcoGcFreePropagation.cpp - GC-free leaf stamps on the MLIR side ----===//
//
// A call that may start a garbage collection has to be prepared, so that the collector can find and update the
// caller's heap pointers. A prepared call is called a statepoint, and LLVM's RewriteStatepointsForGC pass, RS4GC for
// short, makes them. A call to a function marked `gc-leaf-function` gets none. Declarations of runtime and kernel
// functions can already have that mark. This pass gives it to the generated functions that it finds to be GC-free.
//
// A function is GC-free when nothing it does, itself or through the functions it calls, can start a collection. A
// function that the pass must assume may collect is "poisoned", which has nothing to do with LLVM's poison values. The
// pass does not look at `llvm.call_intrinsic` ops, so one of them does not poison the function it is in.
//
// Two facts shape how a call is judged:
//
//   - The module still holds markers, which are calls to `__eco_*` functions that stand for inline code. The backend
//     puts the code in later, so a marker is judged by what the code will do, as `eco::markers::finalView` tells.
//   - Capacity hoisting may have been planned. The `__eco_alloc_inline` markers of a function that the plan covers,
//     which has the passthrough attribute `eco-cap-covered`, will allocate without checking for room, because its
//     callers make sure that there is enough. So such a marker cannot collect in a covered function. In any other
//     function the room has to be checked for, both for its own markers and before it calls a covered function, and
//     that check can collect.
//
// The work has two parts. Each function with a body is first scanned on its own, in parallel, for something that
// poisons it and for the functions with bodies that it calls. Poison then spreads from callee to caller until nothing
// changes, on one thread. Functions that call each other in a cycle stay GC-free if nothing in or below the cycle is
// poisoned.
//
// The module flag `eco-gcfree-plan` records, as an `eco::gcfree::Stamp`, what the marks were based on: whether there
// was a hoisting plan, and whether `Elm_Kernel_Utils_equal`, which the marker `__eco_value_eq` turns into a call of,
// counted as gc-leaf.
//
//===----------------------------------------------------------------------===//
#include "EcoGcFreeFixpoint.h"
#include "../Passes.h"
#include "EcoCapHoistCore.h"
#include "EcoMarkerFacts.h"
#include "EcoParallel.h"
#include "EcoSymbolScan.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <string>
#include <vector>

using namespace mlir;

namespace {

/// Returns whether `op` has a `passthrough` entry named `key`, either as a bare string or as the first element of a
/// key-value pair.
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
/// Returns whether `op` carries the passthrough attribute `gc-leaf-function`.
bool isGcLeaf(Operation *op) { return hasPassthrough(op, "gc-leaf-function"); }

/// Returns whether the environment variable `n` is set to anything other than an empty string or `0`. It is read on
/// every call.
bool envOn(const char *n) {
    const char *e = ::getenv(n);
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// Returns whether `name` is the name of an LLVM intrinsic that counts as gc-leaf: any that LLVM recognises, except
/// the four listed here, which are taken to be able to reach a safepoint. An `llvm.` name that LLVM does not recognise
/// is not leaf.
///
/// The backend checks the functions marked here with `llvm::callsGCLeafFunction`, so this must not accept an intrinsic
/// that `llvm::callsGCLeafFunction` rejects.
bool isLeafIntrinsic(llvm::StringRef name) {
    if (!name.starts_with("llvm."))
        return false;
    llvm::Intrinsic::ID id = llvm::Intrinsic::lookupIntrinsicID(name);
    return id != llvm::Intrinsic::not_intrinsic &&
           id != llvm::Intrinsic::experimental_gc_statepoint &&
           id != llvm::Intrinsic::experimental_deoptimize &&
           id != llvm::Intrinsic::memcpy_element_unordered_atomic &&
           id != llvm::Intrinsic::memmove_element_unordered_atomic;
}

/// Returns the value of the module flag `key`, or `std::nullopt` if no `llvm.module_flags` op in `module` has it. A
/// flag whose value is not a string gives an empty string. If the flag occurs more than once, the first one counts.
///
/// The text belongs to an attribute of the MLIR context, so it stays valid as long as the context does.
std::optional<llvm::StringRef> moduleFlag(ModuleOp module, llvm::StringRef key) {
    for (auto mf : module.getOps<LLVM::ModuleFlagsOp>())
        for (Attribute a : mf.getFlags())
            if (auto f = dyn_cast<LLVM::ModuleFlagAttr>(a))
                if (f.getKey().getValue() == key) {
                    if (auto s = dyn_cast<StringAttr>(f.getValue()))
                        return s.getValue();
                    return llvm::StringRef();
                }
    return std::nullopt;
}

/// One named top-level op of the module, with what the scan needs to know about it. The members other than `op` keep
/// their defaults unless it is an `llvm.func`.
struct SymNode {
    /// It is never null once the symbol is indexed. The module owns it, and this pass erases no op.
    Operation *op = nullptr;
    /// `defined` means that the function has a body. `interposable` means that its linkage is weak, linkonce,
    /// extern-weak or common, so that the body seen here may not be the one called at run time. A defined function with
    /// such linkage is poisoned, and so is a function that calls it. `covered` means that it has the passthrough
    /// attribute `eco-cap-covered`.
    bool isFunc = false, defined = false, interposable = false,
         covered = false;
};

/// The pass that `createEcoGcFreePropagationPass` creates. The comment there says what it does, when it does nothing,
/// and where in the pipeline it must run.
///
/// Besides the failures named there, it fails when the hoisting plan and this pass disagree on whether
/// `Elm_Kernel_Utils_equal` is gc-leaf. It can also fail on a direct call to a declared `__eco_*` function that
/// `eco::markers::finalView` does not classify. Not every such call is found, because the scan of a function ends at
/// the first thing in its body that poisons it. A run that fails leaves the module unchanged.
///
/// With `ECO_GCFREE_PLAN_STATS` set to anything but an empty string or `0`, a run that marks the module prints counts
/// and the time taken to stderr.
struct EcoGcFreePropagationPass
    : public PassWrapper<EcoGcFreePropagationPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoGcFreePropagationPass)

    explicit EcoGcFreePropagationPass(std::shared_ptr<eco::symscan::ProgramScan> scan) : scan(std::move(scan)) {}

    StringRef getArgument() const final { return "eco-gcfree-propagation"; }
    StringRef getDescription() const final {
        return "GC-free leaf propagation on llvm-dialect MLIR (CGEN_072)";
    }

    /// The scan shared with other passes, or null.
    std::shared_ptr<eco::symscan::ProgramScan> scan;

    void runOnOperation() override;
};

void EcoGcFreePropagationPass::runOnOperation() {
    using namespace eco;
    ModuleOp module = getOperation();
    MLIRContext *ctx = &getContext();
    auto T0 = std::chrono::steady_clock::now();

    if (gcFreeLeafMode() != GcFreeMode::Stamp || !gcFreeMlirEnabled())
        return;

    if (moduleFlag(module, gcfree::kPlanFlag))
        return;
    symscan::ProgramScan own;
    const symscan::ProgramScan &scans = symscan::scanOnce(module, scan.get(), own);
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        if (scans.defines(f.getSymNameAttr()) && isGcLeaf(f) &&
            !markers::isTrustedLeafDecl(f.getSymName())) {
            f.emitError("gc-leaf definition without a gc-free plan");
            return signalPassFailure();
        }

    // Only a hoisting plan makes the allocations of a covered function unchecked, so the attribute means nothing
    // without one.
    std::optional<llvm::StringRef> capFlag =
        moduleFlag(module, caphoist::kPlanFlag);
    const bool cov = capFlag.has_value();
    if (!cov)
        for (auto f : module.getOps<LLVM::LLVMFuncOp>())
            if (hasPassthrough(f, caphoist::kAttrCovered)) {
                f.emitError("eco-cap-covered without a capacity-hoisting plan");
                return signalPassFailure();
            }

    std::vector<SymNode> nodes;
    llvm::DenseMap<StringAttr, int> index;
    for (Operation &op : *module.getBody()) {
        auto nameAttr =
            op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName());
        if (!nameAttr)
            continue;
        SymNode n;
        n.op = &op;
        if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op)) {
            n.isFunc = true;
            n.defined = scans.defines(nameAttr);
            auto l = f.getLinkage();
            n.interposable = l == LLVM::Linkage::Weak ||
                             l == LLVM::Linkage::Linkonce ||
                             l == LLVM::Linkage::ExternWeak ||
                             l == LLVM::Linkage::Common;
            n.covered = hasPassthrough(f, caphoist::kAttrCovered);
        }
        index[nameAttr] = (int)nodes.size();
        nodes.push_back(n);
    }
    auto lookup = [&](StringAttr s) {
        auto it = index.find(s);
        return it == index.end() ? -1 : it->second;
    };

    // Whether `__eco_value_eq` counts as leaf. `EcoCapHoistPlan` decides this in the same way, and the two answers must
    // agree.
    bool veq = valueEqGcLeafEnv();
    {
        int ue = lookup(StringAttr::get(ctx, "Elm_Kernel_Utils_equal"));
        if (ue >= 0 && isGcLeaf(nodes[ue].op))
            veq = true;
    }
    if (cov) {
        auto capStamp = caphoist::parsePlanStamp(*capFlag);
        if (!capStamp) {
            module.emitError("malformed capacity-hoisting plan stamp");
            return signalPassFailure();
        }
        if (capStamp->valueEqLeaf != veq) {
            module.emitError("value-eq leafness disagrees with the "
                             "capacity-hoisting plan stamp");
            return signalPassFailure();
        }
    }

    // A worker writes only the entries of `poison`, `callees` and `noRow` for the function it scans, and `nodes` does
    // not change during the scan. The walk stops at the first thing in the body that poisons the function, so the
    // `callees` of a poisoned function can be incomplete. `propagatePoison` allows that.
    std::vector<int> defs;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].isFunc && nodes[i].defined)
            defs.push_back((int)i);
    std::vector<char> poison(nodes.size(), 0);
    std::vector<std::vector<int>> callees(nodes.size());
    std::vector<std::string> noRow(nodes.size());

    auto scanFn = [&](int self) {
        const SymNode &sn = nodes[self];
        const symscan::SymbolScan &scan = *scans.find(SymbolTable::getSymbolName(sn.op));
        // Whether the call `c` may collect, or its callee was put in `callees` for the propagation to decide.
        llvm::DenseSet<int> seen;
        auto poisons = [&](const symscan::Call &c) {
            const int ci = c.name == symscan::kNoName ? -1 : lookup(scan.names[c.name]);
            if (ci < 0 || !nodes[ci].isFunc)
                return true; // An unknown function, or a symbol that is unresolved or is not a function.
            const SymNode &g = nodes[ci];
            // A call through the address of a gc-leaf function without a body stays leaf although the types differ. The
            // backend checks marked functions with `llvm::callsGCLeafFunction`. This relies on that function reading the
            // attribute from the called operand without comparing types.
            if (!(c.bits & symscan::CallDirect))
                return g.defined || !isGcLeaf(g.op);
            // This comes before the test for a body, because a covered callee poisons a caller that is not covered
            // even if the callee itself turns out to be GC-free.
            if (g.covered && !sn.covered)
                return true;
            if (g.defined) {
                if (g.interposable)
                    return true;
                if (seen.insert(ci).second)
                    callees[self].push_back(ci);
                return false;
            }
            llvm::StringRef name = scan.names[c.name].getValue();
            switch (markers::finalView(name)) {
            case markers::Final::Leaf:
                return false;
            case markers::Final::Poison:
                return true;
            case markers::Final::UnlessCovered:
                return !sn.covered;
            case markers::Final::ValueEq:
                return !veq;
            case markers::Final::FromDecl:
                break;
            }
            if (markers::isMarkerName(name)) {
                noRow[self] = name.str();
                return true;
            }
            return !isGcLeaf(g.op) && !markers::isLibmLeaf(name) && !isLeafIntrinsic(name);
        };
        // The pass does not analyse inline assembly and calls of other kinds, so it assumes that they may collect.
        poison[self] = sn.interposable || scan.inlineAsm || scan.otherCalls || llvm::any_of(scan.calls, poisons);
    };
    eco::forEachChunk(ctx, defs.size(), [&](size_t lo, size_t hi) {
        for (size_t k = lo; k < hi; ++k)
            scanFn(defs[k]);
    });

    for (int i : defs)
        if (!noRow[i].empty()) {
            nodes[i].op->emitError("call to marker '")
                << noRow[i] << "' without a table row (EcoMarkerFacts.h)";
            return signalPassFailure();
        }

    gcfree::propagatePoison(callees, poison);

    // A poisoned definition that was gc-leaf on entry keeps the mark. Its name is one that `isTrustedLeafDecl` accepts,
    // or the pass would have failed above.
    unsigned nFree = 0;
    for (int i : defs) {
        if (poison[i])
            continue;
        ++nFree;
        Operation *op = nodes[i].op;
        if (isGcLeaf(op))
            continue;
        SmallVector<Attribute> pt;
        if (auto old = op->getAttrOfType<ArrayAttr>("passthrough"))
            pt.append(old.begin(), old.end());
        pt.push_back(StringAttr::get(ctx, "gc-leaf-function"));
        op->setAttr("passthrough", ArrayAttr::get(ctx, pt));
    }

    gcfree::Stamp stamp;
    stamp.valueEqLeaf = veq;
    stamp.covered = cov;
    auto flag = LLVM::ModuleFlagAttr::get(
        ctx, LLVM::ModFlagBehavior::Warning,
        StringAttr::get(ctx, gcfree::kPlanFlag),
        StringAttr::get(ctx, gcfree::encodeStamp(stamp)));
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

    if (envOn("ECO_GCFREE_PLAN_STATS"))
        llvm::errs() << "[gcfree-plan] defined=" << defs.size()
                     << " free=" << nFree << " cov=" << cov << " veq=" << veq
                     << " time="
                     << std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - T0)
                            .count()
                     << "s\n";
}

} // namespace

namespace eco {
std::unique_ptr<mlir::Pass> createEcoGcFreePropagationPass(std::shared_ptr<symscan::ProgramScan> scan) {
    return std::make_unique<EcoGcFreePropagationPass>(std::move(scan));
}
} // namespace eco
