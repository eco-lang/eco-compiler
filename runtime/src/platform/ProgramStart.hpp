// An Elm program needs the garbage collector, the kernels and the scheduler to be set up in a certain order before its
// `main` runs, and taken down afterwards. This component is that sequence, so that the ways of running a program, such
// as an executable, a program embedded in another application or a JIT, all start it alike.
//
// The code that wants a program run is called the host here. It calls `runProgram`, and passes the steps that differ
// between hosts as function pointers in a `ProgramHooks`. The thread that runs the sequence is the program's mutator,
// the one thread that runs Elm code and uses the Elm heap. It is a new thread or the calling one, as the host chooses.
//
// The order rests on what a collection needs. The collector finds the heap pointers held in the stack frames of
// compiled code through stack maps, tables that the compiler writes. A C++ kernel can register a scanner, through which
// the collector finds the heap pointers that the kernel keeps in its own data structures. A collection that ran without
// a map or scanner it needed could miss a live object. So the stack maps of compiled code are in place before that code
// runs. Some kernels' scanners are registered before then too, by a hook, and other kernels register their own later.
//
// The kernels are reached only through the hooks. This component names no kernel symbol, so that the runtime library
// does not depend on the kernel libraries.
//
// Setting up the process is separate from running a program, and a run does not do it. A host that owns its process can
// call `initProgramProcess` first in its `main`, for stdio and SIGPIPE, and `installExitStatistics` just before
// `runProgram`, for the collector's statistics.

#pragma once

#include "TestHooks.hpp"

#include <cstddef>
#include <cstdint>

/// Whether this build has the signal storm, a test hook described below: 1 if it does, 0 if not.
#if ECO_TEST_HOOKS && defined(__linux__)
#define ECO_SIGNAL_STORM_HOOK 1
#else
#define ECO_SIGNAL_STORM_HOOK 0
#endif

namespace eco {

#if ECO_SIGNAL_STORM_HOOK
// The signal storm is a test hook that sends a stream of signals to the thread that runs the program. It is for finding
// blocking calls on that thread that do not survive being interrupted.
//
// It is asked for with the environment variable `ECO_TEST_SIGNAL_STORM_HZ`, a whole number n from 1 to 100000. Any
// other value is ignored. Each run then sends `eco::platform::kSampleSignal` to its mutator thread up to n times a
// second, from the moment the thread has its heap until the run's cleanup is done, or until the process exits. The
// first signal is sent at once.
//
// The storm reserves the signal and installs a handler that only counts, with `eco::platform::kSampleSignalFlags`. Both
// stay in place after the run. A run is left alone if the signal has another handler, or if the storm cannot be set up.
//
// With `ECO_TEST_SIGNAL_STORM_REPORT=<dir>` as well, each run for which a storm was asked appends one line to
// `<dir>/storm.txt`. For a run that was left alone, that is written at its start, and is
// `<pid> skipped argv=<the process's command line>`. For any other it is written as the run ends, and is
// `<pid> sent=<s> handled=<h> argv=<...>`. After a normal end the two counts are normally equal and
// at least 1. They can differ, for example, if the program blocked the signal, or if `eco::platform::replaceProcess`
// failed, because it ignores the signal while it tries to start the other program. A program that calls `exit` has its
// line written while the storm still runs, so its counts are those of that moment and may differ. A process that ends
// during a storm without calling its `atexit` handlers leaves no line, and neither does a failure to write one. The
// storm writes nothing to stdout or stderr.

/// Returns how many signals have been handled since the last storm began, or 0 if there has been none. The count is
/// kept after the run ends.
uint64_t testSignalStormHandled();
#endif

/// The stack size, in bytes, of the thread `runProgram` makes when `ProgramHooks::newThread` is set. A host that makes
/// the program's thread itself should give it the same.
///
/// Compiled Elm code can recurse deeply, and usual default stacks are too small for some programs: 8 MiB for a main
/// thread, and as little as 128 KiB for other threads under musl. The Elm compiler compiling itself can exhaust 8 MiB.
inline constexpr size_t kProgramStackSize = 64ULL * 1024 * 1024;

/// The steps of a program run that differ between hosts, for `runProgram`.
///
/// A required hook that is null makes `runProgram` return `ProgramStatus::BadHooks`. An optional one that is null is
/// skipped. Every hook is called on the mutator thread, in the order `runProgram` gives, and at most once.
///
/// The hooks are plain function pointers with one `context`, so that a lambda without captures converts to one and this
/// header needs few others. A new field goes at the end, with a default that leaves existing hosts unchanged.
struct ProgramHooks {
    /// Passed to every hook that takes one, and not otherwise used. It may be null. What it points to must last until
    /// `runProgram` returns.
    void *context = nullptr;

