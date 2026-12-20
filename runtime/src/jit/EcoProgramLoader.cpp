//===- EcoProgramLoader.cpp - Load a whole program into the lazy JIT ------===//

#include "EcoProgramLoader.h"

#include "EcoJITLink.h"
#include "EcoJitTls.h"

#include "EcoBackend.h"
#include "EcoPipeline.h"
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

#include <cstdlib>
#include <memory>
#include <mutex>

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
    mlir::OwningOpRef<mlir::ModuleOp> &module = prepared.module;
    {
        auto s = scope("MLIR parse + verify");
        llvm::SourceMgr sm;
        sm.AddNewSourceBuffer(std::move(mlir), llvm::SMLoc());
        module = mlir::parseSourceFile<mlir::ModuleOp>(sm, context);
        if (!module || mlir::failed(mlir::verify(*module)))
            return loadError(LoweringStage::Parse, "Failed to parse or verify MLIR source");
    }

    // 2. The executable's closed-world pipeline (CGEN_081).
    if (!options.closedWorld)
        return loadError(LoweringStage::Pipeline, "open world is not supported");
    {
        auto s = scope("MLIR lowering pipeline");
        if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(),
                                                   options.stats)))
            return loadError(LoweringStage::Pipeline, "Lowering pipeline failed");
    }

    // 3-4. Compact calls (the module is frozen from here on) and the plan.
    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering)
        return loadError(LoweringStage::Plan, llvm::toString(lowering.takeError()));
    prepared.lowering = *lowering;
    {
        auto s = scope("JIT unit plan");
        eco::prepareSplitSource(*module);
        auto p = eco::buildUnitPlan(*module, lowering->unitMaxOps);
        if (!p)
            return loadError(LoweringStage::Plan, llvm::toString(p.takeError()));
        prepared.plan = std::move(*p);
    }
    if (prepared.plan.index.byName.find("eco_main") == prepared.plan.index.byName.end())
        return loadError(LoweringStage::Plan, "the program has no main");
    return std::move(prepared);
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

    // 1-4. Parse, the pipeline, the plan.
    auto prepared = prepareLoweringModule(std::move(mlir), withLinker);
    if (!prepared)
        return prepared.takeError();
    std::unique_ptr<mlir::MLIRContext> context = std::move(prepared->context);
    mlir::OwningOpRef<mlir::ModuleOp> module = std::move(prepared->module);
    UnitPlan plan = std::move(prepared->plan);
    const ObjectLoweringOptions lowering = prepared->lowering;

    // 5. The object engine with the symbol table, and the up-front check of
    // every external declaration (a missing kernel is named before main).
    // The TLS offsets come from the decision the lowering options took
    // (CGEN_104); a caller's own `hostTls` is overwritten. The two must agree:
    // on RuntimeDyld an inline-TLS unit would link silently wrong.
    withLinker.engine.hostTls = decideHostTls(withLinker.engine, nullptr);
    if (llvm::Error err = checkInlineTlsAgreement(lowering.jitInlineTls, withLinker.engine.hostTls))
        return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    auto jit = EcoJIT::create(withLinker.engine);
    if (!jit)   // the slab, the linker or a link plugin (15's jitdump), not the symbol table
        return loadError(LoweringStage::Link, llvm::toString(jit.takeError()));
    if (llvm::Error err = eco::registerRuntimeSymbols(**jit))
        return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    if (llvm::Error err = (*jit)->expectExternalNames(eco::externalDeclarationNames(*module)))
        return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));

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
    eo.tierLoopRequestAfter = options.tierLoopRequestAfter;
    eo.tierSwap = options.tierSwap;
    eo.verbose = options.verbose;
    eo.fatalPrefix = options.fatalPrefix;
    eo.lateFailure = options.lateFailure;
    eo.compileThreadHooks = options.compileThreadHooks;
    eo.publishHooks = options.publishHooks;
    eo.unitCache = options.unitCache;
    eo.stats = options.stats;
    eo.epochMonotonicNs = options.epochMonotonicNs;
    auto engine = LazyEngine::create(std::move(context), std::move(module), std::move(plan),
                                     lowering, std::move(*jit), std::move(eo));
    if (!engine)
        return engine.takeError();
    if (options.beforeStart)
        options.beforeStart(**engine);
    if (llvm::Error err = (*engine)->start())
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
    return std::move(linked);
}

} // namespace eco::jit
