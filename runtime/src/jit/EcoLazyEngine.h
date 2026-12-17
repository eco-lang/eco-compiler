//===- EcoLazyEngine.h - The lazy JIT engine ------------------------------===//
//
// The lazy engine (plans/eco-run-jit-05-lazy-engine.md) runs a program whose
// whole-program MLIR pipeline has already run: it keeps the frozen
// LLVM-dialect module for the whole run, writes a stub for every function,
// links the data unit and the start-up units before `main`, and lowers and
// links every other unit on a compile thread the first time one of its
// functions is called, while the mutator waits in the resolver. In eager mode
// every unit is lowered before `main`, with the same objects.
//
// A unit is made in three stages (13's R2): `buildUnitModule` (clone it out
// of the frozen module), `lowerUnitModule` (EcoUnitLowering.h) and
// `linkAndPublish` (link it into the code slab and publish it in the order of
// HEAP_102: stack map section, unwind data and instruction cache, listeners,
// initialisers, then one release store per slot, then the mutator released).
// Units are never freed until the engine is destroyed.
//
// Speculation (plans/eco-run-jit-06-speculative-lowering.md, HEAP_103): after
// `main` starts, idle compile threads run stages 1-2 of units nobody has
// called yet (`produceHeld`) and keep each result as a `HeldUnit`; stage 3 of
// a held unit (`publishHeld`) runs only on its first call, on compile thread
// 0, while the mutator waits for it. A speculative failure is never
// reported: the unit is lowered again on its first call.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_LAZY_ENGINE_H
#define ECO_JIT_LAZY_ENGINE_H

#include "EcoJIT.h"
#include "EcoJITTypes.h"
#include "EcoJitResolver.h"
#include "EcoSpeculation.h"
#include "EcoStubBlock.h"
#include "EcoUnitCache.h"
#include "EcoUnitScheduler.h"

#include "EcoObjectLowering.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Error.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eco {
class LoweringStats;
}

namespace eco::jit {

class UnitLog;

/**
 * `linkAndPublish` failed before anything of the unit stayed linked (Design 9
 * step 6), so the unit may be linked again (13's R1). `message()` is the
 * inner error's text.
 */
class LinkLeftNoTrace : public llvm::ErrorInfo<LinkLeftNoTrace> {
public:
    static char ID;
    explicit LinkLeftNoTrace(std::string text) : text_(std::move(text)) {}
    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override { return llvm::inconvertibleErrorCode(); }

private:
    std::string text_;
};

// What the host does with a unit that fails after the guest started (M33g):
// `function` is the public name of the function whose call requested the
// unit. It must not return (07 flushes and `_Exit`s 125).
using LateFailure = std::function<void(llvm::StringRef function, llvm::StringRef error)>;

/**
 * The settings of one engine (13's name).
 */
struct LazyEngineOptions {
    unsigned threads = 0;                    // --jit-threads; 0 automatic
    bool eager = false;
    bool verbose = false;                    // `<fatalPrefix>...` progress lines on stderr
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;                 // 07; null: the default (Design 14)
    CompileThreadHooks compileThreadHooks;   // 15
    UnitObjectCache *unitCache = nullptr;    // 13; null: no cache
    LoweringStats *stats = nullptr;
    uint64_t epochMonotonicNs = 0;           // unit log epoch (07 passes processEpoch); 0: now
    // 06: the resolved speculation policy (Off or Plan; `loadProgram`
    // resolves it), and the held-object budget (0: kDefaultSpeculationHeldBytes).
    SpeculatePolicy speculate = SpeculatePolicy::Off;
    uint64_t speculationHeldBytes = 0;
};

/**
 * The object cache's view of one object of a held unit
 * (plans/eco-run-jit-13-warm-start-cache.md, Design 1): the key computed when
 * it was looked up, and whether it came from the cache.
 */
struct HeldCacheEntry {
    UnitCacheKey key;
    bool hit = false;
    // The facts to store with a missed object, when they were encoded at
    // production (a data unit's slices, whose facts are merged afterwards);
    // empty: encoded from the unit's LoweredUnit at the link.
    std::string facts;
};

/**
 * A lowered unit kept until its first call links it (Design 4).
 */
struct HeldUnit {
    LoweredUnit lowered;      // its diagnostics are printed when it is published
    uint64_t bytes = 0;       // object + body names + external names + diagnostics
    // With a cache: one entry per object (`lowered.object`, then
    // `lowered.moreObjects`); empty without one.
    std::vector<HeldCacheEntry> cached;
};

// On a compile thread inside a unit's work: why the unit is being made. Set
// before `unitBegins` is called and reset after `unitEnds`; Start otherwise.
LowerReason currentLoweringReason();

// For a host's LLVM fatal-error and bad-alloc handlers (Design 8): on a
// compile thread running a speculative job inside the backend stage
// (`inUnitBackendStage`), marks the unit (it is lowered again on its first
// call), calls `beforePark(reason)` (when given) on this thread once the
// thread is certain to park, parks it for ever and never returns. Returns at
// once anywhere else, also on a speculative job before the backend stage,
// whose fatal error then ends the run as a demand job's does; `beforePark` is
// then not called (sub-plan 15's crash report lists only parked threads).
void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason) = nullptr);

