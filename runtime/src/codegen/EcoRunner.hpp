//===- EcoRunner.hpp - In-process execution engine for Eco MLIR -----------===//
//
// Running a compiled Elm program normally takes an executable of its own. This component runs one inside the calling
// process instead, so that C++ code, such as a test, can run many programs one after another and look at what each
// returned and at the output that was captured from it.
//
// An `EcoRunner` takes a program as MLIR, loads it with `eco::jit::loadProgram` and calls its `main` through
// `eco::runProgram`, which has the start sequence. The loader cuts the program into units, groups of functions that are
// lowered to machine code together. Where the platform allows it, a unit that need not be ready at the start is by
// default lowered on a compile thread when one of its functions is first called, or possibly earlier, if such a thread
// is idle. A run is described by a `RunResult`.
//
// Each run has its own compiler state, but the runtime under it belongs to the process. The heap is that of the one
// `Elm::Allocator`, the collector finds roots in compiled code through the one `Elm::globalStackMap`, and the exit code
// is the one that `eco_set_exit_code` records. Two things follow. Runs must not overlap, whether they come from one
// runner or from several. And a run starts with whatever state the allocator was left in, unless `EcoRunner::reset` is
// called first.
//
// The output of the runtime's print functions, in contrast, is directed per thread. Each thread has a print
// destination, which `eco_set_output_stream` sets, and the capture functions below point the calling thread's at a
// buffer. Text written directly to stdout or stderr does not go through it.
//
// The environment variable `ECO_RUNNER_FLAGS` changes the engine settings of the runners in a process without a change
// to their code. It holds flags separated by spaces, which take precedence over `EcoRunner::Options`: `-O0` to `-O3`,
// `--eager`, `--jit-threads=<n>` with n from 0 to 256, `--speculate=off|plan|refs` and `--tier=off|on`. A later flag
// replaces an earlier one, except that nothing takes back `--eager`. A runner reads the variable when it is
// constructed. If the value is invalid, its runs fail with the message `ECO_RUNNER_FLAGS: <error>`.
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

/// Starts collecting what the runtime prints on the calling thread, instead of writing it to stderr.
///
/// `eco_set_output_stream` says which output that is. Text already captured on this thread is discarded. The thread's
/// previous print destination is replaced, not saved.
void startOutputCapture();

/// Returns the text captured on the calling thread, forgets it, and makes stderr the thread's print destination.
///
/// Returns an empty string if this thread is not capturing. Its print destination becomes stderr even then.
std::string stopOutputCapture();

/// Returns whether the calling thread has called `startOutputCapture` and not yet `stopOutputCapture`.
///
/// A destination set directly with `eco_set_output_stream` makes no difference to the result.
bool isCapturingOutput();

//===----------------------------------------------------------------------===//
// RunResult
//===----------------------------------------------------------------------===//

/// The outcome of one `EcoRunner::run` or `EcoRunner::runFile`.
///
/// `success` is false, and `errorMessage` says why, if the program could not be read, loaded or started, if
/// `ECO_RUNNER_FLAGS` is invalid, or if the load refuses the value of another environment variable. In a build with
/// `ECO_RUN_TIER_TESTING` it is also false if an `ECO_RUN_TIER_TEST_*` variable is invalid, or if a run that such a
/// variable asks to be checked did not use tier-1 code as expected. That check comes after `main` has returned, so
/// `output` is then filled in.
///
/// There is no result for a program that ends the process, as `eco_crash` does.
struct RunResult {
    bool success = false;
    /// What calling `main` as a function that returns an `int64_t` gave; 0 unless `success`. The program's heap is
    /// gone, so if this is a reference to a heap object it must not be followed.
    int64_t returnValue = 0;
    int exitCode = 0;                  ///< The exit code the program recorded, or 0 if none; 0 unless `success`.
    /// What `main` sent to its thread's print destination, such as the text of `Debug.log`; empty without
    /// `Options::captureOutput`.
    std::string output;
    std::string errorMessage;          ///< Empty when `success`.
    /// Whether tiering, which lowers busy units again at a higher level, was on when `main` started.
    bool tierOn = false;
    uint64_t tierPublished = 0;        ///< Units whose code from that second lowering, tier 1, was put into use.

    /// Returns `success`.
    explicit operator bool() const { return success; }
};

//===----------------------------------------------------------------------===//
// EcoRunner
//===----------------------------------------------------------------------===//

