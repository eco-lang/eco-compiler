//===- EcoProgramLoader.cpp - Load a whole program into the lazy JIT ------===//
//
// Besides the engine's own threads, two others can use the program while the loading thread creates and starts the
// engine, and most of the care taken below is about them.
//
// The external-name check, `ExternCheckJob`, looks up the names that `externalDeclarationNames` lists, while the
// loading thread creates and starts the engine. It uses the object engine and, unless the names came from the program
// cache, the module and its context, so it is joined before any of these is destroyed. When the engine cannot be
// created, `LazyEngine::create` would destroy them, so it calls `beforeCreateFails` first, which joins the check.
//
// The background load of a cached module, `ProgramModuleLoad`, creates the module in a context that others use at the
// same time. Loading a dialect into a context is not safe beside other users of it. Every dialect is therefore loaded
// before either thread starts.
//
//===----------------------------------------------------------------------===//

#include "EcoProgramLoader.h"

#include "../codegen/Passes/EcoSymbolScan.h"

#include "EcoJITLink.h"
#include "EcoProgramItems.h"
#include "EcoProgramStore.h"
#include "EcoJitTls.h"

#include "EcoBackend.h"
#include "EcoPipeline.h"
#include "EcoProgramCompare.h"
#include "EcoProgramModule.h"
#include "EcoProgramParts.h"
#include "EcoSpeculation.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"
#include "LoweringStats.h"
#include "RuntimeSymbols.h"

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"

#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

// `linkEcoGCStrategy` registers eco's garbage collection strategy with LLVM.
namespace eco { void linkEcoGCStrategy(); }

namespace eco::jit {

namespace {

/// Returns a `LoweringError` of `stage` with the message `text`.
llvm::Error loadError(LoweringStage stage, std::string text) {
    return llvm::make_error<LoweringError>(stage, std::move(text));
}

/// Prepares LLVM for generating code for this machine: the native target with its assembly printer and parser, eco's
/// code generation defaults, and eco's garbage collection strategy. Only the first call in a process has an effect.
void initialiseLlvmOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        // Emitting a unit parses the inline assembly in it.
        llvm::InitializeNativeTargetAsmParser();
        eco::setDefaultCodegenOptions();
        eco::linkEcoGCStrategy();
    });
}

/// Returns whether `ECO_JIT_EAGER` is set to exactly `1`.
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
    auto linker = selectJITLinker(options.engine.linker);
    if (!linker)
        return linker.takeError();
    if (options.dataSliceGlobals && *linker != JITLinkerKind::JITLink)
        return llvm::createStringError("LoadOptions::dataSliceGlobals needs the JITLink linker");
    if (options.dataSliceGlobals && *options.dataSliceGlobals == 0)
        return llvm::createStringError("LoadOptions::dataSliceGlobals must be at least 1");
    if (*linker == JITLinkerKind::JITLink)
        o.dataSliceGlobals = options.dataSliceGlobals.value_or(kJITLinkDataSliceGlobals);
    // `loadProgram` makes the same call to give the engine the offsets, and checks that the two agree.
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
    engine.linker = *linker;   // as `loadProgram` does before it asks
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

/// The number of top-level operations from which `ExternCheckJob` walks a module in parallel.
///
/// It is meant to keep a small module off the thread pool of its context.
constexpr size_t kParallelWalkMinOps = 4096;

/// The check that the JIT's symbol table defines every external name of a program, on a thread of its own.
///
/// An external name is a symbol that the program uses but does not define, as `externalDeclarationNames` has it. The
/// check finds a missing one before `main` runs, although most of the program's code is linked later.
///
/// An object makes at most one check, which `start` begins and `join` waits for. The destructor waits for it too, and
/// drops its result. The job only reads the module and the symbol table. An LLVM fatal error on its thread is handled
/// as on the loading thread, and so normally ends the process.
class ExternCheckJob {
public:
    ~ExternCheckJob() { joinThread(); }

