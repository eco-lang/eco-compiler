//===- EcoRunner.hpp - In-process execution engine for Eco MLIR -----------===//
//
// Runs a program written in Eco dialect MLIR inside the calling process, so that C++ code can run one and inspect
// what it printed and returned without starting a separate executable.
//
// An `EcoRunner` takes MLIR text and loads it with the lazy JIT's loader (`eco::jit::loadProgram`,
// plans/eco-run-jit-05-lazy-engine.md): the closed-world Eco-to-LLVM pipeline once, then each unit lowered by the AOT
// backend on a compile thread the first time one of its functions is called (or every unit before `main` in eager
// mode). It then calls `main`. The result is a `RunResult`.
//
// `ECO_RUNNER_FLAGS` adds engine flags to every run of every runner: blank-separated `-O0`..`-O3`, `--eager` and
// `--jit-threads=<n>` (0..256), the last occurrence winning. An invalid value makes every run fail with
// `ECO_RUNNER_FLAGS: <error>`.
//
// The compiled program runs on the process's runtime, not on a private copy of it, and is started by the runtime's
// one start sequence, `eco::runProgram` (runtime/src/platform/ProgramStart.hpp). The heap is the one
// `Elm::Allocator` instance, the GC's stack map table is the one `Elm::globalStackMap`, and the exit code is the one
// `eco_set_exit_code` keeps. A run makes the calling thread the mutator for its duration, as
// `Elm::Allocator::initThread` describes, or with `Options::programThread` a new thread of
// `eco::kProgramStackSize` bytes. Two runs therefore must not overlap, from one runner or from several, and a run
// inherits whatever heap state earlier runs left unless `reset` is called between them. Only printed output is kept
// per thread: the capture functions below redirect the calling thread's print destination, which is set by
// `eco_set_output_stream`; with `programThread` the calling thread's destination is carried onto the program's
// thread for the run.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_RUNNER_HPP
#define ECO_RUNNER_HPP

#include "../jit/EcoJITTypes.h"
#include "../jit/EcoTiering.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco {

//===----------------------------------------------------------------------===//
// Output Capture API
//===----------------------------------------------------------------------===//

// Starts collecting, in a buffer of the calling thread's, everything the runtime prints on that thread, instead of
// writing it to stderr.
//
// What counts as printed output is what `eco_set_output_stream` redirects. Any text the buffer already held is
// discarded, and the thread's previous print destination is replaced, not saved.
void startOutputCapture();

// Returns the calling thread's captured text and empties the buffer, and sends that thread's printed output to stderr
// again.
//
// Returns an empty string if `startOutputCapture` was not called on this thread since the buffer was last emptied.
std::string stopOutputCapture();

// Returns whether the calling thread is between `startOutputCapture` and `stopOutputCapture`.
//
// It reflects only those two functions: a destination set directly with `eco_set_output_stream` is not seen.
bool isCapturingOutput();

//===----------------------------------------------------------------------===//
// RunResult
//===----------------------------------------------------------------------===//

/**
 * The outcome of one `EcoRunner::run` or `EcoRunner::runFile`: whether the program ran, and what it returned and
 * printed.
 *
 * `success` is false when the source could not be read, parsed or lowered, the engine could not be built, or the
 * module has no `main` to call; `errorMessage` then says which. A program that calls `eco_crash` ends the
 * process instead of producing a result.
 */
struct RunResult {
    bool success = false;
    int64_t returnValue = 0;           // What `main` wrote to the call's 64-bit result slot; 0 unless `success`.
    int exitCode = 0;                  // The exit code the program recorded, or 0; 0 unless `success`.
    std::string output;                // What this thread printed in `main` if `Options::captureOutput`; else empty.
    std::string errorMessage;          // Empty when `success`.
    bool tierOn = false;               // Tiering (eco-run's tier-up, HEAP_106) was running when `main` started.
    uint64_t tierPublished = 0;        // Units whose tier-1 object was published during the run.

    // Returns `success`.
    explicit operator bool() const { return success; }
};

//===----------------------------------------------------------------------===//
// EcoRunner
//===----------------------------------------------------------------------===//

