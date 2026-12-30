//===- JitCrashReport.h - eco-run's crash report --------------------------===//
//
// Prints a report on standard error when a fatal signal arrives, so that a crash
// in JIT code can be traced to a function.
//
// The core file of a native executable can be read with the executable's
// symbols. Code that a JIT compiled is in no executable, so a debugger normally
// cannot name its functions from a core file. The process therefore names them
// itself, from the code map of `JitCodeMap.h`, before it dies.
//
// The first line of the report says whose crash it is. `eco-run` is blamed for a
// crash on a thread registered as a compile thread, and for one before the
// program started. Any other crash is the program's, and so is a stack overflow
// on the program thread at any time. The report can mistake a thread that is not
// registered for one that is, and then its first line can blame the wrong side.
//
// A backtrace follows, then a line for each registered compile thread that
// `noteCrashReporterParked` recorded as parked after an LLVM fatal error. The
// signal then goes to the action that was installed before the reporter's; the
// default one ends the process by that signal, as it would end a native
// executable.
//
// The backtrace follows frame pointers and reads only the stack of the thread
// the report takes to have crashed, so it needs to know where that stack is. A
// thread makes it known by registering. For a thread it finds no registration
// for, the report shows only the place where it stopped. Code compiled without
// frame pointers can be missing from the backtrace or end it early. An address
// outside JIT code is shown with the nearest runtime symbol at or before it, if
// one is close enough; that may not be the function it is in.
//
// Registering also gives the thread an alternate signal stack, a separate piece of
// memory for the handler to run on, without which a stack overflow could not be
// reported.
//
// A host installs the reporter with `installCrashReporter`; `eco-run` does so
// unless `ECO_RUN_CRASH_REPORT` is `0`. Until then the other functions, apart
// from `markGuestStarted`, do nothing. On Windows none of them does anything.
//
// This header and its source file include no LLVM header.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CRASH_REPORT_H
#define ECO_JIT_CRASH_REPORT_H

namespace eco::run {

/// Installs the reporter for the crash signals, which are SIGSEGV, SIGBUS,
/// SIGILL, SIGFPE and SIGABRT, and on 64-bit Arm also SIGTRAP, and registers
/// the calling thread with an alternate signal stack. Calls after the first do
/// nothing.
///
/// Call it on the main thread, before starting a thread that is to register. The
/// report calls the program `programName`, which is copied and cut to 255 bytes; if
/// it is null the name is "program". The function allocates memory that is never
/// freed.
void installCrashReporter(const char *programName);

/// Installs the reporter again for each crash signal whose action has been
/// replaced since. After a report, such a signal goes to the action found now.
///
/// Call it after code that sets signal actions of its own, such as
/// `eco::installExitStatistics` in a build with GC statistics. A signal that
/// still has the reporter keeps its earlier previous action, so the reporter never
/// passes a signal to itself. Calls must not overlap.
void rearmCrashReporter();

/// Records that the program has started, so that later crashes are reported as the
/// program's, except those that the report puts down to a compile thread. It
/// changes only the wording of the report.
void markGuestStarted();

/// What a registered thread does, which the first line of a report depends on.
///
/// `Program` is the thread that runs the Elm program; at most one thread may be
/// registered as this at a time. `Compile` is a thread that compiles, or does other
/// background work for the JIT engine.
enum class CrashThreadKind { Program, Compile };

/// Registers the calling thread as one of kind `kind`, and gives it an alternate
/// signal stack. Does nothing if this function has already registered it.
///
/// Call it before the thread runs code that may crash. Several threads may call it
/// at once. At most 62 threads can be registered as `Compile` at a time; one more
/// is left unregistered, with no error, and gets no alternate stack here. A
/// failure to get the alternate stack or to find the thread's stack is not
/// reported either.
void prepareCrashReporterThread(CrashThreadKind kind = CrashThreadKind::Program);

/// Undoes `prepareCrashReporterThread`, which must have been called on this same
/// thread; otherwise it does nothing. Call it before the thread ends.
///
/// If registering gave the thread an alternate signal stack, the thread is left
/// with none, even if it had one before.
void forgetCrashReporterThread();

/// Why a compile thread is working on a unit, which is what the JIT compiles in
/// one piece. The report adds a mark to the unit's name for some of the reasons.
enum class CrashLoweringKind : unsigned char {
    Demand,        ///< Any reason but the two below. Has no mark.
    Speculative,   ///< Work begun ahead of the unit's first call. Marked "speculative".
    TierUp,        ///< Tiering, which compiles hot code again at a higher level. Marked "tier-up".
};

/// Records `functionName` as the name of what the calling thread is working on,
/// for the reason `kind`, or, if `functionName` is null, that the work is done.
/// A report of a crash on this thread shows the first 200 bytes of the name,
/// which need not be a function's.
///
/// The name is kept, not copied. It must stay valid until the next call on this
/// thread or until `forgetCrashReporterThread`, and for ever if the thread is
/// parked meanwhile. Does nothing on a thread not registered as `Compile`.
void noteCrashReporterLowering(const char *functionName,
                               CrashLoweringKind kind = CrashLoweringKind::Demand);

/// Records that the calling thread is about to be parked, that is, stopped for
/// ever, because of the LLVM fatal error `reason`. If the process crashes later, the
/// report lists the thread, with the reason and the name last given to
/// `noteCrashReporterLowering`, if there is one.
///
/// Call it only when the thread is certain to be parked: nothing removes the
/// record, not even `forgetCrashReporterThread`. `reason` is copied and cut to
/// 159 bytes. The function takes no lock, but must not be called in a signal
/// handler. Does nothing if `reason` is null or on a thread not registered as
/// `Compile`.
void noteCrashReporterParked(const char *reason);

} // namespace eco::run

#endif // ECO_JIT_CRASH_REPORT_H