    /// Required. Registers kernels' GC roots for the calling thread's heap, before any compiled code runs. For the Eco
    /// kernel that is `Eco_Kernel_register_all_gc_roots`. The hook need not cover a kernel that registers its own roots
    /// when it is first used.
    void (*registerKernelGcRoots)() = nullptr;

    /// Required. Makes sure that `Elm::globalStackMap()` holds the stack maps of all compiled Elm code that can run
    /// when it returns, and returns whether the program can safely run. After false the run ends with
    /// `StackMapFailed`.
    ///
    /// It may install the maps now, with `StackMap::parse`, `StackMap::parseInPlace` or `StackMap::addSection`. If the
    /// host added sections before it called `runProgram`, the hook need only check that the host is ready. It must then
    /// not remove or replace them, as the two parse functions would. Code linked later, as by a lazy JIT, needs its
    /// section added before any code can reach it, and that is up to the host.
    ///
    /// It is called on the thread that then runs `initGlobals` and `callMain`, so it is also the place for anything
    /// that thread must do before it runs code that other threads wrote.
    bool (*installStackMap)(void *context) = nullptr;

    /// Optional. The program's `__eco_init_globals`, the generated function that registers its module-level globals
    /// as GC roots and its types with the runtime. Not every program has one.
    void (*initGlobals)() = nullptr;

    /// Required. Registers the effect managers, which carry out the commands and subscriptions of a program. For those
    /// of the Elm kernel that is `eco_register_all_effect_managers`.
    void (*registerEffectManagers)() = nullptr;

    /// Optional. Runs last before `callMain`, after the exit code was reset to 0. If it returns false the run ends with
    /// `BeforeMainFailed`, and neither `callMain` nor `afterMain` is called.
    bool (*beforeMain)(void *context) = nullptr;

    /// Required. Calls the program's `main`, stores its 64-bit result in `*mainValue`, which is never null and holds 0
    /// beforehand, and returns true. Returns false if `main` could not be called. Why it could not is for the host to
    /// keep, for example in `context`.
    bool (*callMain)(void *context, int64_t *mainValue) = nullptr;

    /// Optional. Runs after `callMain` returns, whether it returned true or false, while the thread still has its
    /// heap. It is not called on any other way out: an earlier hook that returned false, a `main` that ends the
    /// process, or an exception.
    void (*afterMain)(void *context) = nullptr;

    /// Whether the program runs on a new thread, with a stack of `kProgramStackSize` bytes. If that thread cannot be
    /// created, or if this is false, it runs on the calling thread, with whatever stack that has.
    bool newThread = true;