/// A runner of Eco MLIR programs in this process, with the settings it applies to each run.
///
/// Each run parses into a fresh MLIR context and makes a fresh engine, which is destroyed before the run returns. The
/// runtime is shared, as the file comment describes: runs must not overlap, and `reset` discards every heap in the
/// process.
///
/// Except on Windows, constructing a runner sets SIGPIPE to be ignored for the whole process, so that a write to a
/// closed pipe fails with an error instead of ending the process.
///
/// A runner can be moved but not copied. A moved-from runner may only be assigned to or destroyed.
///
///     EcoRunner runner;
///     runner.reset();
///     auto result = runner.runFile("test.mlir");
///     if (result.success) {
///         // Check result.output, result.returnValue
///     }
class EcoRunner {
public:
    /// The settings of a run. Flags in `ECO_RUNNER_FLAGS` take precedence over them.
    struct Options {
        unsigned optLevel = 0;         ///< The level units are lowered at, 0 to 3; a higher number counts as 3.
        unsigned jitThreads = 0;       ///< Compile threads, at most 256; 0 lets the engine choose.
        /// Whether every unit is lowered before `main`. `ECO_JIT_EAGER=1` asks for the same, and it is always done on a
        /// platform other than Linux x86-64.
        bool eager = false;
        /// Which units idle compile threads lower ahead of their first call. For `Default`, `ECO_RUN_SPECULATE`
        /// decides, or else `eco::jit::kDefaultSpeculatePolicy`. In eager mode, with one compile thread or with one
        /// available CPU, the policy is `Off`.
        eco::jit::SpeculatePolicy speculate = eco::jit::SpeculatePolicy::Default;
        /// Whether busy units are lowered again at `eco::jit::kTierUpLevel` while the program runs. For `Default`,
        /// `ECO_RUN_TIER` decides, or else it is off. `eco::jit::resolveTierPolicyWith` lists when `On` is refused, for
        /// example in eager mode. The program then runs without tiering.
        eco::jit::TierPolicy tier = eco::jit::TierPolicy::Default;
        /// Whether `RunResult::output` collects what `main` sends to its thread's print destination.
        bool captureOutput = true;

        /// Whether the program runs on a new thread with a stack of `eco::kProgramStackSize` bytes, instead of on the
        /// calling thread. If the thread cannot be created, the calling thread is used after all, and once `main` has
        /// returned its print destination is stderr.
        ///
        /// Without `captureOutput`, the new thread gets the calling thread's print destination for the time that `main`
        /// runs.
        bool programThread = false;

        /// The linker. If it is not set, `ECO_JIT_LINKER` names it, or else it is the platform's default.
        std::optional<eco::jit::JITLinkerKind> linker;
    };

    /// Creates a runner with the default `Options`.
    EcoRunner();
    /// Creates a runner that applies `options` to each run.
    explicit EcoRunner(const Options& options);
    ~EcoRunner();

    EcoRunner(const EcoRunner&) = delete;
    EcoRunner& operator=(const EcoRunner&) = delete;
    EcoRunner(EcoRunner&&) noexcept;
    EcoRunner& operator=(EcoRunner&&) noexcept;

    /// Discards the heaps of all threads and gives the allocator the configuration that a process started now would
    /// have.
    ///
    /// That is the default one, overridden by the environment as `Elm::Allocator::environmentConfig` describes,
    /// whatever other code installed before. The helper jitter, a test setting that the function also returns, is not
    /// applied. Throws what that function throws for an invalid configuration.
    ///
    /// The whole process is affected, not only this runner. It must not be called while a program is running. A thread
    /// other than the caller that had a heap may be left with a pointer to the destroyed one, and must not use the Elm
    /// heap, or run a program on itself, while it has that pointer. The exit code and the stack maps are left alone.
    void reset();

    /// Loads the program in `source` and runs its `main`, on the thread that `Options::programThread` selects.
    ///
    /// `source` holds a program in a form that `eco::jit::loadProgram` accepts. Its `main` must take no arguments and
    /// return at most 64 bits, which nothing here checks. The call blocks until `main` has returned, the heap of the
    /// thread that ran it is destroyed, and then the engine with the program's code.
    ///
    /// If the program runs on the calling thread, a heap that the thread already has is used and destroyed. With
    /// `Options::captureOutput` a run that reaches `main` then also ends any capture in progress on the thread, and
    /// leaves its print destination at stderr.
    ///
    /// If the program's thread has no heap when the program starts and another thread has one, the process is aborted,
    /// unless `Elm::Allocator::allowMultipleMutators` permits a second heap. For a program on a new thread, a
    /// heap of the calling thread is such a heap.
    ///
    /// Once the program has been loaded, a unit that it needs and that cannot be lowered ends the process with status
    /// 125, after the line `EcoRunner: cannot lower or link <function>: <error>` on stderr. An LLVM fatal error
    /// normally ends the process with that status too, even during the load. Exceptions, such as the allocator's for an
    /// invalid configuration, are not caught; `eco::runProgram` says what they leave behind.
    RunResult run(const std::string& source);

    /// Runs the program in the file at `filePath`, as `run` does. If the file cannot be read, the run fails.
    RunResult runFile(const std::string& filePath);

    /// Replaces the options, for later runs.
    void setOptions(const Options& options) { options_ = options; }

    /// Returns the options applied to each run. The reference is valid until the runner is destroyed, and shows later
    /// changes to them.
    const Options& getOptions() const { return options_; }

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    Options options_;
};

} // namespace eco

#endif // ECO_RUNNER_HPP
