//===- EcoUnitLowering.cpp - Lower one JIT unit through the AOT backend ---===//

#include "EcoUnitLowering.h"

#include "EcoProfile.h"

#include "EcoLoopSwap.h"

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
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/SmallVectorMemoryBuffer.h"
#include "llvm/Target/TargetMachine.h"

#include <algorithm>
#include <utility>

namespace eco {

char LoweringError::ID = 0;

namespace {

// MLIR's diagnostics go to handlers on the context, which all compile threads
// share. The two pointers below tell the handler of `installUnitDiagnosticRouting`
// which call a diagnostic belongs to.

/// Where this thread's MLIR errors go while `lowerUnitModule` translates a unit, and
/// null at any other time. It points to a local variable of that call.
thread_local std::string *tlUnitDiagnostics = nullptr;
/// Where this thread's other MLIR diagnostics go at that time, and null otherwise. It
/// points into a local variable of the call too.
thread_local std::string *tlUnitWarnings = nullptr;
/// The answer of `inUnitBackendStage` for this thread.
thread_local bool tlInUnitBackend = false;

/// A mark on the calling thread that it is in the backend stage, from construction
/// until destruction. It cannot be copied, and must be destroyed on the same thread.
/// Marks do not nest: the end of one clears the state whatever it was before.
struct UnitBackendStage {
    /// Marks the calling thread.
    UnitBackendStage() { tlInUnitBackend = true; }
    ~UnitBackendStage() { tlInUnitBackend = false; }
    UnitBackendStage(const UnitBackendStage &) = delete;
    UnitBackendStage &operator=(const UnitBackendStage &) = delete;
};

/// The diagnostics that an `LLVMContext` reported while a unit was lowered. They are
/// collected because LLVM's default handling prints them and ends the process on an
/// error.
struct LlvmDiagnostics {
    std::string errors; ///< The texts of the errors, separated by "; ".
    /// The warnings and remarks, each with its kind in front and a newline at the end.
    /// `lowerUnitModule` has MLIR's added here too.
    std::string warnings;

