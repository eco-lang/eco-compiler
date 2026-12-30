//===- EcoPipeline.cpp - Shared Eco lowering pipeline ---------------------===//

#include "EcoPipeline.h"
#include "Passes/EcoSymbolScan.h"
#include "Passes.h"

#include <cstdlib>
#include <cstring>
#include <mutex>

#include "llvm/Support/raw_ostream.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlow.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Func/Extensions/AllExtensions.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/Transforms/InlinerInterfaceImpl.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "mlir/Conversion/ArithToLLVM/ArithToLLVM.h"
#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/ReconcileUnrealizedCasts/ReconcileUnrealizedCasts.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"

#include "mlir/IR/Verifier.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Transforms/Passes.h"

#include "dialect/EcoDialect.h"
#include "LoweringStats.h"

using namespace mlir;

namespace {
/// A pass that verifies the whole module and fails if it is invalid.
///
/// It is meant to run right after `EcoPAPSimplify`, so that the closure rewrites of that pass are checked even when
/// MLIR's verification after each pass is off.
struct VerifyAfterPAPSimplifyPass
    : public PassWrapper<VerifyAfterPAPSimplifyPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(VerifyAfterPAPSimplifyPass)
    StringRef getArgument() const final { return "eco-verify-after-pap-simplify"; }
    StringRef getDescription() const final {
        return "Verify the module after EcoPAPSimplify";
    }
    void runOnOperation() override {
        if (failed(mlir::verify(getOperation())))
            signalPassFailure();
    }
};

/// Returns whether to add `VerifyAfterPAPSimplifyPass`: always in builds with `ECO_HEAP_VALIDATE`, and otherwise when
/// `ECO_VERIFY_AFTER_PAPSIMPLIFY` is set to a non-empty value whose first character is not `0`.
bool verifyAfterPAPSimplifyEnabled() {
#if ECO_HEAP_VALIDATE
    return true;
#else
    const char *e = ::getenv("ECO_VERIFY_AFTER_PAPSIMPLIFY");
    return e && *e && *e != '0';
#endif
}
} // namespace