    /// Starts checking the external names of a program against the symbol table of `jit`. May be called once.
    ///
    /// `known` is the list of names. If it has no value, the job walks `module` for them; otherwise `module` is not
    /// used and may be null. `jit`, `module` and its context must last until the job is joined, the module must not
    /// change meanwhile, and `registerSymbols` must already have been called on `jit`.
    ///
    /// `scan` is the scan of `module`, or null.
    ///
    /// Of `hooks`, the two for threads are called on the job's thread. With `hold`, which is for test hosts, the job
    /// looks nothing up until `join` or the destructor is called.
    void start(EcoJIT &jit, mlir::ModuleOp module, const CompileThreadHooks &hooks, bool hold,
               std::optional<std::vector<std::string>> known, std::shared_ptr<const eco::symscan::ProgramScan> scan) {
        started_ = true;
        const bool parallel = !known && module && module.getBody()->getOperations().size() >= kParallelWalkMinOps;
        thread_ = std::thread([this, &jit, module, hooks, hold, parallel, known = std::move(known),
                               scan = std::move(scan)] {
            if (hooks.threadStarted)
                hooks.threadStarted();
            if (hold) {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return joining_; });
            }
            const auto t0 = std::chrono::steady_clock::now();
            names_ = known ? *known : eco::externalDeclarationNames(module, parallel, scan.get());
            if (llvm::Error err = jit.expectExternalNames(names_)) {
                failed_ = true;
                message_ = llvm::toString(std::move(err));
            }
            ran_ = std::chrono::steady_clock::now() - t0;
            if (hooks.threadEnding)
                hooks.threadEnding();
        });
    }

    /// Waits for the job and returns its result: success, or a `LoweringError` of stage `Symbols` that lists the
    /// missing names. Further calls return the same result, and before `start` it is success.
    llvm::Error join() {
        joinThread();
        if (!failed_)
            return llvm::Error::success();
        return loadError(LoweringStage::Symbols, message_);
    }

    /// Returns whether `start` has been called.
    bool started() const { return started_; }
    /// Returns how long the check itself took, a hold not counted. Valid after `join`.
    std::chrono::steady_clock::duration ran() const { return ran_; }
    /// Returns the names that were checked, sorted. Valid after `join`, until this object is destroyed.
    const std::vector<std::string> &names() const { return names_; }

private:
    /// Releases a held job and waits for the thread to end. Does nothing if no thread is running.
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
    bool joining_ = false;   ///< Guarded by `mu_`. Ends a hold.
    bool started_ = false;
    // The job writes these without a lock, so they are read only after the join.
    bool failed_ = false;
    std::string message_;
    std::vector<std::string> names_;
    std::chrono::steady_clock::duration ran_{};
};

/// Begins the module item of a program that was lowered in parts. MLIR bytecode, the other form of the item, begins
/// otherwise.
constexpr llvm::StringLiteral kRecipeMagic("ECO-PROGRAM-PARTS 1\n");

/// Takes the results for fragments from a `PartCache` and holds back the new ones, so that they are stored only once the
/// program made from them has been shown to start.
class HeldPartStore final : public eco::PartStore {
public:
    /// `cache` may be null, and must otherwise last as long as this object.
    explicit HeldPartStore(PartCache *cache) : cache_(cache) {}

    std::unique_ptr<llvm::MemoryBuffer> load(eco::PartEntry kind, const eco::PartKey &key) override {
        return cache_ ? cache_->loadPart(cachedKind(kind), key) : nullptr;
    }
    void store(eco::PartEntry kind, const eco::PartKey &key, std::string bytes) override {
        if (!cache_)
            return;
        std::lock_guard<std::mutex> lock(mutex_);
        held_.push_back({cachedKind(kind), key, std::move(bytes)});
    }
    /// Hands over to the cache what `store` was given.
    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (Held &h : held_)
            cache_->storePart(h.kind, h.key, std::move(h.bytes));
        held_.clear();
    }

