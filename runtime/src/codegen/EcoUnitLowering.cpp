//===- EcoUnitLowering.cpp - Lower one JIT unit through the AOT backend ---===//

#include "EcoUnitLowering.h"

#include "LoweringStats.h"
#include "../jit/EcoTiering.h"

#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Target/LLVMIR/Export.h"

#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/DiagnosticPrinter.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/SmallVectorMemoryBuffer.h"
#include "llvm/Target/TargetMachine.h"

#include <algorithm>
#include <utility>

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

UnitRequest hotUnitRequestFor(const UnitPlan &plan, uint32_t u,
                              const ObjectLoweringOptions &lowering) {
    // The members come from the one unit plan, so they are tier 0's.
    UnitRequest r = unitRequestFor(plan, u, lowering);
    r.moduleName = "eco-hot-" + plan.index.functions[plan.units[u].members[0]].name;
    r.bodyPrefix = kHotBodyPrefix;
    r.lowering.optLevel = jit::kTierUpLevel;
    return r;
}

std::string memberAbiSignature(const llvm::Function &function) {
    std::string out;
    llvm::raw_string_ostream os(out);
    function.getFunctionType()->print(os);
    os << " cc=" << function.getCallingConv()
       << " gc=" << (function.hasGC() ? function.getGC() : std::string());
    // One slot (the return value or a parameter): its ABI attributes in kind
    // order, whatever order the set holds them in.
    auto slot = [&](llvm::AttributeSet set) {
        std::vector<std::pair<unsigned, std::string>> kept;
        bool inMemory = false;
        for (llvm::Attribute a : set) {
            if (a.isStringAttribute())
                continue;
            const llvm::Attribute::AttrKind kind = a.getKindAsEnum();
            inMemory = inMemory || kind == llvm::Attribute::ByVal ||
                       kind == llvm::Attribute::ByRef || kind == llvm::Attribute::StructRet ||
                       kind == llvm::Attribute::InAlloca ||
                       kind == llvm::Attribute::Preallocated;
            if (llvm::Attribute::isABIAttr(kind))
                kept.emplace_back((unsigned)kind, a.getAsString());
        }
        // `align` fixes the layout of an argument passed in memory; on any
        // other slot it is a fact about the value.
        if (inMemory && set.hasAttribute(llvm::Attribute::Alignment))
            kept.emplace_back((unsigned)llvm::Attribute::Alignment,
                              set.getAttribute(llvm::Attribute::Alignment).getAsString());
        std::sort(kept.begin(), kept.end());
        os << " [";
        for (size_t k = 0; k < kept.size(); ++k)
            os << (k ? " " : "") << kept[k].second;
        os << "]";
    };
    const llvm::AttributeList attrs = function.getAttributes();
    slot(attrs.getRetAttrs());
    for (unsigned p = 0; p < function.arg_size(); ++p)
        slot(attrs.getParamAttrs(p));
    return out;
}

