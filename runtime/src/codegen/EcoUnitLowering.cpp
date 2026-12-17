//===- EcoUnitLowering.cpp - Lower one JIT unit through the AOT backend ---===//

#include "EcoUnitLowering.h"

#include "LoweringStats.h"

#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Target/LLVMIR/Export.h"

#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/DiagnosticPrinter.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SmallVectorMemoryBuffer.h"
#include "llvm/Target/TargetMachine.h"

namespace eco {

char LoweringError::ID = 0;

namespace {

// The error text of the unit being lowered on this thread, while
// `lowerUnitModule` runs; MLIR errors raised on this thread go there.
thread_local std::string *tlUnitDiagnostics = nullptr;
// The warnings and remarks of that unit (LoweredUnit::diagnostics).
thread_local std::string *tlUnitWarnings = nullptr;
// Whether this thread is in `lowerUnitModule`'s backend stage (see
// `inUnitBackendStage`).
thread_local bool tlInUnitBackend = false;

/**
 * Marks the calling thread as inside the backend stage for its lifetime.
 */
struct UnitBackendStage {
    UnitBackendStage() { tlInUnitBackend = true; }
    ~UnitBackendStage() { tlInUnitBackend = false; }
    UnitBackendStage(const UnitBackendStage &) = delete;
    UnitBackendStage &operator=(const UnitBackendStage &) = delete;
};

/**
 * Collects the diagnostics an `LLVMContext` reports while a unit is lowered,
 * instead of LLVM's default handling (which exits on an error): errors fail
 * the unit, and warnings and remarks are kept, as the default handler would
 * print them, for the engine to print when the unit is published.
 */
struct LlvmDiagnostics {
    std::string errors;
    std::string warnings;

    static void handle(const llvm::DiagnosticInfo *info, void *self) {
        auto &d = *static_cast<LlvmDiagnostics *>(self);
        std::string text;
        llvm::raw_string_ostream os(text);
        llvm::DiagnosticPrinterRawOStream printer(os);
        info->print(printer);
        switch (info->getSeverity()) {
        case llvm::DS_Error:
            if (!d.errors.empty())
                d.errors += "; ";
            d.errors += text;
            break;
        case llvm::DS_Warning:
            d.warnings += "warning: " + text + "\n";
            break;
        case llvm::DS_Remark:
            d.warnings += "remark: " + text + "\n";
            break;
        default:
            break;
        }
    }
};

} // namespace

bool inUnitBackendStage() { return tlInUnitBackend; }

EcoObjectCodegenOptions unitCodegenOptions() {
    EcoObjectCodegenOptions o;
#if defined(__APPLE__)
    // RuntimeDyld registers only __eh_frame, never compact unwind, and the
    // collector's stack walk needs every JIT frame's unwind information.
    o.dwarfUnwindAlways = true;
#else
    // The engine runs `.init_array` itself (the call census's registration)
    // and refuses `.ctors`.
    o.useInitArray = true;
#endif
    return o;
}

UnitRequest unitRequestFor(const UnitPlan &plan, uint32_t u,
                           const ObjectLoweringOptions &lowering) {
    UnitRequest r;
    const Unit &unit = plan.units[u];
    r.moduleName = "eco-unit-" + plan.index.functions[unit.members[0]].name;
    for (uint32_t m : unit.members)
        r.owned.push_back(plan.index.functions[m].name);
    r.lowering = lowering;
    return r;
}

UnitRequest dataUnitRequest(const ObjectLoweringOptions &lowering) {
    UnitRequest r;
    r.moduleName = "eco-data";
    r.lowering = lowering;
    return r;
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                   const UnitPlan &plan, uint32_t u) {
    if (u >= plan.units.size())
        return llvm::createStringError(std::errc::invalid_argument,
                                       "no unit %u in the plan", u);
    std::vector<llvm::StringRef> names;
    for (uint32_t m : plan.units[u].members)
        names.push_back(plan.index.functions[m].mlirName);
    std::vector<uint32_t> nodes = splitFactsNodes(facts, names);
    for (size_t k = 0; k < nodes.size(); ++k)
        if (nodes[k] == UINT32_MAX)
            return llvm::createStringError(std::errc::invalid_argument,
                                           "unit %u: no function '%s' in the module", u,
                                           names[k].str().c_str());
    UnitModuleSpec spec;
    spec.owned = nodes;
    spec.hiddenProgramDecls = true;
    PartitionWorkerInfo info;
    return cloneUnitModule(module, facts, spec, info);
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildDataUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                       unsigned maxGlobalsPerObject, unsigned part,
                       uint64_t *definitions) {
    UnitModuleSpec spec;
    spec.withGlobals = true;
    spec.hiddenProgramDecls = true;
    PartitionWorkerInfo info;
    auto m = cloneUnitModule(module, facts, spec, info);
    if (m && definitions) {
        *definitions = 0;
        for (auto g : (*m)->getOps<mlir::LLVM::GlobalOp>())
            *definitions += g.getValue() || !g.getInitializerRegion().empty();
    }
    if (!m || maxGlobalsPerObject == 0)
        return m;
    // Keep the definitions of this slice; the rest become hidden declarations.
    uint64_t index = 0;
    const uint64_t lo = (uint64_t)part * maxGlobalsPerObject, hi = lo + maxGlobalsPerObject;
    for (auto g : llvm::make_early_inc_range((*m)->getOps<mlir::LLVM::GlobalOp>())) {
        if (!g.getValue() && g.getInitializerRegion().empty())
            continue;   // already a declaration
        const uint64_t i = index++;
        if (i >= lo && i < hi)
            continue;
        g.removeValueAttr();
        g.getInitializerRegion().getBlocks().clear();
        g.setLinkage(mlir::LLVM::Linkage::External);
        g.setVisibility_(mlir::LLVM::Visibility::Hidden);
        g.removeComdatAttr();
    }
    // Drop the declarations nothing in the slice uses any more.
    llvm::DenseSet<mlir::StringAttr> used;
    if (auto uses = mlir::SymbolTable::getSymbolUses(&(*m)->getBodyRegion()))
        for (const mlir::SymbolTable::SymbolUse &u : *uses)
            used.insert(u.getSymbolRef().getRootReference());
    for (mlir::Operation &op : llvm::make_early_inc_range((*m)->getBody()->getOperations())) {
        if (auto g = llvm::dyn_cast<mlir::LLVM::GlobalOp>(op)) {
            if (!g.getValue() && g.getInitializerRegion().empty() && !used.contains(g.getSymNameAttr()))
                op.erase();
        } else if (auto f = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op)) {
            if (f.isExternal() && !used.contains(f.getSymNameAttr()))
                op.erase();
        }
    }
    return m;
}