    /// Adds `info` to `self`, which must point to an `LlvmDiagnostics`. Notes are
    /// dropped. This is the callback to give to
    /// `LLVMContext::setDiagnosticHandlerCallBack`.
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
    o.dwarfUnwindAlways = true;
#else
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
    // Writes the attributes of the return value or of one parameter, sorted by kind so
    // that the text does not depend on the order in which the set holds them.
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
    // The ELF sections that hold functions, or pointers to functions, to run when an
    // object is loaded or unloaded.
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
    // The symbol check does not see data without a global name, so look at the sections
    // too. The flag comes from the ELF section header.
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
                   const UnitPlan &plan, uint32_t u, llvm::ArrayRef<std::string> extraImports) {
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
    std::vector<uint32_t> extra;
    if (!extraImports.empty()) {
        std::vector<llvm::StringRef> en(extraImports.begin(), extraImports.end());
        for (uint32_t i : splitFactsNodes(facts, en))
            if (i != UINT32_MAX)
                extra.push_back(i);
        spec.extraImports = extra;
    }
    PartitionWorkerInfo info;
    return cloneUnitModule(module, facts, spec, info);
}

std::shared_ptr<const UnitFeedback> resolveFeedbackArms(const SplitFacts &facts,
                                                        std::shared_ptr<const UnitFeedback> feedback) {
    if (!feedback)
        return feedback;
    bool any = false;
    for (const FeedbackFunction &f : feedback->functions)
        any = any || !f.sites.empty();
    if (!any)
        return feedback;
    auto out = std::make_shared<UnitFeedback>(*feedback);
    for (FeedbackFunction &f : out->functions)
        for (FeedbackSite &site : f.sites) {
            site.entries.assign(site.descs.size(), "");
            for (size_t k = 0; k < site.descs.size(); ++k) {
                auto g = llvm::dyn_cast_or_null<mlir::LLVM::GlobalOp>(splitFactsOp(facts, site.descs[k]));
                if (!g || site.n == 0 || g.getInitializerRegion().empty())
                    continue;
                for (mlir::Operation &op : g.getInitializerRegion().front()) {
                    auto iv = llvm::dyn_cast<mlir::LLVM::InsertValueOp>(&op);
                    if (!iv)
                        continue;
                    llvm::ArrayRef<int64_t> pos = iv.getPosition();
                    if (pos.size() != 2 || pos[0] != 6 || pos[1] != (int64_t)site.n)
                        continue;
                    if (auto a = iv.getValue().getDefiningOp<mlir::LLVM::AddressOfOp>())
                        site.entries[k] = a.getGlobalName().str();
                }
            }
        }
    return out;
}

std::vector<std::string> armImportNames(const SplitFacts &facts, const UnitFeedback &feedback) {
    std::vector<std::string> out;
    auto add = [&](const std::string &n) {
        if (!n.empty() && std::find(out.begin(), out.end(), n) == out.end())
            out.push_back(n);
    };
    for (const FeedbackFunction &f : feedback.functions)
        for (const FeedbackSite &site : f.sites)
            for (size_t k = 0; k < site.descs.size() && k < site.entries.size(); ++k) {
                if (site.entries[k].empty())
                    continue;
                add(site.descs[k]);
                add(site.entries[k]);
                for (const std::string &c : splitFactsCallees(facts, site.entries[k]))
                    add(c);
            }
    return out;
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
    uint64_t total = 0;
    for (auto g : (*m)->getOps<mlir::LLVM::GlobalOp>())
        total += g.getValue() || !g.getInitializerRegion().empty();
    const unsigned slices = dataSliceCount(total, maxGlobalsPerObject);
    for (auto g : llvm::make_early_inc_range((*m)->getOps<mlir::LLVM::GlobalOp>())) {
        if (!g.getValue() && g.getInitializerRegion().empty())
            continue;   // already a declaration
        if (dataSliceOf(g.getSymName(), slices) == part)
            continue;
        g.removeValueAttr();
        g.getInitializerRegion().getBlocks().clear();
        g.setLinkage(mlir::LLVM::Linkage::External);
        g.setVisibility_(mlir::LLVM::Visibility::Hidden);
        g.removeComdatAttr();
        if (auto at = llvm::dyn_cast<mlir::LLVM::LLVMArrayType>(g.getGlobalType()))
            g.setGlobalType(mlir::LLVM::LLVMArrayType::get(at.getElementType(), 0));
    }
    // Found once, before anything is erased, so a name in a declaration that is itself
    // dropped still counts as a use. `cloneDataSliceModule` does the same.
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
    const bool hot = request.bodyPrefix == kHotBodyPrefix;
    if (!hot && request.bodyPrefix != kLazyBodyPrefix)
        return fail("unknown body prefix '" + request.bodyPrefix + "'");
    if (hot && request.owned.empty())
        return fail("the hot body prefix needs an owned function (the data unit has no tier 1)");
    if (request.counting != UnitCounting::None) {
        if (hot)
            return fail("a tier-1 request carries no counting form (CGEN_108)");
        if (request.owned.empty())
            return fail("the data unit carries no counting form (CGEN_108)");
    }
    if (request.loopSwap != LoopSwap::None) {
        if (request.owned.empty())
            return fail("the data unit carries no loop-swap form (CGEN_109)");
        if (hot && request.loopSwap == LoopSwap::Sites)
            return fail("a tier-1 request carries no swap sites (CGEN_109)");
        if (!hot && request.loopSwap == LoopSwap::Entries)
            return fail("a tier-0 request carries no loop entries (CGEN_109)");
        if (hot && request.loopSwap == LoopSwap::LazySites)
            return fail("a tier-1 request carries no lazy swap sites (CGEN_110)");
        if (!hot && request.loopSwap == LoopSwap::Entry)
            return fail("a tier-0 request carries no loop entry (CGEN_110)");
        if (request.loopSwap == LoopSwap::Entry && request.loopEntry.empty())
            return fail("an entry request names no loop entry (CGEN_110)");
    }
    if (request.loopSwap != LoopSwap::Entry && !request.loopEntry.empty())
        return fail("a loop entry is named without the entry form (CGEN_110)");
    if (request.profiling != UnitProfiling::None) {
        if (hot)
            return fail("a tier-1 request carries no profiling form (CGEN_112)");
        if (request.owned.empty())
            return fail("the data unit carries no profiling form (CGEN_112)");
    }
    if (request.feedback && !hot)
        return fail("a tier-0 request carries no feedback (CGEN_112)");
    auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled())
        return llvm::make_error<LoweringCancelled>();

