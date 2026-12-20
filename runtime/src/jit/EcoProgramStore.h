//===- EcoProgramStore.h - The program-item serialiser ---------------------===//
//
// The thread that stores a run's prepared set in the program cache (plans/eco-run-tiering-12-lazy-
// cached-startup.md, A3 "Store"; JITC_003 as amended by user ruling U15). Started by the loader
// after `LazyEngine::start` returned success, it writes the module item (MLIR bytecode), then
// encodes the plan, the base split facts and the external names, and hands each item's bytes to the
// cache's writer queue. It reads only what the engine keeps for the run (the frozen module, the
// plan and the facts) and a copy of the external names.
//
// - Exit (U15): `stopForExit` stops it at its next item and waits only while the module item's
//   bytecode write runs (one write at most; MLIR's writer cannot stop part-way, and no MLIR code
//   may run once static destructors start). The plan, facts and externs items are encoded from
//   memory the process never frees and stay cancellable: they are never awaited.
// - Fatal errors (A3 (1), SYS_009): an LLVM fatal error or bad-alloc report on this thread stores
//   nothing more and parks the thread for ever, as a speculative job's does; the run goes on and
//   its status is never 125 for it. A parked store is never awaited.
// - Every asynchronous signal is blocked on the thread and it runs at the speculative threads'
//   lowered priority; the compile-thread hooks tell the crash reporter about it (SYS_011).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_STORE_H
#define ECO_PROGRAM_STORE_H

#include "EcoJITTypes.h"
#include "EcoProgramCache.h"
#include "EcoProgramManifest.h"

#include "mlir/IR/BuiltinOps.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace eco {
struct SplitFacts;
struct UnitPlan;
} // namespace eco

namespace eco::jit {

/**
 * Where a test host holds the serialiser (ECO_RUN_TIER_TEST_HOLD; never in a shipped host).
 */
enum class ProgramStoreHold {
    None,
    InModuleWrite,        // `serialise`: inside the module's bytecode write until exit is asked
    BetweenItems,         // `serialise-between`: after the module item until exit is asked
    FatalInModuleWrite,   // `serialise-fatal`: a bad-alloc report inside the module's write
};

/**
 * What one serialiser stores.
 */
struct ProgramStoreJob {
    ProgramCache *cache = nullptr;
    ProgramKey key;
    mlir::ModuleOp module;              // the engine's frozen module
    const UnitPlan *plan = nullptr;     // the engine's
    const SplitFacts *facts = nullptr;  // the engine's base facts
    std::vector<std::string> externs;   // the external names, copied
    // Which items to store. Without `storeModule` the items name the loaded set `setId`.
    bool storeModule = false, storePlan = false, storeFacts = false, storeExterns = false;
    Digest setId{};
    CompileThreadHooks hooks;
    ProgramStoreHold hold = ProgramStoreHold::None;
    // The run's unit manifest (A4), or null: after the items, rewritten as item `manifest` of the
    // set at most once a second while it changes, until exit (never awaited) or `settle`.
    std::shared_ptr<ProgramManifest> manifest;
    uint64_t manifestLoaded = 0;   // its generation as loaded from the set (not rewritten unchanged)
};

/**
 * The serialiser of one run (the file comment says what it does).
 */
class ProgramStore {
public:
    // Starts the thread. Null when `job` stores nothing.
    static std::unique_ptr<ProgramStore> start(ProgramStoreJob job);

    // Manifest rewrites handed to the cache so far.
    unsigned manifestStores() const;

    // `stopForExit`, then waits for the thread to end (a parked thread is left parked).
    ~ProgramStore();

    // The process is exiting (U15): the serialiser stops at its next item; waits only while the
    // module item's write runs. Returns the number of items it has not handed to the cache.
    // Idempotent.
    unsigned stopForExit();

    // Test hosts (ECO_RUN_TIER_TEST_CACHE_SETTLE): the thread hands every item and the manifest as
    // it is now over, then ends; waits until it ended or parked.
    void settle();

    // Tiering 12, A5 (S9): the tier facts a tier thread built (encoded), stored as the set's
    // `tierfacts` item once the set id is known, at most once, never awaited at exit. Dropped
    // when the thread already ended or the run is exiting.
    void offerTierFacts(std::string bytes);

    // Items handed to the cache so far, and how many the job asked for (with tier facts offered).
    unsigned handed() const;
    unsigned wanted() const;
    // Whether an LLVM fatal error parked the thread.
    bool parked() const;

private:
    enum class Phase { Idle, ModuleWrite, Items, Done, Parked };
    class HoldStream;

    explicit ProgramStore(ProgramStoreJob job);
    void run();
    bool exiting();
    [[noreturn]] void park(const char *reason, void (*beforePark)(const char *reason));
    static void parkThisThread(const char *reason, void (*beforePark)(const char *reason));

    ProgramStoreJob job_;
    unsigned wanted_ = 0;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    Phase phase_ = Phase::Idle;
    bool exiting_ = false;
    bool settling_ = false;
    unsigned handed_ = 0;
    unsigned manifestStores_ = 0;
    std::string tierFacts_;
    bool tierFactsOffered_ = false, tierFactsTaken_ = false;
    std::thread thread_;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_STORE_H