namespace eco {

void registerRequiredDialects(DialectRegistry &registry) {
    func::registerAllExtensions(registry);
    LLVM::registerInlinerInterface(registry);
}

void loadRequiredDialects(MLIRContext &context) {
    context.getOrLoadDialect<eco::EcoDialect>();
    context.getOrLoadDialect<func::FuncDialect>();
    context.getOrLoadDialect<cf::ControlFlowDialect>();
    context.getOrLoadDialect<arith::ArithDialect>();
    context.getOrLoadDialect<scf::SCFDialect>();
    context.getOrLoadDialect<LLVM::LLVMDialect>();
}

bool EcoPipelineOptions::typeDescsTableDefault() {
    const char *e = ::getenv("ECO_TYPE_DESCS");
    if (!e || !*e || std::strcmp(e, "native") == 0)
        return false;
    if (std::strcmp(e, "table") == 0)
        return true;
    static std::once_flag warned;
    std::call_once(warned, [e] {
        llvm::errs() << "warning: ECO_TYPE_DESCS=" << e
                     << " is neither 'native' nor 'table'; using native\n";
    });
    return false;
}

bool applyTypeDescsFlag(const std::string &mode) {
    if (mode.empty())
        return true;
    if (mode != "table" && mode != "native")
        return false;
#if defined(_WIN32)
    _putenv_s("ECO_TYPE_DESCS", mode.c_str());
#else
    ::setenv("ECO_TYPE_DESCS", mode.c_str(), 1);
#endif
    return true;
}

void buildEcoToEcoPipeline(PassManager &pm, const EcoPipelineOptions &opts) {
    // Type ids come first: the later passes that read them expect table indices, and a fold could merge a constant
    // marked as a stable key with an unmarked one of the same value. The table form has to exist before its keys can be
    // replaced. Without `typeDescsTable`, EcoToLLVM lowers the descriptors itself.
    if (opts.typeDescsTable)
        pm.addPass(eco::createEcoTypeDescsToTablePass());
    pm.addPass(eco::createEcoDensifyTypeIdsPass());
    pm.addPass(eco::createRCEliminationPass());

#ifdef ECO_LOWERING_VALIDATION
    // Must see the closure ops before EcoPAPSimplify rewrites them.
    pm.addPass(eco::createCheckEcoClosureCapturesPass());
#endif

    pm.addPass(eco::createEcoPAPSimplifyPass());
    if (verifyAfterPAPSimplifyEnabled())
        pm.addPass(std::make_unique<VerifyAfterPAPSimplifyPass>());

    // After EcoPAPSimplify, so that this pass also sees the compares that EcoPAPSimplify has turned from closure
    // applications into direct calls, and before UndefinedFunction, which checks the declaration of
    // Elm_Kernel_Utils_cmp3 that this pass may insert.
    pm.addPass(eco::createEcoCompareCaseRewritePass());
    // Declares the runtime functions it calls, so it too runs before UndefinedFunction.
    pm.addPass(eco::createEcoUnconsFusionPass());

    pm.addPass(eco::createUndefinedFunctionPass());
}

/// Returns the setting of the environment switch `name`: `defaultOn` when the variable is unset or empty, off when it
/// is exactly `0`, and on for any other value.
static bool envSwitch(const char *name, bool defaultOn) {
    const char *e = ::getenv(name);
    if (!e || !*e)
        return defaultOn;
    return !(e[0] == '0' && e[1] == '\0');
}
/// Returns whether to run CSE in the M4 slot: only when `ECO_MLIR_CSE` is set to a non-empty value other than `0`.
///
/// CSE is off by default because it is unsound here: a native program can observe whether two values are one object.
/// The equality kernel answers True for an object and itself without comparing contents, while two separate objects
/// that each hold a raw NaN are unequal, since NaN is not equal to itself. Merging two such constructs therefore
/// changes the result of `==`. The same holds for `eco.box` of a Float, and for `eco.cse_safe` kernel calls
/// that return containers of Floats.
static bool ecoMlirCseEnabled() { return envSwitch("ECO_MLIR_CSE", false); }
/// Returns whether to run `EcoFoldProject`: yes, unless `ECO_MLIR_FOLD` is exactly `0`.
static bool ecoFoldProjectEnabled() { return envSwitch("ECO_MLIR_FOLD", true); }

void buildPartEarlyPipeline(PassManager &pm, const EcoPipelineOptions &opts, bool part, bool listChunks) {
    buildEcoToEcoPipeline(pm, opts);

    // Stage 2. The control flow it creates is scf. No pass creates cf ops before Stage 3.
    pm.addPass(eco::createJoinpointNormalizationPass());
    pm.addPass(eco::createEcoControlFlowToSCFPass());
    // After the conversion to scf, because it matches scf.while loops, and before EcoMarkGCLeafCalls and EcoGCPrepare,
    // which must see the runtime calls it inserts.
    pm.addPass(eco::createEcoListTemplatePass(listChunks));
    // While the list and array ops still name their callbacks. Fusion comes first, because it must find no object that is
    // written in place between a list's maker and its consumer.
    const MemoryPasses memory = part ? MemoryPasses{} : opts.memory;
    if (memory.lists)
        pm.addPass(eco::createEcoListFusionPass(memory.report));
    if (memory.tokens)
        pm.addPass(eco::createEcoOwnerTokensPass(memory.report));
    // Measures how well GC freedom could be decided before the span templates expand, so it runs just before them. It
    // looks at the calls of the whole program, so a part is not measured.
    if (!part)
        pm.addPass(eco::createEcoEarlyGcFreeCensusPass());
    // Before EcoMarkGCLeafCalls, EcoGCPrepare and SpanToLLVM, which process the calls and span ops it emits.
    pm.addPass(eco::createEcoSpanTemplatePass(/*shortFoldr=*/memory.lists));
}

/// Adds to `pm` the folds of the M4 slot.
static void addFoldPasses(PassManager &pm) {
    // The M4 slot. No canonicalizer pass is added before it or in it, so the folds of eco ops that are wanted here have
    // a pass of their own. EcoFoldProject is a module pass, not one nested on functions, because it processes functions
    // in parallel chunks itself.
    if (ecoFoldProjectEnabled())
        pm.addPass(eco::createEcoFoldProjectPass());
    if (ecoMlirCseEnabled())
        pm.addNestedPass<func::FuncOp>(createCSEPass());
}

void buildEcoToOptPipeline(PassManager &pm, const EcoPipelineOptions &opts) {
    buildPartEarlyPipeline(pm, opts, /*part=*/false, /*listChunks=*/false);
    addFoldPasses(pm);
}

void buildPartLatePipeline(PassManager &pm, PartProducts *part, const MemoryPasses &memory) {
    addFoldPasses(pm);
    // After the folds, which can remove the use that keeps an object from the stack.
    if (memory.stack)
        pm.addPass(eco::createEcoStackObjectsPass(memory.report));

    // Stage 2.5. EcoMarkGCLeafCalls comes after every pass that adds an eco.call of a kernel function, so that it sees
    // those calls too. It marks the ones whose callee is declared eco.gc_leaf, such as the calls to
    // eco_string_uncons_char that EcoUnconsFusion adds.
    pm.addPass(eco::createEcoMarkGCLeafCallsPass());
    pm.addPass(eco::createEcoGCPreparePass());
#ifdef ECO_LOWERING_VALIDATION
    pm.addNestedPass<func::FuncOp>(eco::createEcoGCLivenessAuditPass());
#endif

    // Stage 3.
    pm.addPass(eco::createSpanToLLVMPass());
    pm.addPass(eco::createEcoToLLVMPass(part));
    if (memory.stack)
        pm.addPass(eco::createEcoStackObjectsLowerPass());
    // After EcoToLLVM, which has turned list projections into the marker and runtime calls it looks for,
    // and before EcoTailConversions, because it rewrites scf.while loops.
    pm.addPass(eco::createEcoListCursorPass());
#ifdef ECO_LOWERING_VALIDATION
    // Reads the eco.boxed_slot attribute that earlier lowerings put on stores, so it runs before a pass that might drop
    // unknown attributes from them.
    pm.addPass(eco::createEcoBoxedStoreVerifyPass());
#endif
    // One module pass does the work of MLIR's separate scf, arith, cf and cast-reconciliation passes, on functions in
    // parallel.
    pm.addPass(eco::createEcoTailConversionsPass());
}

void buildProgramPipeline(PassManager &pm, const EcoPipelineOptions &opts) {
    std::shared_ptr<symscan::ProgramScan> scan = opts.scan ? opts.scan : std::make_shared<symscan::ProgramScan>();
    // Before EcoCapHoistPlan and EcoGcFreePropagation, so that they see the module without the functions this pass
    // erases and with the linkage it sets.
    if (opts.reachability && !opts.capRoots.empty()) {
        const char *e = ::getenv("ECO_REACH_MLIR");
        if (!(e && e[0] == '0' && e[1] == '\0'))
            pm.addPass(eco::createEcoReachabilityPass(opts.capRoots, scan));
    }
    // After every pass that adds calls, so that the plan accounts for them all.
    pm.addPass(eco::createEcoCapHoistPlanPass(opts.capClosedWorld,
                                              opts.capRoots, scan));
    // Reads the eco-cap-covered attribute of the plan. No pass that changes function bodies may come after it: a
    // later rewrite could make a stamp false.
    pm.addPass(eco::createEcoGcFreePropagationPass(scan));
    // Compares the early census with the stamps just made; changes no body.
    pm.addPass(eco::createEcoEarlyGcFreeCensusReportPass());
}

void buildEcoToLLVMPipeline(PassManager &pm, const EcoPipelineOptions &opts) {
    buildPartEarlyPipeline(pm, opts, /*part=*/false, /*listChunks=*/false);
    if (opts.memory.scopes)
        pm.addPass(eco::createEcoScopesPass(opts.memory.report));
    buildPartLatePipeline(pm, nullptr, opts.memory);
    buildProgramPipeline(pm, opts);
}

MemoryPasses MemoryPasses::forExecutable() {
    MemoryPasses m;
    const char *report = ::getenv("ECO_MEMORY_REPORT");
    m.report = report && StringRef(report) == "1";
    const char *choice = ::getenv("ECO_MEMORY_PASSES");
    if (!choice) {
        m.lists = m.tokens = m.stack = m.scopes = true;
        return m;
    }
    SmallVector<StringRef> names;
    StringRef(choice).split(names, ',', -1, /*KeepEmpty=*/false);
    for (StringRef name : names) {
        if (name == "lists") m.lists = true;
        else if (name == "tokens") m.tokens = true;
        else if (name == "stack") m.stack = true;
        else if (name == "scopes") m.scopes = true;
        else if (name != "0") llvm::errs() << "Warning: ECO_MEMORY_PASSES: unknown pass '" << name << "'\n";
    }
    return m;
}

EcoPipelineOptions closedWorldPipelineOptions() {
    EcoPipelineOptions opts;
    opts.capClosedWorld = true;
    opts.capRoots = {"main", "__eco_init_globals"};
    opts.reachability = true;
    return opts;
}

LogicalResult runEcoToLLVMPipeline(ModuleOp module, const EcoPipelineOptions &opts,
                                   LoweringStats *stats, bool applyCLOptions) {
    PassManager pm(module->getName());
    if (applyCLOptions && failed(applyPassManagerCLOptions(pm)))
        return failure();

#ifndef ECO_LOWERING_VALIDATION
    // Each verification walks the whole module, and `module` is expected to be verified already.
    pm.enableVerifier(false);
#endif

    if (stats)
        pm.addInstrumentation(stats->makePassInstrumentation());

    buildEcoToLLVMPipeline(pm, opts);
    return pm.run(module);
}

} // namespace eco
