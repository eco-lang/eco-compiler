//===- EcoProgramModuleLoad.h - The program module loaded in the background -===//
//
// When a cache holds the machine code that a program needs, the program can start before its MLIR module has been
// read. This component reads the module on a thread of its own, the load thread, so that only the code that needs the
// module has to wait for it.
//
// The module is the frozen module that EcoProgramItems.h describes, stored as bytes by `writeProgramModule`. With it
// belong the split facts, `SplitFacts` in EcoSplit.h, which say what lowering a part of the module must know about the
// whole. Facts can be decoded before the module is there. They are then unbound, which means that they refer to no
// module and serve only some of their functions. A load therefore has two steps: it reads the module, and it binds the
// facts to it.
//
// Stored bytes can turn out to be bad. If the module cannot be read, or the facts do not bind to it, the load can
// fall back: it has the module made again from the program's input, and binds the facts to that one. If the fallback
// returns an error, or the facts do not bind to its module either, the process ends with a fatal error.
//
// `LoadLatch`, in EcoLoadLatch.h, has the rules for waiting, for exit and for a parked thread. Two things follow
// here. `stopForExit`, called during the load, waits for all of it, a fallback included. And any other LLVM fatal
// error on the load thread, even one in the fallback, need not end the process: if the installed handler calls
// `absorbSpeculativeFatal`, in EcoLazyEngine.h, the thread is parked, the load goes no further, and whoever waits for
// the module gets an error.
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

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {
struct SplitFacts;
class LoweringStats;
}

namespace eco::jit {

/// One load of a program's module on a thread of its own, and the module that it yields.
///
/// `start` creates the object and begins the load. The object owns the module, so a module that `wait` or
/// `moduleIfReady` returned, and facts that the load bound to it, must not be used once the object is destroyed.
///
/// The member functions other than `start` may be called from several threads at once. The callbacks in `Options`,
/// except `hooks.threadEnding`, must not call `wait` or `stopForExit`, because the load thread would then wait for
/// itself, for ever.
///
/// The destructor does what `stopForExit` does and then joins the load thread, or detaches it if it is parked. It must
/// not run on the load thread.
class ProgramModuleLoad {
public:
    /// What to load, and what to do when that fails.
    ///
    /// The callbacks are called on the load thread and must not throw: an exception that escapes one ends the process.
    /// They are kept until the `ProgramModuleLoad` is destroyed, and what they refer to must last as long as the load
    /// can call them.
    struct Options {
        std::unique_ptr<llvm::MemoryBuffer> bytes;   ///< As `writeProgramModule` wrote them. Must not be null.
        /// If set, makes the module in place of reading `bytes`, which may then be null. It gets the program's input, which
        /// must be in `source`, and must bring the module to the state that `coldPath` describes. It may leave the bodies
        /// of functions unread and must then set `scan`. If it returns an error, the bytes count as bad.
        std::function<llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>(
            llvm::StringRef source, std::shared_ptr<const symscan::ProgramScan> &scan)>
            make;
        /// The context to create the module in. Must not be null, and must outlive the `ProgramModuleLoad`.
        ///
        /// It must meet the requirements of `readProgramModule`. If other threads use it during the load,
        /// multithreading must be enabled on it, and every dialect that they or the load need must be loaded in it
        /// before `start`, because loading a dialect changes tables of the context that other threads read without a
        /// lock. The LLVM translations that lowering needs, which `registerSplitTranslations` registers, are not
        /// registered by reading `bytes`.
        mlir::MLIRContext *context = nullptr;
        /// The facts to bind to the module, or null for none. They must be unbound and decoded in `context`, and must
        /// last until the load has ended. During the load only the functions that `decodeSplitFactsUnbound` lists,
        /// except `splitFactsBound`, may use them. If the load does not succeed they stay unbound.
        SplitFacts *facts = nullptr;
        /// Of these only `threadStarted` and `threadEnding` are called, for the load thread.
        CompileThreadHooks hooks;
        ModuleLoadHold hold = ModuleLoadHold::None;
        /// Called with the reason when reading `bytes` or binding the facts to their module returns an error, before
        /// any fallback, so that the bad bytes can be removed from where they are stored. Not called for an LLVM
        /// fatal error that parks the thread. May be empty.
        std::function<void(const std::string &why)> onFailure;
        /// Where times are recorded, or null. Must outlive the `ProgramModuleLoad`.
        ///
        /// A load that succeeds is recorded as `program: module load (background)`, or
        /// `program: module load (background, fallback)`, and each call of `wait` that blocked as
        /// `program: module wait`. The names begin with two spaces.
        LoweringStats *stats = nullptr;
        /// The program's input, for `coldPath`. The fallback takes it over. If the fallback is not needed, it is
        /// released when the load succeeds. If it is null there is no fallback.
        std::unique_ptr<llvm::MemoryBuffer> source;
        /// The fallback, called with `source` at most once. If it is empty there is none, and a load whose bytes are
        /// bad fails with an error.
        ///
        /// It must create the module in `context` and bring it to the state in which the module in `bytes` was stored:
        /// lowered by the whole-program passes and then changed by `prepareSplitSource`. If it returns an error, or
        /// `facts` do not bind to its module, the process ends with a fatal error that names the program cache.
        std::function<llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>(
            std::unique_ptr<llvm::MemoryBuffer>)>
            coldPath;
        /// Whether to treat `bytes` as unreadable without looking at them. Meant for test hosts.
        bool failParseForTest = false;
    };