private:
    struct Held {
        CachedKind kind;
        Digest key;
        std::string bytes;
    };
    static CachedKind cachedKind(eco::PartEntry kind) {
        switch (kind) {
        case eco::PartEntry::Symbols: return CachedKind::PartSymbols;
        case eco::PartEntry::Facts: return CachedKind::PartFacts;
        case eco::PartEntry::Lowered: return CachedKind::PartLowered;
        }
        return CachedKind::PartSymbols;
    }
    PartCache *cache_;
    std::mutex mutex_;
    std::vector<Held> held_;   ///< Guarded by `mutex_`.
};

/// Lowers `bytes` fragment by fragment. Returns null if that is not possible, and the program must then be lowered whole.
mlir::OwningOpRef<mlir::ModuleOp> prepareInParts(llvm::StringRef bytes, mlir::MLIRContext &ctx,
                                                 const LoadOptions &options, LoweringStats *stats) {
    if (!options.closedWorld || !eco::isProgramBundle(bytes))
        return nullptr;
    std::unique_ptr<LoweringStats::Scope> s;
    if (stats)
        s = std::make_unique<LoweringStats::Scope>(*stats, "MLIR lowering in parts");
    eco::PartsStats st;
    auto parts = eco::lowerProgramInParts(bytes, ctx, options.partStore, &st, options.scan);
    if (!parts) {
        // Lowering it whole also reports what is wrong with a program that is not valid.
        const std::string why = llvm::toString(parts.takeError());
        if (options.scan)
            *options.scan = {};
        if (options.verbose)
            llvm::errs() << options.fatalPrefix << "not lowered in parts: " << why << "\n";
        return nullptr;
    }
    if (options.verbose) {
        // Written at once, because another thread may be writing a line of its own.
        std::string line;
        llvm::raw_string_ostream(line)
            << options.fatalPrefix << "lowered in parts: " << st.parts << ", " << st.loweredHits
            << " of them from the cache; seconds: "
            << llvm::format("parse %.2f, early %.2f, exchange %.2f, late %.2f, splice %.2f, link %.2f, "
                            "program %.2f\n",
                            st.parse, st.early, st.exchange, st.late, st.splice, st.link, st.program);
        llvm::errs() << line;
    }
    eco::prepareSplitSource(**parts, options.scan.get());
    if (options.recipe)
        *options.recipe = (kRecipeMagic + llvm::toHex(st.loweredKeys, /*LowerCase=*/true) + "\n").str();
    return std::move(*parts);
}

/// Makes the module that a recipe stands for from the program's input `bytes`, with the results for fragments from
/// `options.partCache`, and sets `scan` to its scan. Returns null if the program cannot be lowered in parts.
mlir::OwningOpRef<mlir::ModuleOp> makeFromRecipe(llvm::StringRef bytes, mlir::MLIRContext &ctx, const LoadOptions &options,
                                                 std::shared_ptr<eco::symscan::ProgramScan> &scan) {
    HeldPartStore store(options.partCache);
    LoadOptions inParts = options;
    inParts.partStore = &store;
    inParts.scan = std::make_shared<eco::symscan::ProgramScan>();
    auto module = prepareInParts(bytes, ctx, inParts, nullptr);
    if (!module)
        return nullptr;
    store.release();   // Results that had gone from the cache.
    scan = std::move(inParts.scan);
    return module;
}