void installUnitDiagnosticRouting(mlir::MLIRContext &context) {
    context.getDiagEngine().registerHandler([](mlir::Diagnostic &diag) -> mlir::LogicalResult {
        if (!tlUnitDiagnostics)
            return mlir::failure();   // not a unit's diagnostic: pass it on
        if (diag.getSeverity() != mlir::DiagnosticSeverity::Error) {
            // Held until the unit is published (LoweredUnit::diagnostics).
            const char *kind = diag.getSeverity() == mlir::DiagnosticSeverity::Warning ? "warning: "
                               : diag.getSeverity() == mlir::DiagnosticSeverity::Remark ? "remark: "
                                                                                        : "note: ";
            if (tlUnitWarnings)
                *tlUnitWarnings += kind + diag.str() + "\n";
            return mlir::success();
        }
        if (!tlUnitDiagnostics->empty())
            *tlUnitDiagnostics += "; ";
        *tlUnitDiagnostics += diag.str();
        return mlir::success();
    });
}

llvm::Expected<LoweredUnit> lowerUnitModule(mlir::ModuleOp unitModule,
                                            const UnitRequest &request,
                                            LoweringStats *stats,
                                            const std::atomic<bool> *cancel) {
    auto fail = [&](llvm::StringRef what) -> llvm::Error {
        return llvm::make_error<LoweringError>(LoweringStage::Backend,
                                               (request.moduleName + ": " + what).str());
    };
    if (request.lowering.flavour == ObjectFlavour::Linker && request.lowering.jitInlineTls)
        return llvm::make_error<LoweringError>(LoweringStage::Backend,
                                               "jitInlineTls applies to the Jit flavour only");
    auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled())
        return llvm::make_error<LoweringCancelled>();

    llvm::LLVMContext ctx;
    LlvmDiagnostics llvmDiags;
    ctx.setDiagnosticHandlerCallBack(&LlvmDiagnostics::handle, &llvmDiags,
                                     /*RespectFilters=*/true);

#ifdef ECO_LOWERING_VALIDATION
    constexpr bool kDisableLLVMVerify = false;
#else
    constexpr bool kDisableLLVMVerify = true;
