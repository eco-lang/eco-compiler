// The one start sequence of an Elm program, shared by every host that runs one: native executables
// (`codegen/eco_entry.cpp`), embedded programs (`embed/eco_embed.cpp`), `EcoRunner`, `ecoc -emit=jit` and
// `eco-run`.
//
// `runProgram` runs the steps every host needs, in one fixed order on the program's mutator thread: the
// allocator, the thread heap, the kernels' GC roots, the stack maps, the module globals, the effect managers,
// `main`, the exit-time major collection and the thread's cleanup. What differs between hosts is passed in as
// `ProgramHooks`: how the stack maps are found, how `main` is called, what runs just before and after it, and
// whether the program gets a thread of its own. The order is invariant HEAP_104 (`ProgramStartOrder`).
//
// Process setup is not part of a run. `initProgramProcess` (unbuffered stdio, SIGPIPE ignored, the main thread
// recorded) belongs first in a host's `main`; `installExitStatistics` (the GC statistics printed at exit and on a
// fatal signal) belongs just before `runProgram`, once the host's own fallible work is done.
//
// The runtime references no kernel symbol: the kernels' registrars are hook fields, so the runtime archive does
// not depend on the kernel archives (plans/eco-run-jit-02-program-start.md, D2).

#pragma once

#include "TestHooks.hpp"

#include <cstddef>
#include <cstdint>

/// Whether this build has the signal storm test hook (`ECO_TEST_SIGNAL_STORM_HZ`, below).
#if ECO_TEST_HOOKS && defined(__linux__)
#define ECO_SIGNAL_STORM_HOOK 1
#else
#define ECO_SIGNAL_STORM_HOOK 0
#endif

namespace eco {

#if ECO_SIGNAL_STORM_HOOK
// The signal storm, a test hook (SYS_013; plans/eco-run-tiering-04-mutator-signals.md). When the
// environment variable `ECO_TEST_SIGNAL_STORM_HZ` holds a whole number n from 1 to 100000, every
// `runProgram` signals its mutator thread with `eco::platform::kSampleSignal` n times a second, from
// the moment the thread has its heap until the run's cleanup is done, or until the process exits. It
// reserves the signal and installs a handler that only counts, with the flags the tiering sampler
// uses. A run that finds another handler installed for the signal is not stormed.
//
// With `ECO_TEST_SIGNAL_STORM_REPORT=<dir>` each run appends one line to `<dir>/storm.txt` when it
// ends: `<pid> sent=<s> handled=<h> argv=<the process's command line>`, or
// `<pid> skipped argv=<...>` for a run that was not stormed. A run that ends normally has
// handled = sent >= 1; a program that calls exit writes its line while the storm still runs, so its
// two counts are those of that moment. Nothing is written to stdout or stderr.

/// Returns how many storm signals the current run's mutator has handled so far, or 0 without a storm.
uint64_t testSignalStormHandled();
#endif

/// Stack size, in bytes (64 MiB), of the thread `runProgram` makes when `ProgramHooks::newThread` is set.
///
/// Compiled Elm code recurses deeply; the Elm compiler compiling itself can exhaust a typical 8 MiB default stack,
/// and musl's default thread stack is only 128 KiB.
inline constexpr size_t kProgramStackSize = 64ULL * 1024 * 1024;

/**
 * What a host passes to `runProgram`: the steps that differ between hosts.
 *
 * Plain function pointers plus one `context`, so that captureless lambdas convert and the header needs no
 * standard-library header. A later field is appended at the end with a default that keeps every host unchanged.
 */
struct ProgramHooks {
    /// Passed to every hook that takes one; not otherwise used.
    void *context = nullptr;

    /// Required. Registers the kernels' GC root scanners. Hosts that link the Eco kernel pass
    /// `&Eco_Kernel_register_all_gc_roots`.
    void (*registerKernelGcRoots)() = nullptr;

