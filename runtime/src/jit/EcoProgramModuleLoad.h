//===- EcoProgramModuleLoad.h - The program module loaded in the background -===//
//
// Tiering 12, A5 (plans/eco-run-tiering-12-lazy-cached-startup.md, sub-step S7). On a warm start
// whose plan, facts and external names all came from the program cache, start-up needs the
// program's module only for units that miss the unit cache: the module item is parsed on a
// loader thread started at once, and a latch marks it ready. Every path that needs the module
// waits on the latch, holding no lock (`wait`). The base facts were decoded without the module
// (`decodeSplitFactsUnbound`); the loader binds them before it opens the latch.
//
// The loader thread parses MLIR, so it has the program-item serialiser's two problems (A3,
// JITC_003): a fatal error on it parks the thread (the crash reporter notes it; every waiter gets
// an error), and it does not run during exit: `stopForExit` keeps a load that has not started
// from starting and waits for a parse in progress (never longer than the eager load before main
// would have taken).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_MODULE_LOAD_H
#define ECO_PROGRAM_MODULE_LOAD_H

#include "EcoJITTypes.h"
#include "EcoLoadLatch.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <atomic>
#include <thread>

namespace eco {
struct SplitFacts;
class LoweringStats;
}

namespace eco::jit {

class ProgramModuleLoad {
public:
    struct Options {
        std::unique_ptr<llvm::MemoryBuffer> bytes;   // the module item's payload
        mlir::MLIRContext *context = nullptr;        // dialects and translations loaded
        SplitFacts *facts = nullptr;                 // decoded unbound; bound after the parse
        CompileThreadHooks hooks;
        ModuleLoadHold hold = ModuleLoadHold::None;
        // Called on the loader thread when the bytes do not parse or the facts do not bind
        // (the program cache removes the item, so the next run takes the cold path).
        std::function<void(const std::string &why)> onFailure;
        // Rows `  program: module load (background)` (the parse and binding, on the loader
        // thread) and `  program: module wait` (each wait on the latch that blocked).
        LoweringStats *stats = nullptr;
        // R-B38: a bad set never fails a run. The program's input, kept until the latch opens,
        // and today's cold path on it (parse, pipeline, prepareSplitSource) in `context`: run on
        // the loader thread when the item does not parse or the facts do not bind; the cached
        // facts are then bound to its module. If they do not bind to that either, the run ends
        // with a fatal internal error naming the program cache.
        std::unique_ptr<llvm::MemoryBuffer> source;
        std::function<llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>(
            std::unique_ptr<llvm::MemoryBuffer>)>
            coldPath;
        // Test hosts only (ECO_RUN_TIER_TEST_MODULE_LOAD=fail-parse): the item's parse fails.
        bool failParseForTest = false;
    };

    // Starts the loader thread.
    static std::shared_ptr<ProgramModuleLoad> start(Options options);
    ~ProgramModuleLoad();

    // The module, once loaded; waits for the latch. An error when the load failed, parked, or
    // was stopped by the exit before it ran.
    llvm::Expected<mlir::ModuleOp> wait();
    // The module if the latch is open, else null; never waits.
    mlir::ModuleOp moduleIfReady() const;
    // Whether `wait` would return at once (loaded, failed, parked or stopped); never waits. The
    // tier scheduler asks it before it builds the tier facts (U21, HEAP_106).
    bool ended() const;
    // Opens the test hold `UntilMain`.
    void mainStarted();
    // See the file comment. Idempotent.
    void stopForExit();

    // For the report: the parse and bind time on the loader thread, the time callers spent
    // waiting on the latch and how many waited, and a word for the state.
    std::chrono::steady_clock::duration loadTime() const;
    std::chrono::steady_clock::duration waitTime() const;
    uint64_t waits() const;
    const char *stateName() const;
    // Whether the module came from the fallback (R-B38).
    bool fellBack() const { return fellBack_.load(); }

    ProgramModuleLoad(const ProgramModuleLoad &) = delete;
    ProgramModuleLoad &operator=(const ProgramModuleLoad &) = delete;

private:
    explicit ProgramModuleLoad(Options options);
    std::string load();   // on the latch's thread: parse, then bind the facts
    static void parkThisThread(const char *reason, void (*beforePark)(const char *reason));

    Options options_;
    mlir::OwningOpRef<mlir::ModuleOp> module_;   // written before the latch opens
    std::atomic<bool> fellBack_{false};
    LoadLatch latch_;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_MODULE_LOAD_H