    /// Starts loading what `options` describes on a new thread.
    ///
    /// Throws `std::system_error` if the thread cannot be created.
    static std::shared_ptr<ProgramModuleLoad> start(Options options);
    ~ProgramModuleLoad();

    /// Blocks until the load has ended, and returns the module. The module is valid until this object is destroyed,
    /// and must not be changed, because other callers get the same one.
    ///
    /// Returns an error if the load failed, if its thread was parked, or if `stopForExit` came before the load began.
    /// Call it with no lock held: it can block for as long as the load and its fallback take, and until a hold ends.
    llvm::Expected<mlir::ModuleOp> wait();
    /// Returns the scan that came with the module, or null if there is none. Call it only after `wait` gave the module.
    const symscan::ProgramScan *scan() const { return scan_.get(); }
    /// Returns the module, valid as for `wait`, or a null module if the load has not succeeded. Does not wait.
    mlir::ModuleOp moduleIfReady() const;
    /// Returns whether the load has ended, in success, failure or a parked thread, without waiting for it. If so,
    /// `wait` does not block.
    bool ended() const;
    /// Lets a load held by `ModuleLoadHold::UntilMain` begin. Has no effect on any other load.
    void mainStarted();
    /// Keeps the load from running if it has not begun, and blocks until it has ended, a fallback included. A parked
    /// thread counts as ended. May be called more than once.
    ///
    /// After it returns the load runs no more MLIR code. A process that calls it before it exits therefore does not
    /// destroy its static objects while the load still runs such code.
    void stopForExit();

    /// Returns how long the load took, a fallback included. It is zero until the load has returned, and stays zero if
    /// the load never began or its thread was parked.
    std::chrono::steady_clock::duration loadTime() const;
    /// Returns the sum of the times that finished calls of `wait` were blocked. Calls that were blocked at the same
    /// time each count in full.
    std::chrono::steady_clock::duration waitTime() const;
    /// Returns how many finished calls of `wait` had to block.
    uint64_t waits() const;
    /// Returns a short text for a report that says how far the load has come, such as `parsing` or
    /// `loaded (fallback)`. The string is a literal and is always valid.
    const char *stateName() const;
    /// Returns whether the module was made by the fallback. It is false until the fallback has succeeded.
    bool fellBack() const { return fellBack_.load(); }

    ProgramModuleLoad(const ProgramModuleLoad &) = delete;
    ProgramModuleLoad &operator=(const ProgramModuleLoad &) = delete;

private:
    /// Keeps `options` without starting anything; `start` does that.
    explicit ProgramModuleLoad(Options options);
    /// Does the load, on the load thread: reads the module, binds the facts, and falls back if either fails.
    ///
    /// Returns an empty string on success, with `module_` set and both buffers released. Returns the reason if a step
    /// failed and there is no fallback. Ends the process if the fallback returns an error or the facts do not bind to
    /// its module. Does not return if the thread is parked.
    std::string load();
    /// Parks the calling thread for ever if it is a load thread, and returns at once on any other. Just before parking
    /// it calls `beforePark` with `reason`, unless `beforePark` is null. `reason` must not be null.
    ///
    /// The load thread installs it with `setThreadFatalPark`.
    static void parkThisThread(const char *reason, void (*beforePark)(const char *reason));

    Options options_;   ///< The load thread uses it without a lock. Only `load` changes it.
    mlir::OwningOpRef<mlir::ModuleOp> module_;   ///< Written by the load; read by others only after it succeeded.
    std::shared_ptr<const symscan::ProgramScan> scan_;   ///< As `module_`.
    std::atomic<bool> fellBack_{false};
    /// The last member, so that its destructor joins the thread, or detaches it if parked, before the others are
    /// destroyed.
    LoadLatch latch_;
};

} // namespace eco::jit

#endif // ECO_PROGRAM_MODULE_LOAD_H