    llvm::LLVMContext ctx;
    LlvmDiagnostics llvmDiags;
    ctx.setDiagnosticHandlerCallBack(&LlvmDiagnostics::handle, &llvmDiags,
                                     /*RespectFilters=*/true);

    // Whether to skip LLVM's verifier on the translated module.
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
    // Nothing from here on uses the MLIR context, as `inUnitBackendStage` promises.
    UnitBackendStage backendStage;
    // `request.owned` and the unit plan call this function `eco_main`. `EcoSplit` renames
    // it in the same way for ahead-of-time partitions.
    if (llvm::Function *mf = lm->getFunction("main"))
        mf->setName("eco_main");
    // Taken before any pass of the backend, to compare with the emitted bodies below. A
    // member that the module lacks keeps an empty text, which counts as changed.
    std::vector<std::string> translatedAbi(request.owned.size());
    for (size_t k = 0; k < request.owned.size(); ++k)
        if (const llvm::Function *f = lm->getFunction(request.owned[k]))
            translatedAbi[k] = memberAbiSignature(*f);
    if (hasReachabilityStamp(*lm))
        if (llvm::Error err = finishReachability(*lm, {}, /*partition=*/true))
            return fail(llvm::toString(std::move(err)));
    // The next three steps match tier-1 code to tier-0 code by the shape of the members'
    // IR, so they come before every backend pass, while that shape is the same in both
    // tiers. Numbering and feedback also come before the loop-swap transforms, which
    // change it.
    ProfileLayout profile;
    ProfilePoints profilePoints;
    if (request.profiling != UnitProfiling::None)
        numberProfileSites(*lm, request.owned, kTierProfileUnitWordsMax, profile, &profilePoints);
    // This only sets call-site attributes, which the loop entries made below then copy.
    ProfileApplied profileApplied;
    if (request.feedback)
        profileApplied = applyUnitFeedback(*lm, request.owned, *request.feedback);
    LoopSwapFacts swap;
    const bool sites = request.loopSwap == LoopSwap::Sites || request.loopSwap == LoopSwap::LazySites;
    const bool entry = request.loopSwap == LoopSwap::Entry;
    if (request.loopSwap == LoopSwap::Sites)
        swap = addLoopSwapSites(*lm, request.owned);
    else if (request.loopSwap == LoopSwap::Entries)
        swap = addLoopEntries(*lm, request.owned);
    else if (request.loopSwap == LoopSwap::LazySites)
        swap = addLazyLoopSwapSites(*lm, request.owned);
    else if (entry) {
        auto one = addLoopEntry(*lm, request.owned, request.loopEntry);
        if (!one)
            return fail(llvm::toString(one.takeError()));
        swap = std::move(*one);
    }
    // The verifier of the translation, where it is on, ran before these changes.
    if (!swap.empty()) {
        std::string why;
        llvm::raw_string_ostream os(why);
        bool broken = false;
        if (sites)
            for (const std::string &n : request.owned)
                if (const llvm::Function *f = lm->getFunction(n); f && !f->isDeclaration())
                    broken = broken || llvm::verifyFunction(*f, &os);
        if (request.loopSwap == LoopSwap::Entries || entry)
            for (const std::string &e : swap.entries)
                if (const llvm::Function *f = lm->getFunction(e))
                    broken = broken || llvm::verifyFunction(*f, &os);
        if (broken)
            return fail("loop swapping made invalid IR (CGEN_109): " + os.str());
    }
    std::unique_ptr<llvm::TargetMachine> tm =
        createEcoTargetMachine(*lm, request.lowering.optLevel, [&] {
            EcoObjectCodegenOptions o = unitCodegenOptions();
            o.functionSections = request.lowering.functionSections;
            return o;
        }());
    if (!tm)
        return fail("createEcoTargetMachine failed");

