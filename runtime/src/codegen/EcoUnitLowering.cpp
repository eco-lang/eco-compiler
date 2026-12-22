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
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SmallVectorMemoryBuffer.h"
#include "llvm/Support/xxhash.h"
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

unsigned dataSliceCount(uint64_t definitions, unsigned perSlice) {
    uint64_t slices = 1;
    while (slices * perSlice < definitions)
        slices *= 2;
    return (unsigned)slices;
}

unsigned dataSliceOf(llvm::StringRef name, unsigned slices) {
    if (slices <= 1)
        return 0;
    const unsigned bits = llvm::Log2_32(slices);
    return (unsigned)(llvm::xxh3_64bits(name) >> (64 - bits));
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
    // Keep the definitions of this slice (by name, B8a); the rest become hidden
    // declarations, an array one with length 0 (B8c). The clone is already in
    // name order (cloneUnitModule).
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
    // Sites are tier 0's, entries tier 1's, and the data unit has no loop (CGEN_109).
    if (request.loopSwap != LoopSwap::None) {
        if (request.owned.empty())
            return fail("the data unit carries no loop-swap form (CGEN_109)");
        if (hot && request.loopSwap == LoopSwap::Sites)
            return fail("a tier-1 request carries no swap sites (CGEN_109)");
        if (!hot && request.loopSwap == LoopSwap::Entries)
            return fail("a tier-0 request carries no loop entries (CGEN_109)");
        // The lazy forms (CGEN_110): lazy sites at tier 0, one entry at tier 1
        // (uncounted, as every tier-1 request is), named by `loopEntry`.
        if (hot && request.loopSwap == LoopSwap::LazySites)
            return fail("a tier-1 request carries no lazy swap sites (CGEN_110)");
        if (!hot && request.loopSwap == LoopSwap::Entry)
            return fail("a tier-0 request carries no loop entry (CGEN_110)");
        if (request.loopSwap == LoopSwap::Entry && request.loopEntry.empty())
            return fail("an entry request names no loop entry (CGEN_110)");
    }
    if (request.loopSwap != LoopSwap::Entry && !request.loopEntry.empty())
        return fail("a loop entry is named without the entry form (CGEN_110)");
    // Only a tier-0 code unit records a profile, and only tier 1 is told one
    // (CGEN_112).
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
    // The profile's numbering (CGEN_112), here, where both tiers have the
    // same IR: before the loop-swap transforms and every backend pass.
    ProfileLayout profile;
    ProfilePoints profilePoints;
    if (request.profiling != UnitProfiling::None)
        numberProfileSites(*lm, request.owned, kTierProfileUnitWordsMax, profile, &profilePoints);
    // The tier-1 feedback (CGEN_113, Design 8): the arms as call-site
    // attributes, here, before the loop-swap transforms (whose loop entries
    // then clone them) and every backend pass. No instruction.
    ProfileApplied profileApplied;
    if (request.feedback)
        profileApplied = applyUnitFeedback(*lm, request.owned, *request.feedback);
    // Loop swapping (CGEN_109), on the translated IR, which is the same for
    // both tiers: swap sites at tier 0, loop entries at tier 1.
    // The lazy forms (CGEN_110): lazy sites at tier 0; one loop entry, the
    // object's only definition, at tier 1.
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
    // The functions this changed or made must be valid IR before the backend
    // runs on them (the translation's own verification is off in release).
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
    // An entry object exports its entry alone: its members are import copies
    // or declarations now, and it has no bodies (CGEN_110).
    if (!entry)
        info.exports = request.owned;
    if (request.loopSwap == LoopSwap::Entries || entry)   // the entries are reached from outside too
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
    // Tier 1 with feedback: the side table carries the arm calls (CGEN_113).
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
    for (size_t k = 0; k < names.owned.size(); ++k) {
        const llvm::Function *body =
            k < names.bodies.size() ? lm->getFunction(names.bodies[k]) : nullptr;
        if (!body || translatedAbi[k].empty() || memberAbiSignature(*body) != translatedAbi[k])
            out.abiChanged.push_back(request.owned[k]);
    }
    // A loop entry has its function's calling interface too: a swap site
    // reaches it by a tail call of the function's own type.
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
    // The layout says what the object does (CGEN_112): lost sites marked, and
    // no words when every site was lost and so no probe names the block.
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
        // A loop entry (CGEN_109) takes over a call of its function's tier-0
        // body in the middle: where that body is stamped, its callers have
        // no safepoint at the call, so the entry must not collect either.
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
