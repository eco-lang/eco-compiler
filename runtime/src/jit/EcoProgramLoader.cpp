//===- EcoProgramLoader.cpp - Load a whole program into the lazy JIT ------===//

#include "EcoProgramLoader.h"

#include "EcoJITLink.h"
#include "EcoProgramItems.h"
#include "EcoProgramStore.h"
#include "EcoJitTls.h"

#include "EcoBackend.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "EcoSpeculation.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"
#include "LoweringStats.h"
#include "RuntimeSymbols.h"

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"

#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"

#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

namespace eco { void linkEcoGCStrategy(); }

namespace eco::jit {

namespace {

llvm::Error loadError(LoweringStage stage, std::string text) {
    return llvm::make_error<LoweringError>(stage, std::move(text));
}

// Initialises LLVM's native target, its assembly printer, eco's codegen
// defaults and the eco GC strategy, once per process.
void initialiseLlvmOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        // Inline assembly is parsed when a unit is emitted.
        llvm::InitializeNativeTargetAsmParser();
        eco::setDefaultCodegenOptions();
        eco::linkEcoGCStrategy();
    });
}

// Whether ECO_JIT_EAGER is set to exactly 1.
bool eagerFromEnvironment() {
    const char *e = std::getenv("ECO_JIT_EAGER");
    return e && e[0] == '1' && e[1] == '\0';
}

} // namespace

llvm::StringRef lazyUnsupportedReason() {
#if defined(__x86_64__) && defined(__linux__)
    return "";
#else
    return "platform";
#endif
}

llvm::Expected<ObjectLoweringOptions> objectLoweringOptionsFor(const LoadOptions &options) {
    ObjectLoweringOptions o;
    o.optLevel = std::min(options.optLevel, 3u);
    o.flavour = ObjectFlavour::Jit;
    auto cap = unitMaxOpsFromEnvironment();
    if (!cap)
        return cap.takeError();
    o.unitMaxOps = *cap;
    o.verbose = options.verbose;
    // Under JITLink the data unit is linked as slices (step 0's configuration
    // B, plans/eco-run-jit-11-jitlink.md): this changes the data objects.
    auto linker = selectJITLinker(options.engine.linker);
    if (!linker)
        return linker.takeError();
    if (options.dataSliceGlobals && *linker != JITLinkerKind::JITLink)
        return llvm::createStringError("LoadOptions::dataSliceGlobals needs the JITLink linker");
    if (options.dataSliceGlobals && *options.dataSliceGlobals == 0)
        return llvm::createStringError("LoadOptions::dataSliceGlobals must be at least 1");
    if (*linker == JITLinkerKind::JITLink)
        o.dataSliceGlobals = options.dataSliceGlobals.value_or(kJITLinkDataSliceGlobals);
    // Inline TLS in every unit where the engine can bind it (CGEN_104): one
    // value per run, the one `loadProgram` gives the engine as offsets.
    o.jitInlineTls = decideHostTls(options.engine, nullptr).has_value();
    return o;
}

llvm::Expected<EngineKeyFacts> engineKeyFacts(const LoadOptions &options) {
    EngineKeyFacts f;
    auto linker = selectJITLinker(options.engine.linker);
    if (!linker)
        return linker.takeError();
    f.linker = jitLinkerName(*linker);
    EcoJITOptions engine = options.engine;
    engine.linker = *linker;   // as loadProgram resolves it
    if (auto off = decideHostTls(engine, nullptr)) {
        f.inlineTls = true;
        f.tlsBumpState = off->bumpState;
        f.tlsRootSp = off->rootSp;
    }
    return f;
}

bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error) {
    llvm::SmallVector<llvm::StringRef, 8> words;
    flags.split(words, ' ', -1, /*KeepEmpty=*/false);
    for (llvm::StringRef w : words) {
        w = w.trim();
        if (w.empty())
            continue;
        if (w.size() == 3 && w.starts_with("-O") && w[2] >= '0' && w[2] <= '3') {
            options.optLevel = (unsigned)(w[2] - '0');
        } else if (w == "--eager") {
            options.eager = true;
        } else if (llvm::StringRef v = w; v.consume_front("--jit-threads=")) {
            unsigned n;
            if (v.getAsInteger(10, n) || n > kMaxJitThreads) {
                error = "--jit-threads takes a number from 0 to 256, not '" + v.str() + "'";
                return false;
            }
            options.jitThreads = n;
        } else if (llvm::StringRef v = w; v.consume_front("--speculate=")) {
            if (!parseSpeculatePolicy(v.str(), options.speculate)) {
                error = "--speculate expects off, plan or refs";
                return false;
            }
        } else if (llvm::StringRef v = w; v.consume_front("--tier=")) {
            if (!parseTierPolicy(v.str(), options.tier)) {
                error = "--tier expects off or on";
                return false;
            }
        } else {
            error = "unknown flag '" + w.str() +
                    "' (accepted: -O0..-O3, --eager, --jit-threads=<n>, "
                    "--speculate=off|plan|refs, --tier=off|on)";
            return false;
        }
    }
    return true;
}

namespace {

/**
 * The up-front external-name check on a thread of its own (tiering 12, B4; U12): it walks the
 * module for its external declarations and looks each up in the JIT's symbol table while the
 * engine is created and started, and `join` waits for it before main. It reads only: the frozen
 * module, the session's symbol pool and the table, complete before it starts. Started like a
 * compile thread for the crash reporter (SYS_011); a fatal error on it ends the run with 125, as
 * on the main thread before (SYS_009 unchanged).
 */
// The top-level operations from which the check job walks the module in parallel (R-B39).
constexpr size_t kParallelWalkMinOps = 4096;

class ExternCheckJob {
public:
    ~ExternCheckJob() { joinThread(); }

    // Starts the check of `module` against `jit`. With `hold` (test hosts,
    // ECO_RUN_TIER_TEST_HOLD=extern-check) the job waits until `join` is called, so every other
    // start-up stage has finished or failed before it looks.
    // `known`: the names from the program cache's `externs` item (tiering 12); without it the job
    // walks the module for them.
    void start(EcoJIT &jit, mlir::ModuleOp module, const CompileThreadHooks &hooks, bool hold,
               std::optional<std::vector<std::string>> known) {
        started_ = true;
        const bool parallel = !known && module && module.getBody()->getOperations().size() >= kParallelWalkMinOps;
        thread_ = std::thread([this, &jit, module, hooks, hold, parallel, known = std::move(known)] {
            if (hooks.threadStarted)
                hooks.threadStarted();
            if (hold) {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return joining_; });
            }
            const auto t0 = std::chrono::steady_clock::now();
            // R-B39: in parts on the context's pool for a large module only; a small one is
            // walked faster than the pool's threads start.
            names_ = known ? *known : eco::externalDeclarationNames(module, parallel);
            if (llvm::Error err = jit.expectExternalNames(names_)) {
                failed_ = true;
                message_ = llvm::toString(std::move(err));
            }
            ran_ = std::chrono::steady_clock::now() - t0;
            if (hooks.threadEnding)
                hooks.threadEnding();
        });
    }

    // Waits for the job (at most once); returns its error, the run's stage-Symbols error of
    // before, or success. Idempotent.
    llvm::Error join() {
        joinThread();
        if (!failed_)
            return llvm::Error::success();
        return loadError(LoweringStage::Symbols, message_);
    }

    bool started() const { return started_; }
    std::chrono::steady_clock::duration ran() const { return ran_; }
    // The names checked; valid after `join`.
    const std::vector<std::string> &names() const { return names_; }

private:
    void joinThread() {
        if (!thread_.joinable())
            return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            joining_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }

    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool joining_ = false;
    bool started_ = false;
    bool failed_ = false;   // written by the job, read after the join
    std::string message_;
    std::vector<std::string> names_;   // written by the job, read after the join
    std::chrono::steady_clock::duration ran_{};
};

/**
 * What the program cache gave this run (tiering 12, A3): the module (or nothing: a miss of the
 * whole set) and each item it could decode.
 */