/**
 * A reusable driver that compiles Eco dialect MLIR and runs its `main` in this process.
 *
 * Each run is independent at the compiler level: it parses into a fresh MLIR context and builds a fresh engine,
 * which is destroyed when the run returns. At the runtime level it is not, as the file comment says: runs share
 * the process heap, stack map table and exit code, must not overlap, and are isolated from one another only by
 * `reset`.
 *
 * Constructing a runner initializes LLVM's native target, once per process, and outside Windows sets `SIGPIPE`
 * to be ignored for the whole process, so that a write to a closed pipe fails with an error instead of killing it.
 *
 * A runner can be moved but not copied. A moved-from runner may only be assigned to or destroyed; `run` and
 * `runFile` on it dereference a null pointer.
 *
 * @code
 *     EcoRunner runner;
 *     runner.reset();
 *     auto result = runner.runFile("test.mlir");
 *     if (result.success) {
 *         // Check result.output, result.returnValue
 *     }
 * @endcode
 */
class EcoRunner {
public:
    /**
     * The settings a runner applies to each run.
     */
    struct Options {
        unsigned optLevel = 0;         // The level every unit is lowered at, 0..3.
        unsigned jitThreads = 0;       // Compile threads, 0..256; 0 automatic.
        bool eager = false;            // Lowers every unit before `main` instead of on first call.
        // Which units idle compile threads lower ahead of their first call: Default is ECO_RUN_SPECULATE, else
        // `plan` (plans/eco-run-jit-06-speculative-lowering.md); off in eager mode and with one compile thread.
        eco::jit::SpeculatePolicy speculate = eco::jit::SpeculatePolicy::Default;
        // Whether hot units are lowered again at -O2 while the program runs (plans/eco-run-tiering.md): Default is
        // ECO_RUN_TIER, else off.
        eco::jit::TierPolicy tier = eco::jit::TierPolicy::Default;
        bool captureOutput = true;     // Collects what `main` prints into `RunResult::output`.

        // Runs `main` on a new thread of `eco::kProgramStackSize` bytes, as a native executable does, instead of on
        // the calling thread. The calling thread's print destination (`eco_set_output_stream`) is carried onto that
        // thread for the run, and output capture happens there. Off by default.
        bool programThread = false;

        // The linker (plans/eco-run-jit-11-jitlink.md); empty: ECO_JIT_LINKER, else the platform default.
        std::optional<eco::jit::JITLinkerKind> linker;
    };

    // Creates a runner with the default `Options`.
    EcoRunner();
    // Creates a runner that applies `options` to each run.
    explicit EcoRunner(const Options& options);
    ~EcoRunner();

    EcoRunner(const EcoRunner&) = delete;
    EcoRunner& operator=(const EcoRunner&) = delete;
    EcoRunner(EcoRunner&&) noexcept;
    EcoRunner& operator=(EcoRunner&&) noexcept;

    // Discards the process heap and every thread's heap, and reconfigures the allocator with the configuration the
    // environment gives: the defaults, overridden by `$ECO_HEAP_CONFIG` and the `ECO_GC_*` and `ECO_NURSERY_*`
    // variables, as `Elm::Allocator::environmentConfig` describes.
    //
    // It affects the whole process, not only this runner, and must not be called while a run is in progress.
    // Applying the environment's configuration, rather than keeping the current one, means that a run after
    // `reset` sees the configuration a standalone program would, whatever some other code installed before.
    // Throws what `Elm::Allocator::environmentConfig` throws for an invalid configuration.
    void reset();

    // Parses `source` as an MLIR module, loads it into the lazy JIT, and calls its `main` on the calling thread, or
    // on a new thread of `eco::kProgramStackSize` bytes with `Options::programThread`.
    //
    // `main` must take no arguments and return nothing wider than 64 bits; nothing checks this. The module is
    // loaded first (its data, start-up and pinned units linked, their stack map sections added to
    // `Elm::globalStackMap`). Then, in the steps of `eco::runProgram`, the run initializes the allocator if nothing
    // has, makes the running thread the mutator, registers the kernel's GC roots, checks the stack maps, calls
    // `__eco_init_globals` if the module defines it, registers the effect managers, and sets the exit code to 0 so
    // that a code recorded by an earlier run does not show through. Once the call to `main` returns, with or without
    // an error, the running thread's heap is destroyed, then the engine (its sections leave the stack map). A unit
    // that fails to lower after the program started ends the process with status 125 and one line
    // `EcoRunner: cannot lower or link <function>: <error>`.
    RunResult run(const std::string& source);

    // Reads the file at `filePath` and runs its contents as `run` does. A file that cannot be read gives a
    // result with `success` false.
    RunResult runFile(const std::string& filePath);

    // Replaces the options applied to later runs.
    void setOptions(const Options& options) { options_ = options; }

    // Returns the options applied to each run. The reference is valid until the runner is destroyed.
    const Options& getOptions() const { return options_; }

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    Options options_;
};

} // namespace eco

#endif // ECO_RUNNER_HPP