/// What the program cache gave this run.
///
/// Without a module, now or to come, the whole set is a miss. Every other member then has its default value, which
/// `loadProgram` relies on. With a module, each other item is there or missing on its own. The `Hit` members remember
/// what was found after the items have been moved out. `context` is declared before what lives in it, so that it is
/// destroyed last.
struct CachedProgramSet {
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;   ///< Null after a miss, and while `moduleLoad` loads it.
    ObjectLoweringOptions lowering;
    Digest setId{};                             ///< Identifies the set that the items belong to.
    bool moduleHit = false, planHit = false, factsHit = false, externsHit = false;
    std::optional<UnitPlan> plan;
    std::unique_ptr<SplitFacts> facts;          ///< Bound to `module`. If `moduleLoad` is set, that load binds them.
    std::optional<std::vector<std::string>> externs;   ///< The external names.
    /// The manifest, which holds the object keys that earlier runs recorded. Never null; empty if the set had none.
    std::shared_ptr<ProgramManifest> manifest = std::make_shared<ProgramManifest>();
    uint64_t manifestLoaded = 0;                ///< The manifest's generation as loaded, to tell later changes.
    bool manifestHit = false;
    /// The load that reads the module on another thread, or null. It uses `context` and `facts`.
    std::shared_ptr<ProgramModuleLoad> moduleLoad;
    /// Returns whether there is a module, or a load that will give one.
    bool hasModule() const { return module || moduleLoad; }
    /// The scan of `module` if that was lowered in parts, or null. A background load keeps its own.
    std::shared_ptr<eco::symscan::ProgramScan> scan;
    /// The split facts for tier 1, still encoded, or null. They are decoded only when tier 1 needs them.
    std::unique_ptr<llvm::MemoryBuffer> tierFacts;
};

/// Loads the program set of `key` from `cache`.
///
/// The module item is read first, because it gives the set id by which the others are found. If the plan, the facts and
/// the external names are all there, the engine can start without the module, which is then parsed on another thread,
/// unless `options.startupEager` is set. That load takes `source`, the program's input, for its fallback. In every
/// other case `source` is left alone.
///
/// This function returns no error: an item that it finds unusable is reported to the cache and counts as missing, and
/// if the module is parsed here and cannot be used, the whole set is a miss. The set is also a miss if `options` cannot
/// be turned into lowering options, and the reason is not reported here.
///
/// `cache` must outlive a background load, and so must `options.stats` and `options.partCache`.
CachedProgramSet loadCachedProgramSet(ProgramCache &cache, const ProgramKey &key,
                                      const LoadOptions &options,
                                      std::unique_ptr<llvm::MemoryBuffer> &source) {
    auto scope = [&](const char *name) {
        return options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, name)
                             : std::unique_ptr<LoweringStats::Scope>();
    };
    CachedProgramSet set;
    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering) {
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
    // Lowered in parts, a program has its functions in another order, and the other items of the set go by the order. So
    // the module has to be made in the way that the item says.
    const bool recipe = loaded->bytes->getBuffer().starts_with(kRecipeMagic);
    if (recipe) {
        ProgramLinkMode link;
        std::string linkError;
        if (!programLinkModeFromEnvironment(link, linkError) || link != ProgramLinkMode::Parts)
            return set;
    }
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    set.context = std::make_unique<mlir::MLIRContext>(registry);
    eco::loadRequiredDialects(*set.context);
    set.context->allowUnregisteredDialects();
    eco::registerSplitTranslations(*set.context);
    // Not left to `LazyEngine::create`, because a load may be running in this context by then.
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
    // Everything that the engine needs in order to start is there, so the module can come later.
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
        // If the cached module is bad, the load prepares the program from its input, without a cache.
        lo.source = std::move(source);
        LoadOptions again = options;
        again.link = recipe ? ProgramLinkMode::Parts : ProgramLinkMode::Whole;
        if (recipe) {
            lo.make = [ctx = set.context.get(), opts = options](
                          llvm::StringRef in, std::shared_ptr<const eco::symscan::ProgramScan> &scan)
                -> llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> {
                std::shared_ptr<eco::symscan::ProgramScan> made;
                auto module = makeFromRecipe(in, *ctx, opts, made);
                if (!module)
                    return llvm::createStringError("the program cannot be lowered in parts");
                scan = std::move(made);
                return std::move(module);
            };
        }
        lo.coldPath = [ctx = set.context.get(), opts = std::move(again)](std::unique_ptr<llvm::MemoryBuffer> in) {
            return parseAndPrepareSource(std::move(in), *ctx, opts, nullptr);
        };
        lo.failParseForTest = options.moduleLoadFailParse;
        set.moduleLoad = ProgramModuleLoad::start(std::move(lo));
        set.moduleHit = true;
        return set;
    }
    if (recipe) {
        auto p = scope("  start: program module from fragments");
        set.module = makeFromRecipe(source->getBuffer(), *set.context, options, set.scan);
        if (!set.module) {
            cache.loadFailed(key, ProgramItem::Module, "the program cannot be lowered in parts");
            return CachedProgramSet();
        }
    } else {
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
        if (llvm::Error err = bindSplitFacts(*set.facts, *set.module, set.scan.get())) {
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

    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    prepared.context = std::make_unique<mlir::MLIRContext>(registry);
    mlir::MLIRContext *context = prepared.context.get();
    eco::loadRequiredDialects(*context);
    context->allowUnregisteredDialects();
    prepared.scan = std::make_shared<eco::symscan::ProgramScan>();
    LoadOptions withScan = options;
    withScan.scan = prepared.scan;
    withScan.recipe = &prepared.recipe;
    auto module = parseAndPrepareSource(std::move(mlir), *context, withScan, options.stats);
    if (!module)
        return module.takeError();
    prepared.module = std::move(*module);

    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering)
        return loadError(LoweringStage::Plan, llvm::toString(lowering.takeError()));
    prepared.lowering = *lowering;
    {
        auto s = scope("JIT unit plan");
        auto p = eco::buildUnitPlan(*prepared.module, lowering->unitMaxOps, prepared.scan.get());
        if (!p)
            return loadError(LoweringStage::Plan, llvm::toString(p.takeError()));
        prepared.plan = std::move(*p);
    }
    if (prepared.plan.index.byName.find("eco_main") == prepared.plan.index.byName.end())
        return loadError(LoweringStage::Plan, "the program has no main");
    return std::move(prepared);
}