struct CachedProgramSet {
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    ObjectLoweringOptions lowering;
    Digest setId{};
    bool moduleHit = false, planHit = false, factsHit = false, externsHit = false;
    std::optional<UnitPlan> plan;
    std::unique_ptr<SplitFacts> facts;
    std::optional<std::vector<std::string>> externs;
    // The set's unit manifest (A4): loaded with the module, else empty (a new set, C12).
    std::shared_ptr<ProgramManifest> manifest = std::make_shared<ProgramManifest>();
    uint64_t manifestLoaded = 0;
    bool manifestHit = false;
    // A5: when plan, facts and externs all loaded, the module is parsed on a loader thread
    // (`module` stays null; the facts are bound by the loader).
    std::shared_ptr<ProgramModuleLoad> moduleLoad;
    bool hasModule() const { return module || moduleLoad; }
    // A5 (S9): the set's `tierfacts` item, undecoded (decoded by `prepareTier` on a tier thread,
    // only when a unit is hot in this run), or null.
    std::unique_ptr<llvm::MemoryBuffer> tierFacts;
};

// Loads the set of `key` in A3's order: the module (its bytes give the set id), then the plan, the
// base facts and the external names of that set. A file that does not decode is reported to the
// cache, which removes it; a missing module is a miss of the whole set. Never fails the run.
CachedProgramSet loadCachedProgramSet(ProgramCache &cache, const ProgramKey &key,
                                      const LoadOptions &options,
                                      std::unique_ptr<llvm::MemoryBuffer> &source) {
    auto scope = [&](const char *name) {
        return options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, name)
                             : std::unique_ptr<LoweringStats::Scope>();
    };
    CachedProgramSet set;
    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering) {   // the cold path reports it
        llvm::consumeError(lowering.takeError());
        return set;
    }
    auto all = scope("start: program cache");
    std::optional<LoadedProgramModule> loaded;
    {
        auto s = scope("  start: program module read");
        loaded = cache.loadModule(key);
    }
    if (!loaded)
        return set;
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    set.context = std::make_unique<mlir::MLIRContext>(registry);
    eco::loadRequiredDialects(*set.context);
    set.context->allowUnregisteredDialects();
    eco::registerSplitTranslations(*set.context);
    // Every dialect is loaded before a loader thread parses in this context (loading one is not
    // thread-safe; the engine's `create` would load the rest later).
    set.context->loadAllAvailableDialects();
    set.lowering = *lowering;
    set.setId = loaded->setId;
    auto s = scope("  start: program items");
    if (auto bytes = cache.load(key, ProgramItem::Plan, set.setId)) {
        auto plan = decodeUnitPlan(bytes->getBuffer());
        if (plan && plan->maxOps == set.lowering.unitMaxOps) {
            set.plan = std::move(*plan);
            set.planHit = true;
        } else {
            cache.loadFailed(key, ProgramItem::Plan,
                             plan ? std::string("another unit cap") : llvm::toString(plan.takeError()));
        }
    }
    if (auto bytes = cache.load(key, ProgramItem::Facts, set.setId)) {
        auto facts = decodeSplitFactsUnbound(set.context.get(), bytes->getBuffer());
        if (facts) {
            set.facts = std::move(*facts);
            set.factsHit = true;
        } else {
            cache.loadFailed(key, ProgramItem::Facts, llvm::toString(facts.takeError()));
        }
    }
    set.tierFacts = cache.load(key, ProgramItem::TierFacts, set.setId);
    if (auto bytes = cache.load(key, ProgramItem::Manifest, set.setId)) {
        if (llvm::Error err = set.manifest->decode(bytes->getBuffer())) {
            cache.loadFailed(key, ProgramItem::Manifest, llvm::toString(std::move(err)));
        } else {
            set.manifestHit = true;
            set.manifestLoaded = set.manifest->generation();
        }
    }
    if (auto bytes = cache.load(key, ProgramItem::Externs, set.setId)) {
        auto names = decodeExternNames(bytes->getBuffer());
        if (names) {
            set.externs = std::move(*names);
            set.externsHit = true;
        } else {
            cache.loadFailed(key, ProgramItem::Externs, llvm::toString(names.takeError()));
        }
    }
    s.reset();
    // A5: the module on a loader thread when start-up needs it only for misses, else here.
    if (set.planHit && set.factsHit && set.externsHit && !options.startupEager) {
        ProgramModuleLoad::Options lo;
        lo.bytes = std::move(loaded->bytes);
        lo.context = set.context.get();
        lo.facts = set.facts.get();
        lo.hooks = options.compileThreadHooks;
        lo.hold = options.moduleLoadHold;
        lo.stats = options.stats;
        lo.onFailure = [&cache, key](const std::string &why) {
            cache.loadFailed(key, ProgramItem::Module, why);
        };
        // R-B38: the input, kept until the latch opens, and today's cold path on it.
        lo.source = std::move(source);
        lo.coldPath = [ctx = set.context.get(), opts = options](std::unique_ptr<llvm::MemoryBuffer> in) {
            return parseAndPrepareSource(std::move(in), *ctx, opts, nullptr);
        };
        lo.failParseForTest = options.moduleLoadFailParse;
        set.moduleLoad = ProgramModuleLoad::start(std::move(lo));
        set.moduleHit = true;
        return set;
    }
    {
        auto p = scope("  start: program module parse");
        auto module = readProgramModule(loaded->bytes->getMemBufferRef(), *set.context);
        if (!module) {
            cache.loadFailed(key, ProgramItem::Module, llvm::toString(module.takeError()));
            return CachedProgramSet();
        }
        set.module = std::move(*module);
    }
    set.moduleHit = true;
    if (set.facts) {
        if (llvm::Error err = bindSplitFacts(*set.facts, *set.module)) {
            cache.loadFailed(key, ProgramItem::Facts, llvm::toString(std::move(err)));
            set.facts.reset();
            set.factsHit = false;
        }
    }
    return set;
}

} // namespace

