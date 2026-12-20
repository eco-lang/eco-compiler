//===- JitCrashReport.h - eco-run's crash report --------------------------===//
//
// A native executable that crashes leaves a core file a debugger can
// symbolise; JIT code leaves nothing that names its functions. So eco-run
// prints a report on stderr when a fatal signal arrives: the first line says
// whose crash it is, then a frame-pointer backtrace whose JIT frames carry
// their function names. The process then ends by that same signal, as the
// native executable would (master ruling M24, SYS_011 EcoRunCrashReport;
// plans/eco-run-jit-15-tooling-and-release.md, D6). On by default; off with
// ECO_RUN_CRASH_REPORT=0.
//
// No LLVM header (library EcoRunCrashReport).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CRASH_REPORT_H
#define ECO_JIT_CRASH_REPORT_H

namespace eco::run {

// Stage 1: saves the current actions of the crash signals and installs the
// reporter for them; registers the calling (main) thread's stack and an
// alternate signal stack for it; builds the runtime symbol index. Call once,
// on the main thread, right after the command line was parsed.
// `programName` is copied. No-op on Windows.
void installCrashReporter(const char *programName);

// Stage 2: call right after eco::installExitStatistics() (just before
// eco::runProgram). For each signal whose current action is not the reporter
// itself (installExitStatistics replaced it with the GC-statistics handler),
// saves that action as the previous one and installs the reporter again,
// chaining to it. Where the reporter is still installed (a build without
// ENABLE_GC_STATS: installExitStatistics installed nothing), the stage-1
// previous action is kept, so the reporter never chains to itself.
void rearmCrashReporter();

// From now on a crash is the guest's (wording only: every crash ends by its
// signal).
void markGuestStarted();

// The kind of a registered thread; it chooses the report's first line.
enum class CrashThreadKind { Program, Compile };

// On the calling thread: registers its stack (and, on Linux, its kernel
// thread id, by which the handler finds the slot) in a free slot and gives it
// an alternate signal stack. Called on the program thread (eco-run's
// installStackMap hook, kind Program, before __eco_init_globals runs) and on
// each of the lazy engine's compile threads (CompileThreadHooks::threadStarted,
// kind Compile). Without a free slot the thread stays unregistered (frame 0
// only). forgetCrashReporterThread (afterMain hook,
// CompileThreadHooks::threadEnding) undoes both, on the same thread.
void prepareCrashReporterThread(CrashThreadKind kind = CrashThreadKind::Program);
void forgetCrashReporterThread();

// What a compile thread is lowering, for the report's wording.
enum class CrashLoweringKind : unsigned char {
    Demand,        // a first call, a start-up or pinned unit, or eager mode: no mark
    Speculative,   // 06: ahead of the unit's first call      -> " (speculative)"
    TierUp,        // tiering: again at the tier-up level     -> " (tier-up)"
};

// On a registered compile thread: the function whose unit it starts lowering
// (a name that lives for the whole run, from 05's program index), or null when
// the unit is done. `kind` says why the unit is being lowered: ahead of its
// first call (06) or again for tiering (plans/eco-run-tiering.md); the report
// marks both.
void noteCrashReporterLowering(const char *functionName,
                               CrashLoweringKind kind = CrashLoweringKind::Demand);

// On a registered compile thread that sub-plan 06 is about to park for ever
// after an LLVM fatal error in a speculative or tier-up job (06 calls it, through the
// `beforePark` argument eco-run passes to absorbSpeculativeFatal, once the
// thread is certain to park): copies at most 159 bytes of `reason` into the
// slot and marks it parked. Never undone (a parked thread never runs
// threadEnding). Not async-signal-safe; never called from the crash handler.
void noteCrashReporterParked(const char *reason);

} // namespace eco::run

#endif // ECO_JIT_CRASH_REPORT_H
