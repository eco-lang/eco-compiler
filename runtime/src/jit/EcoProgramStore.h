//===- EcoProgramStore.h - The thread that stores a program set -----------===//
//
// Before eco-run can run a program it prepares it: it parses the program's MLIR, runs the whole-program passes over it
// and works out facts about the result. Storing that work lets a later run skip it, but writing it out takes time that
// the program should not wait for. This component does the storing on a thread of its own, while the program runs.
//
// What is stored is a program set, described in EcoProgramCache.h: the module item, which is the prepared program as
// MLIR bytecode, and other items that are of use only with that module. The thread first hands over the module item,
// the unit plan, the split facts and the external names, in this order, each only if the job asks for it. Then, until
// the run ends, it hands over the tier facts if they are offered, and the manifest again whenever it has changed.
//
// The other items are stored under a set id, which handing over the module item gives. If the job asks for the module
// item and the cache gives no set id for it, the thread therefore ends and stores nothing else.
//
// To hand an item over is to give it to the cache. The cache may decline it, or write it later in the background, so an
// item that was handed over need not be on disk.
//
// A store must not hold up or end the run it serves. Two rules follow from that.
//
// The first is about exit. `ProgramStore::stopForExit` tells the thread to stop, which it does the next time it checks.
// The call waits for one thing only, the writing of the module item, because MLIR's bytecode writer cannot be stopped
// part-way and must not still be running once the process begins to destroy its static objects. The module item is then
// thrown away.
//
// The second is about LLVM's fatal errors and failed allocations, which normally end the process. On this thread they
// park it instead: it sleeps for ever and stores nothing more, and `stopForExit` does not wait for it. This needs a
// host whose handlers for these errors call `absorbSpeculativeFatal`, in EcoLazyEngine.h, as those of
// `installDefaultFatalHandlers` do. A C++ exception on the thread, such as `std::bad_alloc`, is not caught and does end
// the process.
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

/// The point at which a test host makes the store's thread wait or fail.
///
/// The two values that act inside the module item's write have no effect unless the job stores the module item and at
/// least 4096 bytes of it are written. The two that wait do so until `ProgramStore::stopForExit` is called, so
/// `ProgramStore::settle` must not be called before it.
enum class ProgramStoreHold {
    None,
    InModuleWrite,        ///< Waits inside the write of the module item, and then completes it.
    BetweenItems,         ///< Waits before the plan, after the module item if that is stored.
    FatalInModuleWrite,   ///< Reports a failed allocation to LLVM inside the write of the module item.
};

/// What one `ProgramStore` is to store, and where.
///
/// `cache`, and whatever `module`, `plan` and `facts` refer to, are not owned. The store's thread uses them, so they
/// must stay valid until the store is destroyed; the return of `ProgramStore::stopForExit` is not enough. The module,
/// the plan and the facts must not change in that time.
struct ProgramStoreJob {
    ProgramCache *cache = nullptr;      ///< If null, nothing is stored.
    ProgramKey key;
    mlir::ModuleOp module;              ///< The frozen module. Must not be null if `storeModule` is set.
    /// If not empty, this is stored as the module item, and `module` is not looked at. For a program lowered in parts,
    /// whose module can be made again from the results for its fragments.
    std::string recipe;
    const UnitPlan *plan = nullptr;     ///< Must not be null if `storePlan` is set.
    const SplitFacts *facts = nullptr;  ///< Must be bound to their module. If null, no facts are stored.
    std::vector<std::string> externs;   ///< The external names, as `encodeExternNames` needs them.
    /// Which items to store. The tier facts and the manifest have no flag here.
    bool storeModule = false, storePlan = false, storeFacts = false, storeExterns = false;
    /// The set to which the items are added if `storeModule` is false. Otherwise it is not used.
    Digest setId{};
    CompileThreadHooks hooks;           ///< Only the two thread hooks are called.
    ProgramStoreHold hold = ProgramStoreHold::None;
    /// The manifest of the run's compiled objects, or null for none. Other threads may add to it meanwhile.
    ///
    /// It is handed over whole each time, and only if it has entries and has changed since it was last handed over or,
    /// the first time, since `manifestLoaded`. The thread looks for a change once the other items are done, then about
    /// once a second, and also when tier facts arrive. It does not look again at exit, so the last changes before it
    /// can be lost.
    std::shared_ptr<ProgramManifest> manifest;
    uint64_t manifestLoaded = 0;   ///< The generation of `manifest` that the set already holds; 0 for none.
};