// Installs, once per process, LLVM fatal-error and bad-alloc handlers that call
// `absorbSpeculativeFatal`, then print "<prefix>cannot lower or link
// <function>: LLVM error: <reason>" (on a compile thread) or "<prefix>LLVM
// error: <reason>", flush stdio and `_Exit(125)`. No compile thread then ever
// calls `exit`. For EcoRunner and `ecoc`; eco-run installs its own (07). The
// prefix of the first call stays.
void installDefaultFatalHandlers(llvm::StringRef prefix);

// On a compile thread lowering or linking a unit: the public name of the
// function whose call requested it (the head for start-up, pinned and eager
// units); empty otherwise. For the host's LLVM fatal-error handler (07); the
// engine installs no such handler itself.
llvm::StringRef currentLoweringFunction();

/**
 * One lazily lowered program. Created by `create`, started by `start`; at most
 * one engine runs (is the resolve target) per process.
 */
class LazyEngine final : public ResolveTarget {
public:
    // Takes the context and the frozen module (after the closed-world
    // pipeline and `prepareSplitSource`), the unit plan, the lowering options
    // and an object-mode `EcoJIT` with the runtime symbols registered. Builds
    // the split facts and starts the compile threads. Returns an error if
    // another engine is running.
    static llvm::Expected<std::unique_ptr<LazyEngine>>
    create(std::unique_ptr<mlir::MLIRContext> context, mlir::OwningOpRef<mlir::ModuleOp> frozen,
           UnitPlan plan, ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
           LazyEngineOptions options);

    // Design 2 steps 6-8: writes the stub block, makes this the resolve
    // target, links the data unit, then lowers and links the start-up units
    // (those of `__eco_init_globals` and `eco_main`) and the pinned units in
    // parallel on the compile threads (in eager mode every unit). Returns a
    // `LoweringError` naming the first failure. 08 registers its JitCode
    // ranges here.
    llvm::Error start();

    // The three stages (13's R2). Stage 1 for a unit, and for the data unit.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildUnitModule(uint32_t unit);
    // `maxGlobalsPerObject` and `part` slice the data unit
    // (buildDataUnitModuleFor; eco-jit-link-bench only); 0 is the whole unit.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
    buildDataUnitModule(unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                        uint64_t *definitions = nullptr);
    // Stage 3 (Design 9 steps 6-8): the per-unit symbol check, the GC-leaf
    // check, the link (`EcoJIT::linkObject`), the ledger commit, the unit's
    // initialisers, the unit log's code rows and the slot stores. A failure
    // before the link took is a `LinkLeftNoTrace`. Serialised (`linkMutex_`).
    // `unit` is the data unit for `dataUnitId()`.
    llvm::Error linkAndPublish(uint32_t unit, LoweredUnit lowered);
    // The request stage 2 gets for `unit` (or the data unit).
    UnitRequest request(uint32_t unit) const;
    // Stages 1-2 of `unit` (or the data unit) into a `HeldUnit`:
    // `buildUnitModule`, then, with a cache, the content digest, the lookup
    // and the pre-link check of a hit (13), then on a miss `lowerUnitModule`
    // with `cancel` (null outside speculative jobs). A cancelled job returns
    // `LoweringCancelled`.
    llvm::Expected<HeldUnit> produceHeld(uint32_t unit, const std::atomic<bool> *cancel);
    // Stage 3 of a held unit, on the publishing compile thread: prints its
    // held diagnostics on stderr, then `linkAndPublish`. With a cache: a
    // missed object is queued for storing only after the link succeeded; a
    // cached object whose link failed without trace is deleted from the cache
    // and the unit lowered afresh and linked (13 Design 8, M33g).
    llvm::Error publishHeld(uint32_t unit, HeldUnit held);
    // Puts `units` first in the speculative order (13's seeding).
    void seedSpeculation(std::span<const uint32_t> units);
    // The resolved speculation policy, and the number of speculative threads.
    SpeculatePolicy speculatePolicy() const { return options_.speculate; }
    unsigned speculativeThreads() const;