std::string hotObjectRefusal(llvm::MemoryBufferRef object,
                             llvm::ArrayRef<std::string> bodies) {
    auto obj = llvm::object::ObjectFile::createObjectFile(object);
    if (!obj)
        return "does not parse: " + llvm::toString(obj.takeError());
    // Sections whose contents run, or are run through, at load or unload.
    static const char *const kInitSections[] = {".init_array", ".fini_array", ".ctors",
                                                ".dtors",      ".preinit_array"};
    for (const llvm::object::SectionRef &section : (*obj)->sections()) {
        llvm::Expected<llvm::StringRef> name = section.getName();
        if (!name)
            return "does not parse: " + llvm::toString(name.takeError());
        bool init = *name == "__mod_init_func" || *name == "__mod_term_func";
        for (llvm::StringRef base : kInitSections)
            init = init || *name == base ||
                   (name->starts_with(base) && name->substr(base.size()).starts_with("."));
        if (init)
            return ("initialiser section " + *name).str();
    }
    llvm::StringSet<> allowed;
    for (const std::string &b : bodies)
        allowed.insert(b);
    for (const llvm::object::SymbolRef &symbol : (*obj)->symbols()) {
        llvm::Expected<uint32_t> flags = symbol.getFlags();
        if (!flags)
            return "does not parse: " + llvm::toString(flags.takeError());
        if (!(*flags & llvm::object::SymbolRef::SF_Global) ||
            (*flags & llvm::object::SymbolRef::SF_Undefined))
            continue;
        llvm::Expected<llvm::StringRef> name = symbol.getName();
        if (!name)
            return "does not parse: " + llvm::toString(name.takeError());
        llvm::StringRef n = *name;
        if ((*obj)->isMachO())
            n.consume_front("_");   // Mach-O's prefix on every global name
        if (!allowed.contains(n))
            return ("defines " + n + ", not a body").str();
    }
    // Writable bytes of its own, named or not, would be program state beside
    // the data unit's (ELF only: the flag is read from the section header).
    if ((*obj)->isELF())
        for (const llvm::object::SectionRef &section : (*obj)->sections())
            if (section.getSize() > 0 &&
                (llvm::object::ELFSectionRef(section).getFlags() & llvm::ELF::SHF_WRITE)) {
                llvm::Expected<llvm::StringRef> name = section.getName();
                if (!name)
                    return "does not parse: " + llvm::toString(name.takeError());
                return ("writable data section " + *name).str();
            }
    return std::string();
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
    // The body prefixes are a closed set (CGEN_107), and only a unit with
    // code has a tier-1 object.
    const bool hot = request.bodyPrefix == kHotBodyPrefix;
    if (!hot && request.bodyPrefix != kLazyBodyPrefix)
        return fail("unknown body prefix '" + request.bodyPrefix + "'");
    if (hot && request.owned.empty())
        return fail("the hot body prefix needs an owned function (the data unit has no tier 1)");
    // Only a tier-0 code unit counts (CGEN_108).
    if (request.counting != UnitCounting::None) {
        if (hot)
            return fail("a tier-1 request carries no counting form (CGEN_108)");
        if (request.owned.empty())
            return fail("the data unit carries no counting form (CGEN_108)");
    }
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
    // The calling interface of each member as translated, before any pass of
    // the backend ran (CGEN_107). Reads only: `getFunction` never creates a
    // declaration. A member the module lacks gets no text and so compares
    // unequal below (the renaming fails such a unit first).
    std::vector<std::string> translatedAbi(request.owned.size());
    for (size_t k = 0; k < request.owned.size(); ++k)
        if (const llvm::Function *f = lm->getFunction(request.owned[k]))
            translatedAbi[k] = memberAbiSignature(*f);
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
    names.bodyPrefix = request.bodyPrefix;
    names.owned = request.owned;
    names.counting = request.counting;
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
    // The calling-interface check (CGEN_107): the body as emitted against the
    // member as translated. `lm` is the module the object was emitted from.
    for (size_t k = 0; k < request.owned.size(); ++k) {
        const llvm::Function *body =
            k < names.bodies.size() ? lm->getFunction(names.bodies[k]) : nullptr;
        if (!body || translatedAbi[k].empty() || memberAbiSignature(*body) != translatedAbi[k])
            out.abiChanged.push_back(request.owned[k]);
    }
    out.abiStable = out.abiChanged.empty();
    if (hot) {
        const std::string refusal =
            hotObjectRefusal(out.object->getMemBufferRef(), names.bodies);
        if (!refusal.empty())
            return fail("tier-1 object refused (CGEN_107): " + refusal);
    }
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

llvm::Error GcLeafLedger::checkRelower(const GcLeafPartitionReport &report) const {
    llvm::StringSet<> stampedHere;
    for (const std::string &n : report.stampedDefs)
        stampedHere.insert(n);
    for (const std::string &n : report.allDefs)
        if (stamped_.contains(n) && !stampedHere.contains(n))
            return llvm::createStringError(std::errc::invalid_argument,
                                           "the tier-1 body of '%s' lost the gc-leaf stamp its "
                                           "tier-0 body has (CGEN_072 X, CGEN_107)",
                                           n.c_str());
    return llvm::Error::success();
}

void GcLeafLedger::commitRelower(const GcLeafPartitionReport &report) {
    for (const std::string &n : report.leafDecls)
        if (!defs_.contains(n))
            pendingLeafDecls_.insert(n);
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