llvm::Expected<PreparedLowering> prepareLoweringModule(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                                       const LoadOptions &options) {
    initialiseLlvmOnce();
    auto scope = [&](const char *name) {
        return options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, name)
                             : std::unique_ptr<LoweringStats::Scope>();
    };
    PreparedLowering prepared;

    // 1. Parse and verify. The context runs MLIR's passes and the units'
    // extraction on several threads.
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    prepared.context = std::make_unique<mlir::MLIRContext>(registry);
    mlir::MLIRContext *context = prepared.context.get();
    eco::loadRequiredDialects(*context);
    context->allowUnregisteredDialects();
    auto module = parseAndPrepareSource(std::move(mlir), *context, options, options.stats);
    if (!module)
        return module.takeError();
    prepared.module = std::move(*module);

    // 4. The plan.
    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering)
        return loadError(LoweringStage::Plan, llvm::toString(lowering.takeError()));
    prepared.lowering = *lowering;
    {
        auto s = scope("JIT unit plan");
        auto p = eco::buildUnitPlan(*prepared.module, lowering->unitMaxOps);
        if (!p)
            return loadError(LoweringStage::Plan, llvm::toString(p.takeError()));
        prepared.plan = std::move(*p);
    }
    if (prepared.plan.index.byName.find("eco_main") == prepared.plan.index.byName.end())
        return loadError(LoweringStage::Plan, "the program has no main");
    return std::move(prepared);
}

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
parseAndPrepareSource(std::unique_ptr<llvm::MemoryBuffer> mlir, mlir::MLIRContext &ctx,
                      const LoadOptions &options, LoweringStats *stats) {
    auto scope = [&](const char *name) {
        return stats ? std::make_unique<LoweringStats::Scope>(*stats, name)
                     : std::unique_ptr<LoweringStats::Scope>();
    };
    mlir::MLIRContext *context = &ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    {
        auto s = scope("MLIR parse + verify");
        llvm::SourceMgr sm;
        sm.AddNewSourceBuffer(std::move(mlir), llvm::SMLoc());
        {
            // A bundle of fragments is merged into one module (eco::loadProgramModule);
            // the module is verified once, below.
            auto p = scope("  start: parse");
            module = eco::loadProgramModule(sm, mlir::ParserConfig(context, /*verifyAfterParse=*/false));
        }
        bool verified = false;
        if (module) {
            auto v = scope("  start: verify");
            verified = mlir::succeeded(mlir::verify(*module));
        }
        if (!module || !verified)
            return loadError(LoweringStage::Parse, "Failed to parse or verify MLIR source");
    }

    // 2. The executable's closed-world pipeline (CGEN_081).
    if (!options.closedWorld)
        return loadError(LoweringStage::Pipeline, "open world is not supported");
    {
        auto s = scope("MLIR lowering pipeline");
        if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(),
                                                   stats)))
            return loadError(LoweringStage::Pipeline, "Lowering pipeline failed");
    }

    // 3. Compact calls (the module is frozen from here on).
    {
        auto s = scope("JIT unit plan");
        eco::prepareSplitSource(*module);
    }
    return std::move(module);
}

llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options) {
    initialiseLlvmOnce();
    // The mode, the compile threads and the speculation policy (06 Design 6
    // and 11), first: a bad ECO_RUN_SPECULATE fails before any work.
    const bool eager = options.eager || eagerFromEnvironment() || !lazyUnsupportedReason().empty();
    const unsigned threads = effectiveJitThreads(options.jitThreads, availableCpuCount());
    std::string speculateError;
    SpeculatePolicy speculate =
        resolveSpeculatePolicy(options.speculate, !eager, threads, speculateError);
    if (!speculateError.empty())
        return loadError(LoweringStage::Pipeline, speculateError);
    // Tiering (plans/eco-run-tiering-05-hot-sampler.md, Design 7): the policy
    // and theta, resolved before any work for the same reason. The default
    // detector counts (CGEN_108) and asks nothing of the system; a sampling
    // detector (test hosts) also asks for the sample signal, the sample timer
    // and that no tracer is attached (SYS_014).
    std::string tierError;
    TierOff tierOff = TierOff::Default;
    const TierProbes probes = tierProbesFor(options.tierDetect, processTierProbes());
    const TierPolicy tier = resolveTierPolicyWith(options.tier, !eager, options.optLevel, threads,
                                                  probes, tierError, tierOff);
    if (!tierError.empty())
        return loadError(LoweringStage::Pipeline, tierError);
    if (options.tierHotCalls > kTierHotCallsMax)
        return loadError(LoweringStage::Pipeline,
                         "the hot call count " + std::to_string(options.tierHotCalls) +
                             " is above kTierHotCallsMax");
    const uint64_t tierHotNs = resolveTierHotNs(options.tierHotNs, tierError);
    if (!tierError.empty())
        return loadError(LoweringStage::Pipeline, tierError);
    // A test host's sync mode tiers each unit inside its first call's pause,
    // so nothing is lowered ahead.
    if (tier == TierPolicy::On && options.tierSync)
        speculate = SpeculatePolicy::Off;
    // The linker, once (ECO_JIT_LINKER, plans/eco-run-jit-11-jitlink.md): a
    // bad value fails before any work.
    auto linker = selectJITLinker(options.engine.linker);
    if (!linker)
        return loadError(LoweringStage::Pipeline, llvm::toString(linker.takeError()));
    LoadOptions withLinker = options;
    withLinker.engine.linker = *linker;

    // 1-4. Parse, the pipeline, the plan; or the prepared set from the program cache (tiering
    // 12, A3), whose module stands for steps 1-3 and whose items stand for the plan, the base
    // facts and the external names. A bad or missing item is computed as without the cache.
    CachedProgramSet cached;
    if (options.programCache && options.programKey)
        cached = loadCachedProgramSet(*options.programCache, *options.programKey, withLinker, mlir);
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    UnitPlan plan;
    ObjectLoweringOptions lowering;
    if (cached.hasModule()) {
        context = std::move(cached.context);
        module = std::move(cached.module);   // null under a background load (A5)
        lowering = cached.lowering;
        if (cached.plan) {
            plan = std::move(*cached.plan);
        } else {
            auto s = options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, "JIT unit plan")
                                   : nullptr;
            auto p = eco::buildUnitPlan(*module, lowering.unitMaxOps);
            if (!p)
                return loadError(LoweringStage::Plan, llvm::toString(p.takeError()));
            plan = std::move(*p);
        }
        if (plan.index.byName.find("eco_main") == plan.index.byName.end())
            return loadError(LoweringStage::Plan, "the program has no main");
    } else {
        auto prepared = prepareLoweringModule(std::move(mlir), withLinker);
        if (!prepared)
            return prepared.takeError();
        context = std::move(prepared->context);
        module = std::move(prepared->module);
        plan = std::move(prepared->plan);
        lowering = prepared->lowering;
    }

    // 5. The object engine with the symbol table, and the up-front check of
    // every external declaration (a missing kernel is named before main).
    // The TLS offsets come from the decision the lowering options took
    // (CGEN_104); a caller's own `hostTls` is overwritten. The two must agree:
    // on RuntimeDyld an inline-TLS unit would link silently wrong.
    withLinker.engine.hostTls = decideHostTls(withLinker.engine, nullptr);
    if (llvm::Error err = checkInlineTlsAgreement(lowering.jitInlineTls, withLinker.engine.hostTls))
        return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    auto scope = [&](const char *name) {
        return options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, name)
                             : std::unique_ptr<LoweringStats::Scope>();
    };
    auto jitScope = scope("start: JIT create");
    auto jit = EcoJIT::create(withLinker.engine);
    jitScope.reset();
    if (!jit)   // the slab, the linker or a link plugin (15's jitdump), not the symbol table
        return loadError(LoweringStage::Link, llvm::toString(jit.takeError()));
    {
        auto s = scope("start: runtime symbols");
        if (llvm::Error err = eco::registerRuntimeSymbols(**jit))
            return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    }
    // The external-name check: on its own thread (B4), joined before main; inline under the
    // start-up of before step 12 (ECO_RUN_TIER_TEST_STARTUP=eager).
    ExternCheckJob check;
    if (options.startupEager) {
        auto s = scope("start: external-name check");
        if (llvm::Error err = (*jit)->expectExternalNames(eco::externalDeclarationNames(*module)))
            return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    } else {
        // Every dialect loaded before the job reads the module: `LazyEngine::create` loads them
        // too, and loading one is not thread-safe beside a reader.
        context->loadAllAvailableDialects();
        check.start(**jit, module ? *module : mlir::ModuleOp(), options.compileThreadHooks,
                    options.externCheckHold, std::move(cached.externs));
    }
    // Joins the check (its wait is the `start: external-name check` row) and, when it found
    // missing names, returns its error in place of `other`: the user sees the message of before
    // whichever stage failed first (B4, error precedence).
    auto joinCheck = [&](llvm::Error other) -> llvm::Error {
        if (!check.started())
            return other;
        llvm::Error found = llvm::Error::success();
        {
            auto s = scope("start: external-name check");
            found = check.join();
        }
        if (options.stats)
            options.stats->record("  start: external-name check (job)", check.ran());
        if (found) {
            llvm::consumeError(std::move(other));
            return found;
        }
        return other;
    };

    // 6-8. The engine: stubs, data unit, start-up and pinned units (or all).
    LazyEngineOptions eo;
    eo.threads = threads;
    eo.eager = eager;
    eo.speculate = speculate;
    eo.speculationHeldBytes = options.speculationHeldBytes;
    eo.tier = tier;
    eo.tierOff = tierOff;
    eo.tierHotNs = tierHotNs;
    eo.coreSync = tier == TierPolicy::On;   // HEAP_105: the barrier is registered in start()
    eo.tierSelect = options.tierSelect;
    eo.tierDrainLimit = options.tierDrainLimit;
    eo.tierSync = options.tierSync;
    eo.tierHoldLower = options.tierHoldLower;
    eo.tierSeam = options.tierSeam;
    eo.tierDetect = options.tierDetect;
    eo.tierHotCalls = options.tierHotCalls;
    eo.tierCountScanNs = options.tierCountScanNs;
    eo.tierProfile = options.tierProfile;
    eo.tierProfileMin = options.tierProfileMin;
    eo.tierFeedbackFallback = options.tierFeedbackFallback;
    eo.runProfile = options.runProfile;
    eo.runProfileUse = options.runProfileUse;
    eo.runProfileTrust = options.runProfileTrust;
    eo.tierLoopRequestAfter = options.tierLoopRequestAfter;
    eo.tierSwap = options.tierSwap;
    eo.startupEager = options.startupEager;
    eo.verbose = options.verbose;
    eo.fatalPrefix = options.fatalPrefix;
    eo.lateFailure = options.lateFailure;
    eo.compileThreadHooks = options.compileThreadHooks;
    eo.publishHooks = options.publishHooks;
    eo.unitCache = options.unitCache;
    eo.stats = options.stats;
    eo.epochMonotonicNs = options.epochMonotonicNs;
    eo.beforeCreateFails = [&check] { (void)llvm::consumeError(check.join()); };
    eo.prebuiltFacts = std::move(cached.facts);
    if (options.programCache && options.programKey)
        eo.manifest = cached.manifest;
    eo.manifestVerifyKeys = options.manifestVerifyKeys;
    eo.moduleLoad = cached.moduleLoad;
    if (options.programCache && options.programKey && cached.hasModule()) {   // A5 (S9)
        eo.cachedTierFacts = std::move(cached.tierFacts);
        eo.storeTierFacts = !eo.cachedTierFacts;
        ProgramCache *pc = options.programCache;
        const ProgramKey pk = *options.programKey;
        eo.tierFactsBad = [pc, pk](const std::string &why) { pc->loadFailed(pk, ProgramItem::TierFacts, why); };
    } else if (options.programCache && options.programKey) {
        eo.storeTierFacts = true;   // a new set: stored once its module is
    }
    auto createScope = scope("start: engine create");
    auto engine = LazyEngine::create(std::move(context), std::move(module), std::move(plan),
                                     lowering, std::move(*jit), std::move(eo));
    createScope.reset();
    if (!engine)
        return joinCheck(engine.takeError());
    if (options.beforeStart)
        options.beforeStart(**engine);
    if (llvm::Error err = joinCheck((*engine)->start()))
        return std::move(err);

    LinkedProgram linked;
    linked.engine = std::move(*engine);
    linked.entry = reinterpret_cast<int64_t (*)()>(linked.engine->address("eco_main"));
    if (uint64_t init = linked.engine->address("__eco_init_globals"))
        linked.initGlobals = reinterpret_cast<void (*)()>(init);
    linked.lazy = linked.engine->lazy();
    linked.compileThreads = linked.engine->compileThreads();
    linked.pinnedUnits = linked.engine->pinnedUnits();
    linked.speculate = linked.engine->speculatePolicy();
    linked.speculativeThreads = linked.engine->speculativeThreads();
    linked.tier = linked.engine->tierPolicy();
    linked.tierOff = linked.engine->tierOff();
    linked.tierThreads = linked.engine->tierThreads();

    // Tiering 12, A3: the items this run computed go to the program cache, off the critical path,
    // now that they made a working start.
    if (options.programCache && options.programKey) {
        ProgramStoreJob job;
        job.cache = options.programCache;
        job.key = *options.programKey;
        job.module = linked.engine->frozenModule();   // null under a background load (A5)
        job.plan = &linked.engine->plan();
        job.facts = &linked.engine->baseFacts();
        job.storeModule = !cached.moduleHit;
        job.setId = cached.setId;
        job.storePlan = !cached.planHit;
        job.storeFacts = !cached.factsHit;
        job.storeExterns = !cached.externsHit;
        if (job.storeExterns) {
            if (check.started())
                job.externs = check.names();
            else
                job.externs = eco::externalDeclarationNames(job.module);
        }
        job.hooks = options.compileThreadHooks;
        job.hold = options.programStoreHold;
        job.manifest = cached.manifest;
        job.manifestLoaded = cached.manifestLoaded;
        linked.manifest = cached.manifest;
        linked.programStore = ProgramStore::start(std::move(job));
        if (linked.programStore) {   // A5 (S9): the tier facts, when a tier thread builds them
            std::weak_ptr<ProgramStore> store = linked.programStore;
            linked.engine->setTierFactsSink([store](std::string bytes) {
                if (auto s = store.lock())
                    s->offerTierFacts(std::move(bytes));
            });
        }
        if (options.verbose) {
            std::string line = options.fatalPrefix + "cache: program " +
                               options.programKey->hex().substr(0, 12) + ": ";
            if (!cached.moduleHit) {
                line += "miss (stored after start)";
            } else {
                line += "hit (module";
                std::string missed;
                for (auto [hit, name] : {std::pair{cached.planHit, "plan"}, {cached.factsHit, "facts"},
                                         {cached.externsHit, "externs"}})
                    (hit ? line : missed) += std::string(" ") + name;
                line += ")";
                line += cached.manifestHit
                            ? ", manifest of " + std::to_string(cached.manifest->size()) + " entries"
                            : ", no manifest";
                if (cached.moduleLoad)
                    line += ", module loaded in the background";
                if (!missed.empty())
                    line += "; missed:" + missed + " (stored after start)";
            }
            llvm::errs() << line << "\n";
        }
    }
    return std::move(linked);
}

} // namespace eco::jit