    // Returns the address of function `n` (its stub), or 0 for an unknown name.
    uint64_t address(llvm::StringRef n) const;
    // Design 8: on the mutator, waits until function `i`'s unit is published
    // and returns its body.
    void *resolve(uint32_t i) override;

    /**
     * Declares, for its lifetime, that the mutator runs no JIT code: it is
     * parked in the resolver (`resolve` holds one) or is the calling thread,
     * which publishes a unit itself. `linkAndPublish` after `start` returned
     * requires one (review finding F2): a link may make pages holding
     * published code writable (CodeSlab.h, HEAP_102).
     */
    class MutatorParked {
    public:
        explicit MutatorParked(LazyEngine &e) : e_(e) { e_.parked_.fetch_add(1); }
        ~MutatorParked() { e_.parked_.fetch_sub(1); }
        MutatorParked(const MutatorParked &) = delete;
        MutatorParked &operator=(const MutatorParked &) = delete;

    private:
        LazyEngine &e_;
    };
    [[noreturn]] void failFromInitialiser(uint32_t i) override;
    // From now on units count as lowered after main; writes the unit log's
    // `main` row. Call it last before the guest's main.
    void markMainStarted();
    // The ready check (02's installStackMap hook, on the mutator): true once
    // every unit linked so far has added its stack map section and the
    // sections verify. Also makes the calling thread's instruction stream
    // coherent with what compile threads wrote (Design 9).
    bool stackMapsComplete();
    // The run's totals; safe on any thread.
    LazyTotals totals() const;
    // What speculation did for `unit` (the unit log's `spec` column of its
    // first call: held, joined, failed or none); safe on any thread.
    SpeculationNote speculationNote(uint32_t unit) const;
    // Stops lowering for exit (UnitScheduler::finishForExit): queued work is
    // dropped, speculative jobs stop at a cancellation point, and the unit
    // log gets its `exit` row. Idempotent. The before-exit hook
    // (eco_run_before_exit_hook) calls it on `System.exit` and
    // `eco_terminate_process`.
    void finishForExit();
    // The number of compile threads.
    unsigned compileThreads() const;
    // The number of pinned units (Design 8).
    unsigned pinnedUnits() const { return pinnedUnits_; }
    // Whether units are lowered on first call (false in eager mode).
    bool lazy() const { return !options_.eager; }
    // The object engine.
    EcoJIT &jit() { return *jit_; }
    // The unit plan.
    const UnitPlan &plan() const { return plan_; }
    // The stub block (null before `start`).
    const StubBlock *stubs() const { return stubs_.get(); }
    // The id the data unit has in the scheduler (one past the plan's units).
    uint32_t dataUnitId() const { return (uint32_t)plan_.units.size(); }
    // The engine that is the resolve target, or null.
    static LazyEngine *running();

