//===- EcoMarkGCLeafCalls.cpp - Stamp call-local gc-leaf facts ------------===//
//
// A lowering pass that asks whether a call may run a garbage collection should not have to find the callee's
// declaration to learn the answer. This pass puts the answer on the call.
//
// The fact starts out on the callee. A kernel function, which is implemented outside the module, is represented in it
// by a `func.func` with the attribute `is_kernel`. The attribute `eco.gc_leaf` on it says that it never runs a
// collection; a function without that attribute may collect or not. The pass collects the names of the functions that
// have both, then marks each direct `eco.call` that names one of them, unless it is `musttail`, with
// `eco.callee_gc_leaf`. A `func.call` gets no mark. It decides nothing itself: a wrong `eco.gc_leaf` gives wrong marks.
//
// The two possible errors do not cost the same. A call without the mark is at worst treated as one that may collect,
// which is safe. A mark on a call that does collect is not: `SpanToLLVM` would keep using raw pointers into a buffer
// that the collection may have moved.
//
// Two environment variables turn the marking off, each only when it is exactly `0`. `ECO_GCLEAF_MARK` affects this pass
// alone. `ECO_KERNEL_GCLEAF` also keeps `EcoToLLVM` from giving the functions the LLVM attribute `gc-leaf-function`,
// which tells LLVM that a call to one is no point for a collection.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h" // kernelGcLeafEnabled()
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/DenseSet.h"

#include <cstdlib>

using namespace mlir;

namespace {

/// The pass that `eco::createEcoMarkGCLeafCallsPass` creates. It marks calls and changes nothing else in the module.
struct EcoMarkGCLeafCallsPass
    : public PassWrapper<EcoMarkGCLeafCallsPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoMarkGCLeafCallsPass)

    StringRef getArgument() const override { return "eco-mark-gc-leaf-calls"; }
    StringRef getDescription() const override {
        return "Stamp eco.callee_gc_leaf on eco.calls whose callee decl is eco.gc_leaf";
    }

    /// Marks the `eco.call`s, at any depth in the module. Only kernel functions directly in the module's body are
    /// looked for.
    ///
    /// If `ECO_GCLEAF_MARK_REPORT` is set, to any value, it then prints to stderr how many functions with both
    /// attributes it found and how many calls it marked. It prints nothing if marking is off or no function has both.
    void runOnOperation() override {
        ModuleOp module = getOperation();
        auto *ctx = module.getContext();

        if (!eco::detail::kernelGcLeafEnabled())
            return;

        // Read once, so a change to the variable after the first run that gets here has no effect.
        static const bool markEnabled = [] {
            const char *e = ::getenv("ECO_GCLEAF_MARK");
            return !(e && e[0] == '0' && e[1] == '\0');
        }();
        if (!markEnabled)
            return;

        llvm::DenseSet<StringAttr> leaf;
        for (auto funcOp : module.getBody()->getOps<func::FuncOp>())
            if (funcOp->hasAttr("is_kernel") && funcOp->hasAttr("eco.gc_leaf"))
                leaf.insert(funcOp.getSymNameAttr());
        if (leaf.empty())
            return;

        auto unit = UnitAttr::get(ctx);
        uint64_t stamped = 0;
        module.walk([&](eco::CallOp callOp) {
            auto calleeAttr = callOp.getCalleeAttr();
            if (!calleeAttr)
                return; // indirect call
            if (!leaf.contains(calleeAttr.getAttr()))
                return;
            auto musttail = callOp.getMusttail();
            if (musttail && *musttail)
                return;
            callOp->setAttr("eco.callee_gc_leaf", unit);
            ++stamped;
        });

        if (::getenv("ECO_GCLEAF_MARK_REPORT"))
            llvm::errs() << "[gcleaf-mark] " << leaf.size() << " gc-leaf decls, "
                         << stamped << " eco.call sites stamped\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoMarkGCLeafCallsPass() {
    return std::make_unique<EcoMarkGCLeafCallsPass>();
}