    /// Required. On return, `Elm::globalStackMap()` must hold the stack maps of every piece of compiled Elm code
    /// that can run at that moment. Code linked later (a lazy JIT unit) must have its section added before any
    /// code can reach it, which is the host's business, not `runProgram`'s. The hook either installs the maps now
    /// (`parse`, `parseInPlace`, or `StackMap::addSection`), or, when the host added them before calling
    /// `runProgram`, only checks that the engine is ready and returns true. It must not remove or replace sections
    /// the host added. Returns false if the program cannot run safely; `runProgram` then stops with
    /// `StackMapFailed`. It runs on the mutator thread, the one that then runs `initGlobals` and `main`, so
    /// per-thread work a JIT host must do before running code other threads wrote belongs here.
    bool (*installStackMap)(void *context) = nullptr;

    /// Optional. The program's `__eco_init_globals`, or null when it has none.
    void (*initGlobals)() = nullptr;

    /// Required. Registers the effect managers. Hosts pass `&eco_register_all_effect_managers`.
    void (*registerEffectManagers)() = nullptr;

    /// Optional. Runs last before `main`, after the exit code was reset to 0. Returning false stops the run with
    /// `BeforeMainFailed`; neither `callMain` nor `afterMain` runs.
    bool (*beforeMain)(void *context) = nullptr;

    /// Required. Calls the program's `main` and stores its 64-bit result in `*mainValue`. Returns false if `main`
    /// could not be called (the host keeps its own error text in `context`).
    bool (*callMain)(void *context, int64_t *mainValue) = nullptr;

    /// Optional. Runs after `callMain` returns, whether it returned true or false.
    void (*afterMain)(void *context) = nullptr;

    /// true: run on a new thread of `kProgramStackSize` bytes (on the calling thread if the thread cannot be
    /// created). false: run on the calling thread.
    bool newThread = true;

    /// Run one major collection after `main` when `ECO_GC_EXIT_MAJOR` starts with '1'.
    bool honourExitMajorGc = true;
};

/**
 * How a `runProgram` call ended.
 */
enum class ProgramStatus {
    Ran,               ///< `main` was called and returned.
    BadHooks,          ///< A required hook was null; nothing was done, no heap was touched.
    StackMapFailed,    ///< `installStackMap` returned false; `main` was not called.
    BeforeMainFailed,  ///< `beforeMain` returned false; `main` was not called.
    MainFailed,        ///< `callMain` returned false.
};

/**
 * The outcome of one `runProgram` call.
 */
struct ProgramResult {
    ProgramStatus status = ProgramStatus::BadHooks;
    int exitCode = 0;          ///< `eco_get_exit_code()` after cleanup when `status == Ran`; else 0.
    int64_t mainValue = 0;     ///< What `callMain` stored when `status == Ran`; else 0.
    bool onNewThread = false;  ///< Whether the run used a thread of its own.
};

/// Makes stdout and stderr unbuffered, ignores SIGPIPE (POSIX), and records the calling thread with
/// `eco_set_process_main_thread` (POSIX). Call it first in `main`, on the main thread, before any output. Installs
/// no handler that prints anything. Later calls do nothing.
void initProgramProcess();

/// Installs the GC-statistics exit handlers: an `atexit` handler, signal handlers for SIGABRT, SIGSEGV, SIGFPE,
/// SIGILL, SIGINT and SIGTERM (plus SIGBUS and SIGQUIT on POSIX) and, on Windows, a console control handler. Does
/// nothing without `ENABLE_GC_STATS`. A host calls it once its own work that may fail is done, just before
/// `runProgram`. Later calls do nothing.
///
/// On POSIX each signal gets one `sigaction` with `sa_handler` set (no `SA_SIGINFO`), an empty mask and
/// `sa_flags = SA_NODEFER` alone. The previous action is replaced, not saved or chained. A host that wants its own
/// handler as well installs it after this call and chains to the action it replaces.
void installExitStatistics();

/// Runs the program: allocator, thread heap, kernel roots, stack maps, globals, effect managers, exit code 0,
/// `beforeMain`, `main`, `afterMain`, the exit-time major collection, thread cleanup and the exit code, on the
/// thread `newThread` selects. Returns when `main` has returned (a program that calls `exit` does not return
/// here). Must not overlap another run in this process. An exception from `Elm::Allocator::initialize`
/// propagates (on a new thread that is `std::terminate`, as for a native executable).
ProgramResult runProgram(const ProgramHooks &hooks);

} // namespace eco