    PartitionWorkerInfo info;
    // With `Entry` the members are import copies or declarations by now, so there is no
    // body to export or rename.
    if (!entry)
        info.exports = request.owned;
    if (request.loopSwap == LoopSwap::Entries || entry)   // reached from tier-0 code
        info.exports.insert(info.exports.end(), swap.entries.begin(), swap.entries.end());
    LazyUnitNames names;
    names.bodyPrefix = request.bodyPrefix;
    if (!entry)
        names.owned = request.owned;
    names.counting = request.counting;
    if (request.profiling != UnitProfiling::None && !profile.functions.empty()) {
        names.profiling = request.profiling;
        names.profilePoints = &profilePoints;
    }
    // The table has no sites here, but the backend builds arms only if it is given one.
    if (request.feedback && profileApplied.arms > 0)
        names.profilePoints = &profilePoints;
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
    // `lm` is still the module the object was emitted from, so these are the final bodies.
    for (size_t k = 0; k < names.owned.size(); ++k) {
        const llvm::Function *body =
            k < names.bodies.size() ? lm->getFunction(names.bodies[k]) : nullptr;
        if (!body || translatedAbi[k].empty() || memberAbiSignature(*body) != translatedAbi[k])
            out.abiChanged.push_back(request.owned[k]);
    }
    // A swap site reaches a loop entry by a tail call of the function's own type, so the
    // entry must keep the function's calling interface.
    if (request.loopSwap == LoopSwap::Entries || entry)
        for (const std::string &e : swap.entries) {
            const llvm::StringRef of = loopEntryFunction(e);
            const auto at = std::find(request.owned.begin(), request.owned.end(), of);
            const llvm::Function *entry = lm->getFunction(e);
            if (at == request.owned.end() || !entry || entry->isDeclaration() ||
                memberAbiSignature(*entry) != translatedAbi[at - request.owned.begin()])
                out.abiChanged.push_back(e);
        }
    if (sites)
        if (llvm::Error err = checkLoopSwapSites(*lm, swap.entries.size(),
                                                 request.loopSwap == LoopSwap::LazySites))
            return fail(llvm::toString(std::move(err)));
    out.abiStable = out.abiChanged.empty();
    if (hot) {
        std::vector<std::string> defined = names.bodies;
        defined.insert(defined.end(), swap.entries.begin(), swap.entries.end());
        const std::string refusal = hotObjectRefusal(out.object->getMemBufferRef(), defined);
        if (!refusal.empty())
            return fail("tier-1 object refused (CGEN_107): " + refusal);
    }
    // The object names the profile block only if at least one probe was placed.
    if (!profile.empty())
        settleProfileLayout(profile, profilePoints,
                            !request.owned.empty() &&
                                std::find(names.externalNames.begin(), names.externalNames.end(),
                                          std::string(kUnitProfilePrefix) + request.owned.front()) !=
                                    names.externalNames.end());
    out.profile = std::move(profile);
    out.profileApplied = profileApplied;
    out.profileApplied.armsEmitted = profilePoints.armsEmitted;
    out.profileApplied.armsInlined = profilePoints.armsInlined;
    out.bodies = std::move(names.bodies);
    out.swap = std::move(swap);
    out.gcReport = std::move(info.gcReport);
    out.externalNames = std::move(names.externalNames);
    out.diagnostics = std::move(llvmDiags.warnings);
    return std::move(out);
}

llvm::Expected<ProfileLayout> profileCensus(mlir::ModuleOp unitModule, const UnitRequest &request) {
    llvm::LLVMContext ctx;
    std::unique_ptr<llvm::Module> lm = mlir::translateModuleToLLVMIR(
        unitModule, ctx, request.moduleName, /*disableVerification=*/true);
    if (!lm)
        return llvm::make_error<LoweringError>(LoweringStage::Backend,
                                               request.moduleName + ": translation failed");
    if (llvm::Function *mf = lm->getFunction("main"))
        mf->setName("eco_main");
    if (hasReachabilityStamp(*lm))
        if (llvm::Error err = finishReachability(*lm, {}, /*partition=*/true))
            return llvm::make_error<LoweringError>(LoweringStage::Backend,
                                                   request.moduleName + ": " + llvm::toString(std::move(err)));
    ProfileLayout layout;
    numberProfileSites(*lm, request.owned, kTierProfileUnitWordsMax, layout, nullptr);
    return std::move(layout);
}

llvm::Expected<std::string> feedbackCensus(mlir::ModuleOp unitModule, const UnitRequest &request,
                                           ProfileApplied *applied) {
    auto fail = [&](const std::string &what) -> llvm::Error {
        return llvm::make_error<LoweringError>(LoweringStage::Backend, request.moduleName + ": " + what);
    };
    llvm::LLVMContext ctx;
    std::unique_ptr<llvm::Module> lm = mlir::translateModuleToLLVMIR(
        unitModule, ctx, request.moduleName, /*disableVerification=*/true);
    if (!lm)
        return fail("translation failed");
    if (llvm::Function *mf = lm->getFunction("main"))
        mf->setName("eco_main");
    if (hasReachabilityStamp(*lm))
        if (llvm::Error err = finishReachability(*lm, {}, /*partition=*/true))
            return fail(llvm::toString(std::move(err)));
    ProfileApplied done;
    if (request.feedback)
        done = applyUnitFeedback(*lm, request.owned, *request.feedback);
    if (applied)
        *applied = done;
    if (request.loopSwap == LoopSwap::Entries)
        addLoopEntries(*lm, request.owned);
    else if (request.loopSwap == LoopSwap::Entry) {
        auto one = addLoopEntry(*lm, request.owned, request.loopEntry);
        if (!one)
            return fail(llvm::toString(one.takeError()));
    }
    std::string text;
    llvm::raw_string_ostream os(text);
    lm->print(os, nullptr);
    os.flush();
    return std::move(text);
}

llvm::Expected<std::vector<LoopCensusRow>> loopSwapCensus(mlir::ModuleOp unitModule,
                                                          const UnitRequest &request,
                                                          std::string *dump) {
    llvm::LLVMContext ctx;
    std::unique_ptr<llvm::Module> lm = mlir::translateModuleToLLVMIR(
        unitModule, ctx, request.moduleName, /*disableVerification=*/true);
    if (!lm)
        return llvm::make_error<LoweringError>(LoweringStage::Backend,
                                               request.moduleName + ": translation failed");
    if (llvm::Function *mf = lm->getFunction("main"))
        mf->setName("eco_main");
    std::vector<LoopCensusRow> rows;
    for (const std::string &n : request.owned) {
        llvm::Function *f = lm->getFunction(n);
        if (!f || f->isDeclaration())
            continue;
        const LoopSwapPlan plan = planLoopSwaps(*f);
        if (dump && plan.found) {
            llvm::raw_string_ostream os(*dump);
            f->print(os);
        }
        for (const LoopSwapLoop &loop : plan.loops) {
            LoopCensusRow r;
            r.function = n;
            r.number = loop.number;
            r.liveIns = (unsigned)loop.liveIns.size();
            for (const LoopSwapLiveIn &in : loop.liveIns)
                r.slots += in.slot >= 0;
            r.localAllocas = (unsigned)loop.localAllocas.size();
            rows.push_back(std::move(r));
        }
        for (const LoopSwapRefusal &refused : plan.refused) {
            LoopCensusRow r;
            r.function = n;
            r.number = refused.number;
            r.depth = refused.depth;
            r.refusal = refused.reason;
            rows.push_back(std::move(r));
        }
    }
    return std::move(rows);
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
    for (const std::string &n : report.allDefs) {
        if (stamped_.contains(n) && !stampedHere.contains(n))
            return llvm::createStringError(std::errc::invalid_argument,
                                           "the tier-1 body of '%s' lost the gc-leaf stamp its "
                                           "tier-0 body has (CGEN_072 X, CGEN_107)",
                                           n.c_str());
        // The ledger never holds a loop entry itself, so look up its function instead.
        if (const llvm::StringRef of = loopEntryFunction(n);
            !of.empty() && stamped_.contains(of) && !stampedHere.contains(n))
            return llvm::createStringError(std::errc::invalid_argument,
                                           "the loop entry '%s' lacks the gc-leaf stamp the "
                                           "tier-0 body of its function has (CGEN_072 X, CGEN_109)",
                                           n.c_str());
    }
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