/// A thread that stores the program set of one run, as the file comment describes.
///
/// `start` makes one. The thread blocks the signals that do not report a crash, except on Windows, and has the priority
/// that `setSpeculativePriority` gives. The member functions may be called from several threads at once.
///
/// The destructor does what `stopForExit` does and then waits for the thread to end, so it can block for longer. It
/// does not wait for a parked thread, which stays behind.
class ProgramStore {
public:
    /// Starts a thread that does `job`. Returns null, and starts nothing, if `job` has no cache, or has no manifest and
    /// sets none of the `store` members. Throws `std::system_error` if the thread cannot be created.
    static std::unique_ptr<ProgramStore> start(ProgramStoreJob job);

    /// Returns how many times the manifest has been handed to the cache.
    unsigned manifestStores() const;

    ~ProgramStore();

    /// Tells the thread to stop, because the process is about to exit. May be called more than once.
    ///
    /// Blocks only while the module item is being written. When it returns the thread may still be handing items over.
    /// Returns `wanted()` less `handed()` as they are then, which does not count the manifest.
    unsigned stopForExit();

    /// Lets the thread hand over all it has to store, the manifest as it is by then included, and waits until it will
    /// store nothing more. Tier facts offered later may be dropped. After `stopForExit` it only waits. For test hosts.
    void settle();

    /// Offers the tier facts, encoded by `encodeSplitFacts`, to be stored once the thread is done with the items of the
    /// job. Does not wait for that.
    ///
    /// They are dropped if tier facts were accepted before, if `stopForExit` has been called, or if the thread has
    /// finished storing or is parked. Facts that were accepted are lost too if one of the last three happens before the
    /// thread takes them.
    void offerTierFacts(std::string bytes);

    /// Returns how many items have been handed to the cache, the manifest not counted.
    unsigned handed() const;
    /// Returns how many items there are to hand over: those that the job asked for, and the tier facts once they are
    /// accepted. The manifest is not counted.
    unsigned wanted() const;
    /// Returns whether an LLVM fatal error or failed allocation has parked the thread.
    bool parked() const;

private:
    /// How far the thread has come.
    ///
    /// `stopForExit` waits only while it is `ModuleWrite`, which ends before the module item is handed over. `Items`
    /// covers that and everything after it, and the whole job if the module item is not stored. In `Done` nothing more
    /// is stored, but the thread may not have ended yet. `Done` and `Parked` are final.
    enum class Phase { Idle, ModuleWrite, Items, Done, Parked };
    class HoldStream;

    /// Creates a store for `job` without starting its thread.
    explicit ProgramStore(ProgramStoreJob job);
    /// Does the job. This is the thread's main function.
    void run();
    /// Returns whether `stopForExit` has been called.
    bool exiting();
    /// Parks the calling thread, which must be the store's. Calls `beforePark` with `reason` first, unless it is null.
    [[noreturn]] void park(const char *reason, void (*beforePark)(const char *reason));
    /// Parks the calling thread if it is the thread of a store, and returns if it is not. The store's thread installs
    /// this function with `setThreadFatalPark`.
    static void parkThisThread(const char *reason, void (*beforePark)(const char *reason));

    ProgramStoreJob job_;   ///< Used only by the thread once that has started.
    unsigned wanted_ = 0;
    /// Guards `wanted_` and the members below, except `cv_` and `thread_`. It is mutable so that `const` functions can
    /// lock it.
    mutable std::mutex mu_;
    std::condition_variable cv_;   ///< Wakes the thread for a request, and callers that wait for a phase to end.
    Phase phase_ = Phase::Idle;
    bool exiting_ = false;
    bool settling_ = false;
    unsigned handed_ = 0;
    unsigned manifestStores_ = 0;
    std::string tierFacts_;   ///< The facts accepted, until the thread takes them.
    bool tierFactsOffered_ = false, tierFactsTaken_ = false;
    std::thread thread_;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_STORE_H