    /// Whether a run whose `callMain` returned true ends with a major collection when the environment variable
    /// `ECO_GC_EXIT_MAJOR` starts with `1`. It has no effect on a program that calls `exit`. If the host called
    /// `installExitStatistics`, what happens then is described there.
    bool honourExitMajorGc = true;
};

/// How a `runProgram` call ended.
enum class ProgramStatus {
    Ran,               ///< `callMain` returned true.
    BadHooks,          ///< A required hook was null. Nothing was called and no heap was touched.
    StackMapFailed,    ///< `installStackMap` returned false. No later hook was called.
    BeforeMainFailed,  ///< `beforeMain` returned false. No later hook was called.
    MainFailed,        ///< `callMain` returned false. `afterMain` was still called.
};

/// The outcome of one `runProgram` call.
///
/// `exitCode` and `mainValue` are 0 unless `status` is `Ran`. The program's heap is gone by the time a host reads
/// this, so if `mainValue` is a reference to a heap object it must not be followed.
struct ProgramResult {
    ProgramStatus status = ProgramStatus::BadHooks;
    int exitCode = 0;       ///< The code last recorded with `eco_set_exit_code` in the run, or 0 if none was.
    int64_t mainValue = 0;  ///< What `callMain` stored, which is the value of `main` and not an exit status.
    bool onNewThread = false;
};

/// Makes stdout and stderr unbuffered and, except on Windows, sets SIGPIPE to be ignored and records the calling thread
/// with `eco_set_process_main_thread`.
///
/// Call it on the main thread, first in `main`: a stream must not have been used before its buffering is changed, and
/// no other thread may be reading the recorded thread. With SIGPIPE ignored, a write to a pipe that nobody reads
/// fails with `EPIPE` instead of ending the process. No signal handler is installed. Only the first call in a process
/// has an effect.
void initProgramProcess();

/// Arranges for the GC statistics to be printed to stdout, once, when the process ends, after a line on stderr that
/// says why it is ending. Does nothing in a build without `ENABLE_GC_STATS`.
///
/// They are printed at an exit that runs `atexit` handlers, and when one of these signals reaches the handler installed
/// here: SIGABRT, SIGSEGV, SIGFPE, SIGILL, SIGINT and SIGTERM, with SIGBUS and SIGQUIT too except on Windows. After
/// printing, the signal's default action is taken. On Windows the console control events, such as Ctrl+C, print them as
/// well. Printing from a signal handler is not async-signal-safe, so a process that is ending on a signal can deadlock
/// there or crash again. Except on Windows, the handler runs on the stack of the interrupted thread, so a stack
/// overflow can end the process without printing them.
///
/// If `exit` is called on a thread that has a heap, as when a program ends itself, and `ECO_GC_EXIT_MAJOR` starts with
/// `1`, a major collection is made first, whatever `ProgramHooks::honourExitMajorGc` says.
///
/// Call it just before `runProgram`, after the host's own work that may fail, so that a host that gives up earlier
/// prints no statistics. Only the first call in a process has an effect.
///
/// The handlers replace the previous signal actions, which are neither saved nor called. A host that wants a handler of
/// its own as well must install it after this call and chain to the action it replaces. Except on Windows, that action
/// has a one-argument `sa_handler`, an empty mask, and `SA_NODEFER` as its only flag.
void installExitStatistics();

/// Runs an Elm program from start to end, and returns once its `main` has returned and its heap is destroyed.
///
/// The steps, all on the thread that `hooks.newThread` selects, are:
/// 1. Initialize the allocator, if it is not yet, and give the thread a heap.
/// 2. `registerKernelGcRoots`, `installStackMap`, `initGlobals` and `registerEffectManagers`.
/// 3. Reset the process's exit code to 0.
/// 4. `beforeMain`, `callMain` and `afterMain`.
/// 5. Make the major collection that `honourExitMajorGc` allows.
/// 6. Destroy the thread's heap, and then read the exit code.
///
/// A hook that returns false ends the run early, as `ProgramStatus` describes. The heap is destroyed then too. A
/// program that calls `exit` never comes back here.
///
/// The calling thread is blocked for the whole run. Two runs in a process must not overlap. If the calling thread is
/// the one used and already has a heap, the run uses that heap and destroys it. If a thread other than the one used has
/// a heap, the process may be aborted, as `Allocator::initThread` describes.
///
/// An exception from the allocator or a hook is not caught. It leaves the heap, if there is one, in place. On the
/// calling thread it propagates to the caller, and on a new thread it ends the process through `std::terminate`.
ProgramResult runProgram(const ProgramHooks &hooks);

} // namespace eco