#endif
    std::string mlirErrors;
    std::unique_ptr<llvm::Module> lm;
    {
        std::unique_ptr<LoweringStats::Scope> s;
        if (stats)
            s = std::make_unique<LoweringStats::Scope>(*stats,
                                                       "  partition translate (sum over workers)");
        std::string *saved = tlUnitDiagnostics, *savedWarnings = tlUnitWarnings;
        tlUnitDiagnostics = &mlirErrors;
        tlUnitWarnings = &llvmDiags.warnings;
        lm = mlir::translateModuleToLLVMIR(unitModule, ctx, request.moduleName,
                                           kDisableLLVMVerify);
        tlUnitDiagnostics = saved;
        tlUnitWarnings = savedWarnings;
    }
    if (!lm)
        return fail("translation failed" + (mlirErrors.empty() ? "" : ": " + mlirErrors));
    if (cancelled())
        return llvm::make_error<LoweringCancelled>();
    // From here to the object the work touches only this job's LLVMContext,
    // TargetMachine and module (LLVM's registries are read only).
    UnitBackendStage backendStage;
    // The C entry's name, as the AOT partition worker renames it.
    if (llvm::Function *mf = lm->getFunction("main"))
        mf->setName("eco_main");
    if (hasReachabilityStamp(*lm))
        if (llvm::Error err = finishReachability(*lm, {}, /*partition=*/true))
            return fail(llvm::toString(std::move(err)));
    std::unique_ptr<llvm::TargetMachine> tm =
        createEcoTargetMachine(*lm, request.lowering.optLevel, [&] {
            EcoObjectCodegenOptions o = unitCodegenOptions();
            o.functionSections = request.lowering.functionSections;
            return o;
        }());
    if (!tm)
        return fail("createEcoTargetMachine failed");

    PartitionWorkerInfo info;
    info.exports = request.owned;
    LazyUnitNames names;
    names.owned = request.owned;
    llvm::SmallVector<char, 0> buffer;

    EcoBackendJob job;
    job.kind = BackendKind::EmitObjectFile;
    job.tm = tm.get();
    job.optLevel = static_cast<llvm::CodeGenOptLevel>(std::min(request.lowering.optLevel, 3u));
    job.needsFramePointerAttr = true;
    job.splitCodegen = 1;
    job.splitEligible = true;
    job.capClosedWorld = true;
    job.parallelOpt = ParallelOpt::Cgu;
    job.rs4gcAfterOpt = false;
    job.partition = &info;
    job.stats = stats;
    job.objectBuffer = &buffer;
    // CGEN_103: calls in the Jit flavour; inline TLS only under CGEN_104.
    job.inlineTls = request.lowering.flavour == ObjectFlavour::Linker ||
                    request.lowering.jitInlineTls;
    job.lazyUnit = &names;
    job.cancel = cancel;
    if (llvm::Error err = runEcoBackend(*lm, job)) {
        if (err.isA<LoweringCancelled>())
            return err;
        return fail(llvm::toString(std::move(err)));
    }
    if (!llvmDiags.errors.empty())
        return fail(llvmDiags.errors);

    LoweredUnit out;
    out.object = std::make_unique<llvm::SmallVectorMemoryBuffer>(
        std::move(buffer), request.moduleName, /*RequiresNullTerminator=*/false);
    out.bodies = std::move(names.bodies);
    out.gcReport = std::move(info.gcReport);
    out.externalNames = std::move(names.externalNames);
    out.diagnostics = std::move(llvmDiags.warnings);
    return std::move(out);
}

llvm::Error GcLeafLedger::check(const GcLeafPartitionReport &report) const {
    auto error = [](const std::string &n) {
        return llvm::createStringError(std::errc::invalid_argument,
                                       "cross-partition gc-leaf declaration '%s' has an "
                                       "unstamped owner (CGEN_072 X)",
                                       n.c_str());
    };
    for (const std::string &n : report.leafDecls)
        if (defs_.contains(n) && !stamped_.contains(n))
            return error(n);
    llvm::StringSet<> stampedHere;
    for (const std::string &n : report.stampedDefs)
        stampedHere.insert(n);
    for (const std::string &n : report.allDefs)
        if (pendingLeafDecls_.contains(n) && !stampedHere.contains(n))
            return error(n);
    return llvm::Error::success();
}

void GcLeafLedger::commit(const GcLeafPartitionReport &report) {
    for (const std::string &n : report.allDefs) {
        defs_.insert(n);
        pendingLeafDecls_.erase(n);
    }
    for (const std::string &n : report.stampedDefs)
        stamped_.insert(n);
    for (const std::string &n : report.leafDecls)
        if (!defs_.contains(n))
            pendingLeafDecls_.insert(n);
}

} // namespace eco