bool programLinkModeFromEnvironment(ProgramLinkMode &mode, std::string &error) {
    mode = ProgramLinkMode::Parts;
    const char *e = std::getenv("ECO_RUN_LINK");
    const llvm::StringRef v(e ? e : "");
    if (v.empty() || v == "parts")
        return true;
    if (v == "whole" || v == "verify") {
        mode = v == "whole" ? ProgramLinkMode::Whole : ProgramLinkMode::Verify;
        return true;
    }
    error = "ECO_RUN_LINK expects parts, whole or verify, not '" + v.str() + "'";
    return false;
}

namespace {

/// Returns an error if `parts` and `whole`, both prepared from the same input, do not give the same machine code.
llvm::Error checkSameProgram(mlir::ModuleOp whole, mlir::ModuleOp parts, const LoadOptions &options) {
    auto lowering = objectLoweringOptionsFor(options);
    if (!lowering)
        return loadError(LoweringStage::Pipeline, llvm::toString(lowering.takeError()));
    std::string text;
    auto result = eco::comparePrograms(
        whole, parts, lowering->unitMaxOps,
        {eco::splitFactsParamsForLevel(lowering->optLevel), eco::splitFactsParamsForLevel(kTierUpLevel)},
        kJITLinkDataSliceGlobals, [&](const std::string &what) { text += "\n" + what; }, nullptr, options.scan.get());
    if (!result)
        return loadError(LoweringStage::Pipeline, llvm::toString(result.takeError()));
    if (result->differences)
        return loadError(LoweringStage::Pipeline, "ECO_RUN_LINK=verify: lowered in parts, the program differs in " +
                                                      std::to_string(result->differences) + " places" + text);
    if (options.verbose)
        llvm::errs() << options.fatalPrefix << "verified: lowered in parts and whole, " << result->units
                     << " units are the same\n";
    return llvm::Error::success();
}

} // namespace

llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
parseAndPrepareSource(std::unique_ptr<llvm::MemoryBuffer> mlir, mlir::MLIRContext &ctx,
                      const LoadOptions &options, LoweringStats *stats) {
    auto scope = [&](const char *name) {
        return stats ? std::make_unique<LoweringStats::Scope>(*stats, name)
                     : std::unique_ptr<LoweringStats::Scope>();
    };
    mlir::MLIRContext *context = &ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    ProgramLinkMode link;
    std::string linkError;
    if (options.link)
        link = *options.link;
    else if (!programLinkModeFromEnvironment(link, linkError))
        return loadError(LoweringStage::Pipeline, linkError);
    mlir::OwningOpRef<mlir::ModuleOp> parts;
    if (link != ProgramLinkMode::Whole)
        parts = prepareInParts(mlir->getBuffer(), ctx, options, stats);
    if (parts && link == ProgramLinkMode::Parts)
        return std::move(parts);
    {
        auto s = scope("MLIR parse + verify");
        llvm::SourceMgr sm;
        sm.AddNewSourceBuffer(std::move(mlir), llvm::SMLoc());
        {
            // Not verified here, so that the time for that is recorded apart.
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

    if (!options.closedWorld)
        return loadError(LoweringStage::Pipeline, "open world is not supported");
    {
        auto s = scope("MLIR lowering pipeline");
        eco::EcoPipelineOptions pipeline = eco::closedWorldPipelineOptions();
        if (!parts)   // Otherwise the scan is of the program that was lowered in parts.
            pipeline.scan = options.scan;
        if (mlir::failed(eco::runEcoToLLVMPipeline(*module, pipeline, stats)))
            return loadError(LoweringStage::Pipeline, "Lowering pipeline failed");
    }

    {
        auto s = scope("JIT unit plan");
        eco::prepareSplitSource(*module);
    }
    if (parts) {
        if (llvm::Error err = checkSameProgram(*module, *parts, options))
            return std::move(err);
        return std::move(parts);
    }
    return std::move(module);
}

llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options) {
    initialiseLlvmOnce();
    // The policies and the linker come first, so that a bad value for one of them fails before the program is parsed.
    const bool eager = options.eager || eagerFromEnvironment() || !lazyUnsupportedReason().empty();
    const unsigned threads = effectiveJitThreads(options.jitThreads, availableCpuCount());
    std::string speculateError;
    SpeculatePolicy speculate =
        resolveSpeculatePolicy(options.speculate, !eager, threads, speculateError);
    if (!speculateError.empty())
        return loadError(LoweringStage::Pipeline, speculateError);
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
    // Sync mode tiers a unit while its first call waits, so nothing is lowered ahead.
    if (tier == TierPolicy::On && options.tierSync)
        speculate = SpeculatePolicy::Off;
    auto linker = selectJITLinker(options.engine.linker);
    if (!linker)
        return loadError(LoweringStage::Pipeline, llvm::toString(linker.takeError()));
    LoadOptions withLinker = options;
    withLinker.engine.linker = *linker;

    // Steps 1 to 4, or what the program cache has of their results. What is missing of a set is computed.
    CachedProgramSet cached;
    if (options.programCache && options.programKey)
        cached = loadCachedProgramSet(*options.programCache, *options.programKey, withLinker, mlir);
    HeldPartStore partStore(options.partCache);
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    UnitPlan plan;
    ObjectLoweringOptions lowering;
    std::shared_ptr<eco::symscan::ProgramScan> scan;
    std::string recipe;
    if (cached.hasModule()) {
        context = std::move(cached.context);
        module = std::move(cached.module);   // null under a background load
        scan = std::move(cached.scan);
        lowering = cached.lowering;
        if (cached.plan) {
            plan = std::move(*cached.plan);
        } else {
            auto s = options.stats ? std::make_unique<LoweringStats::Scope>(*options.stats, "JIT unit plan")
                                   : nullptr;
            auto p = eco::buildUnitPlan(*module, lowering.unitMaxOps, scan.get());
            if (!p)
                return loadError(LoweringStage::Plan, llvm::toString(p.takeError()));
            plan = std::move(*p);
        }
        if (plan.index.byName.find("eco_main") == plan.index.byName.end())
            return loadError(LoweringStage::Plan, "the program has no main");
    } else {
        withLinker.partStore = &partStore;
        auto prepared = prepareLoweringModule(std::move(mlir), withLinker);
        withLinker.partStore = nullptr;
        if (!prepared)
            return prepared.takeError();
        context = std::move(prepared->context);
        module = std::move(prepared->module);
        plan = std::move(prepared->plan);
        lowering = prepared->lowering;
        scan = std::move(prepared->scan);
        recipe = std::move(prepared->recipe);
    }

    // Step 5. The lowering options were made with the same decision about thread-local words. The check makes sure of
    // it here, because an engine without the offsets refuses every object that reads the words inline.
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
    if (!jit)   // The symbol table is not involved yet, so this is not a failure of stage `Symbols`.
        return loadError(LoweringStage::Link, llvm::toString(jit.takeError()));
    {
        auto s = scope("start: runtime symbols");
        if (llvm::Error err = eco::registerRuntimeSymbols(**jit))
            return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    }
    ExternCheckJob check;
    if (options.startupEager) {
        auto s = scope("start: external-name check");
        if (llvm::Error err = (*jit)->expectExternalNames(eco::externalDeclarationNames(*module, false, scan.get())))
            return loadError(LoweringStage::Symbols, llvm::toString(std::move(err)));
    } else {
        // Not left to `LazyEngine::create`, because the job may be reading the module by then.
        context->loadAllAvailableDialects();
        check.start(**jit, module ? *module : mlir::ModuleOp(), options.compileThreadHooks,
                    options.externCheckHold, std::move(cached.externs), scan);
    }
    // Joins the check. If it found missing names, that error is returned in place of `other`, because a missing name
    // can be what made the other step fail. Which one the user sees then does not depend on which came first.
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

    // Step 6.
    LazyEngineOptions eo;
    eo.threads = threads;
    eo.eager = eager;
    eo.speculate = speculate;
    eo.speculationHeldBytes = options.speculationHeldBytes;
    eo.tier = tier;
    eo.tierOff = tierOff;
    eo.tierHotNs = tierHotNs;
    eo.coreSync = tier == TierPolicy::On;   // `start` then registers the process for the cross-core barrier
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
    eo.scan = scan;
    if (options.programCache && options.programKey)
        eo.manifest = cached.manifest;
    eo.manifestVerifyKeys = options.manifestVerifyKeys;
    eo.moduleLoad = cached.moduleLoad;
    if (options.programCache && options.programKey && cached.hasModule()) {
        eo.cachedTierFacts = std::move(cached.tierFacts);
        eo.storeTierFacts = !eo.cachedTierFacts;
        ProgramCache *pc = options.programCache;
        const ProgramKey pk = *options.programKey;
        eo.tierFactsBad = [pc, pk](const std::string &why) { pc->loadFailed(pk, ProgramItem::TierFacts, why); };
    } else if (options.programCache && options.programKey) {
        eo.storeTierFacts = true;   // The store waits with them until the new set has its id.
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

    // What this run computed is stored only now, when it has been shown to give an engine that starts.
    partStore.release();
    if (options.programCache && options.programKey) {
        ProgramStoreJob job;
        job.cache = options.programCache;
        job.key = *options.programKey;
        job.module = linked.engine->frozenModule();   // null under a background load, which stores no module
        job.recipe = std::move(recipe);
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
                job.externs = eco::externalDeclarationNames(job.module, false, scan.get());
        }
        job.hooks = options.compileThreadHooks;
        job.hold = options.programStoreHold;
        job.manifest = cached.manifest;
        job.manifestLoaded = cached.manifestLoaded;
        linked.manifest = cached.manifest;
        linked.programStore = ProgramStore::start(std::move(job));
        if (linked.programStore) {
            // A weak pointer, because the store must be destroyed before the engine, which keeps this callback.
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
            llvm::errs() << line + "\n";
        }
    }
    return std::move(linked);
}

} // namespace eco::jit