    // Stops lowering, clears the resolve target, joins the compile threads,
    // then destroys the stubs and the object engine (which takes its stack map
    // sections out first).
    ~LazyEngine() override;

private:
    LazyEngine() = default;
    friend void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason));

    // The scheduler's `Lower` for `unit`: stages 1-2 into `held_`, the hooks,
    // the unit log's `spec` row. A failure of a non-speculative reason is
    // reported (`reportFailure`); a speculative one is not.
    LowerOutcome lowerUnit(uint32_t unit, uint32_t requester, LowerReason reason,
                           const std::atomic<bool> *cancel);
    // How `produce` uses the cache: look up and use hits, or only compute
    // the keys (the fresh lowering after a failed load), or neither.
    enum class CacheUse { Lookup, KeyOnly, None };
    // Stages 1-2 of `unit` (`produceHeld`), with the cache used as `use` says.
    llvm::Expected<HeldUnit> produce(uint32_t unit, const std::atomic<bool> *cancel, CacheUse use);
    // Stages 1-2 of the data unit in slices (ObjectLoweringOptions::dataSliceGlobals).
    llvm::Expected<HeldUnit> produceDataSlices(const std::atomic<bool> *cancel, CacheUse use);
    // The key of `module` lowered by `request` as an object of `unit`; with
    // `lookup`, a verified entry that passes the pre-link check goes into
    // `out` and true is returned (13 Design 1, 8).
    bool cacheLookup(uint32_t unit, mlir::ModuleOp module, const UnitRequest &request,
                     bool lookup, HeldCacheEntry &entry, LoweredUnit &out);
    // The scheduler's `Publish` for `unit`: stage 3 of `held_[unit]`, the
    // totals, the unit log's `call:` or start row, the hooks. Returns false
    // after reporting a failure.
    bool publishUnit(uint32_t unit, uint32_t requester);
    // The head's public name of `unit`, or "<data unit>".
    const char *headName(uint32_t unit) const;
    // The unit log's `spec` row of a speculative job of `unit` that ended with
    // `outcome` ("held", "failed", "fatal" or "cancelled").
    void logSpecRow(uint32_t unit, const char *outcome, uint64_t objectBytes);
    // Reports a unit's failure: before `start` returned, keeps the first text
    // for `start`; afterwards (M33g) the host's `lateFailure` or the default
    // line and `_Exit(125)`. One reporter: a later failing thread blocks.
    void reportFailure(uint32_t unit, uint32_t requester, LoweringStage stage,
                       const std::string &text);
    // The failure after the guest started (M33g): the host's `lateFailure`,
    // or `<fatalPrefix>cannot lower or link <function>: <line>`; then stdio
    // flushed and `_Exit(125)`. One reporter: a later caller blocks for ever.
    [[noreturn]] void reportFatal(const std::string &function, const std::string &line);
    // The public name of the function that requested `unit`.
    const std::string &requesterName(uint32_t unit, uint32_t requester) const;

    // Destroyed last to first: the module needs the context.
    std::unique_ptr<mlir::MLIRContext> context_;
    mlir::OwningOpRef<mlir::ModuleOp> module_;
    std::unique_ptr<SplitFacts> facts_;
    UnitPlan plan_;
    ObjectLoweringOptions lowering_;
    LazyEngineOptions options_;
    std::unique_ptr<EcoJIT> jit_;
    std::unique_ptr<StubBlock> stubs_;
    std::unique_ptr<UnitLog> log_;
    std::unique_ptr<UnitScheduler> scheduler_;
    // HEAP_101: the JitCode ids of the slab, the stub block's code and the resolver; removed by ~LazyEngine.
    std::vector<uint64_t> jitCodeIds_;

    // Names the program defines (functions and globals), which a unit's
    // external names may use without the table.
    llvm::StringSet<> programNames_;
    std::mutex linkMutex_;            // one link at a time (Design 9)
    GcLeafLedger ledger_;             // guarded by linkMutex_
    std::atomic<bool> loaded_{false}; // start() returned: failures are late
    std::atomic<int> parked_{0};      // live MutatorParked scopes
    std::mutex startErrorMutex_;
    std::string startError_;          // the first failure before start() returned
    LoweringStage startErrorStage_ = LoweringStage::Backend;   // guarded by startErrorMutex_
    unsigned pinnedUnits_ = 0;
    // Per unit: why it was made (for the unit log): trigger, request time,
    // tid; and when its lowering started and ended (a held unit keeps its
    // speculative job's times), with its object's size.
    struct Request {
        std::atomic<int64_t> requestNs{0};
        std::atomic<int64_t> tid{0};
        std::atomic<int64_t> startNs{0};
        std::atomic<int64_t> loweredNs{0};
        std::atomic<uint64_t> objectBytes{0};
        std::atomic<uint8_t> cache{0};   // the unit log's cache column: 0 none, 1 hit, 2 miss
    };
    std::unique_ptr<Request[]> requests_;
    // Per unit: the lowered object between `Lower` and `Publish`. Written only
    // by the thread that lowers it, before it reports to the scheduler; read
    // only by the thread the scheduler then gives the unit's `Publish`.
    std::vector<std::optional<HeldUnit>> held_;
};

} // namespace eco::jit

#endif // ECO_JIT_LAZY_ENGINE_H
