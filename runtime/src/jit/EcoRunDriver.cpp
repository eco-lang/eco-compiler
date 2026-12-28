//===- EcoRunDriver.cpp - The eco-run host ----------------------------------===//
//
// Most of what is unusual here follows from how the process ends.
//
// The engine's compile threads exist until the process ends, and they may use the
// engine, the program's module, the statistics and the object cache. The crash
// handler and the exit handler may run just as late. So once a program has been
// prepared, these things are never freed, and neither is the state kept in this file.
//
// Apart from a crash, a run normally ends in one of three ways, and each has its own
// path:
//
// - The guest returns from its `main`, or calls `exit`. `finishRun` then stops the
//   engine's work and prints the report. It runs once, either after
//   `eco::runProgram` has returned or from an exit handler.
// - The run ends because a unit cannot be lowered or linked once the program has been
//   loaded, or because of a fatal error in LLVM. This happens on whichever thread was
//   at work, while others go on. That thread reports the failure and ends the process
//   with `std::_Exit`, which runs no exit handler. One thread may do this, and any other
//   that fails is held for ever.
// - Another failure ends the run before the guest's `main`, such as a unit that cannot
//   be lowered while the program is loaded. It is reported and becomes the result of
//   `runTool`.
//
// The file is compiled a second time with `ECO_RUN_TIER_TESTING`, for a host that is
// used only in tests. That build also reads the variables of `EcoTierTesting.h`.
//
//===----------------------------------------------------------------------===//
#include "EcoRunDriver.h"

#include "EcoBackend.h"          // eco::ecoTargetIdentity
#include "EcoRunBuildId.h"       // eco::run::buildId
#include "EcoRunCache.h"         // eco::run::cache
#include "EcoUnitLoweringKey.h"  // eco::jit::appendObjectLoweringKey

#include "EcoJITLink.h"          // eco::jit::jitLinkerName
#include "EcoJitTls.h"           // eco::jit::decideHostTls
#include "EcoJITTypes.h"         // eco::jit::SpeculatePolicy, parseSpeculatePolicy
#include "EcoJitResolver.h"      // eco::jit::onCompileThread
#include "EcoLazyEngine.h"       // eco::jit::currentLoweringFunction, absorbSpeculativeFatal
#include "EcoNativeDriver.h"     // eco::initializeLLVMNativeTarget
#include "EcoObjectLowering.h"   // eco::LoweringError, eco::LoweringStage
#include "EcoProgramLoader.h"    // eco::jit::loadProgram, LoadOptions, LinkedProgram
#include "EcoSpeculation.h"      // eco::jit::kDefaultSpeculatePolicy
#include "EcoTiering.h"          // eco::jit::TierPolicy, resolveTierHotNs
#ifdef ECO_RUN_TIER_TESTING
#include "EcoTierTesting.h"      // the test host's switches and checks
#endif
#include "EcoUnitLowering.h"     // eco::unitCodegenOptions
#include "EcoUnitScheduler.h"    // eco::jit::LazyTotals, kDefaultJitThreadsCap
#include "JitCrashReport.h"      // eco::run::installCrashReporter, ...
#include "JitTooling.h"          // eco::run::ToolingOptions, makeCodeMapListener
#include "LoweringStats.h"
#include "allocator/Allocator.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/ProgramStart.hpp"
#include "platform/SignalReserve.hpp"   // eco_signal_reserve

#include "llvm/Config/llvm-config.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>

#ifndef ECO_RUN_VERSION
#error "ECO_RUN_VERSION must be defined by the build (runtime/src/jit/EcoRun.cmake)"
#endif

extern "C" {
/// Registers the effect managers of the kernels with the runtime. Defined in elm-kernel.
void eco_register_all_effect_managers();
/// Registers the locations in the kernels that hold Elm values, so that the garbage
/// collector finds them. Defined in eco-kernel.
void Eco_Kernel_register_all_gc_roots();
}

namespace eco::run {
namespace {
/// The clock of the lowering statistics, which every time in this file is taken on.
using Clock = LoweringStats::Clock;

/// The switches for profilers, debuggers and the crash report. `runTool` reads them from the
/// environment, before it prepares the program. Until then they have their defaults.
ToolingOptions gTooling;
/// The listener that keeps the map from code addresses to function names. The engine announces
/// each object to it as the object is linked. Null until `prepareProgram` makes it. It is never deleted, because the
/// crash handler may read the map until the process ends.
jit::JitObjectListener *gCodeMap = nullptr;
/// The status that `runTool` is about to return, or -1 until then.
std::atomic<int> gReturnedStatus{-1};

/// Returns `d` in milliseconds, without the fraction.
long long millis(Clock::duration d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}

/// What the program hooks, the exit handler and the failure paths share. There is one for the
/// process, which `host` returns. It is never freed, because a compile thread or an exit handler
/// may use it while the process exits.
///
/// The atomic members may be used by any thread. The others are set before `eco::runProgram` is
/// called, except `atMain`, `error` and `tierRan`.
struct HostState {
    /// The program being run, or null until `runPreparedProgram` is called. Not owned.
    PreparedProgram *program = nullptr;
    LoweringStats *stats = nullptr;          ///< Null if no report was asked for. Not owned.
    std::string readyFile;                   ///< As `Options::readyFile`.
    bool verbose = false;
    /// Whether the ready file holds "ready". False again once `markReadyFileFailed` has begun.
    std::atomic<bool> readyWritten{false};
    std::atomic<bool> mainEntered{false};    ///< Whether the guest's `main` was called.
    std::atomic<bool> finished{false};       ///< Whether `finishRun` has begun its work.
    std::atomic<bool> failing{false};        ///< Whether a thread has claimed the reporting of a failure.
    bool tierRan = false;                    ///< Whether tiering was on as `main` started. Set by `finishRun`.
    // Only a test host sets these three.
    bool skipFinish = false;                 ///< Leave the engine running at exit, and print no report.
    bool cacheSettle = false;                ///< Wait at exit until the cache has stored what is waiting.
    bool runProfFlush = false;               ///< Write a last snapshot of the run profile at exit.
    bool runProfileGiven = false;            ///< Whether `ECO_RUN_KEEP_PROFILE` is set.
    jit::LazyTotals atMain{};                ///< The engine's totals just before the guest's `main`.
    std::string error;                       ///< Why a program hook failed, or empty.
};

/// Returns the process's one `HostState`. The reference is always valid.
HostState &host() {
    static HostState *state = new HostState;
    return *state;
}

/// Returns `text` as one line. Line ends at its end are dropped, and other newlines become "; ".
std::string oneLine(llvm::StringRef text) {
    std::string out;
    for (char c : text.rtrim("\r\n")) {
        if (c == '\n')
            out += "; ";
        else if (c != '\r')
            out += c;
    }
    return out;
}

/// Replaces the content of the ready file by "failed" if `beforeMain` has written "ready" to it.
/// Otherwise, and in later calls, does nothing.
///
/// Whoever reads the file can then tell that the run failed, although the guest had started. If the
/// file cannot be rewritten, it is deleted.
void markReadyFileFailed() {
    HostState &h = host();
    if (!h.readyWritten.exchange(false))
        return;
    bool ok = false;
    if (std::FILE *f = std::fopen(h.readyFile.c_str(), "wb")) {
        ok = std::fputs("failed\n", f) >= 0;
        ok = (std::fclose(f) == 0) && ok;
    }
    if (!ok)
        std::remove(h.readyFile.c_str());
}

/// Ends the process with `kHostFailureStatus`, without running exit handlers or destructors.
///
/// The output streams of C++ and C are flushed first, because `std::_Exit` does not do it and the
/// guest's output must not be lost.
[[noreturn]] void exitHostFailure() {
    std::cout.flush();
    std::fflush(nullptr);
    std::_Exit(kHostFailureStatus);
}

/// Makes the calling thread the one that reports a failure. The caller must then end the process.
///
/// If another thread has been first, the call never returns, and that thread ends the process. If this
/// thread is already reporting, so that it has failed again while doing so, the process ends at once.
void claimReporter() {
    thread_local bool reporting = false;
    if (reporting)
        exitHostFailure();
    if (host().failing.exchange(true))
        for (;;)
            std::this_thread::sleep_for(std::chrono::hours(1));
    reporting = true;
}

/// Reports that the unit of `function` cannot be lowered or linked, for the reason `error`, and ends
/// the process with `kHostFailureStatus`.
///
/// `function` is normally the function whose first call asked for the unit. This is for failures
/// that end the run. A failed attempt to lower a unit ahead of its first call, or to lower it again,
/// normally does not.
[[noreturn]] void failUnit(llvm::StringRef function, llvm::StringRef error) {
    claimReporter();
    markReadyFileFailed();
    // One string, so that it is written in one piece: `errs` has no buffer.
    llvm::errs() << ("eco-run: cannot lower or link " + function.str() + ": " + oneLine(error) +
                     "\n");
    exitHostFailure();
}

/// Handles a fatal error or a failed allocation that LLVM reports, for the reason `reason`. It is
/// installed for the rest of the process, and may be called on any thread. It never returns.
///
/// A thread that was lowering a unit ahead of its first call, or lowering one again, is normally parked,
/// that is, stopped for ever, and the run goes on. The same holds for the background threads that load the
/// program's module from the object cache and that write the program's items for it. Otherwise the error is
/// reported and the process ends with `kHostFailureStatus`. The exception is a write error on an LLVM output
/// stream after the guest has finished, which is only a warning and leaves the exit status alone.
void fatalLlvmError(void *, const char *reason, bool) {
    // An LLVM file stream that has met a write error, such as a full disk, reports it when it is
    // destroyed. The stream of the jitdump file is taken to be destroyed only during the exit. The
    // warning is written with stdio, because `llvm::errs()` may be destroyed by now.
    if (host().finished.load() && llvm::StringRef(reason).starts_with("IO failure on output stream")) {
        const std::string line = std::string("eco-run: warning: ") +
                                 (gTooling.jitdump ? "ECO_RUN_JITDUMP: " : "") + oneLine(reason) +
                                 (gTooling.jitdump ? " (the jitdump file is incomplete)\n" : "\n");
        std::fputs(line.c_str(), stderr);
        const int returned = gReturnedStatus.load();
        std::fflush(nullptr);
        std::_Exit(returned >= 0 ? returned : eco_get_exit_code());
    }
    // Does not return if the thread is parked.
    parkSpeculativeFatal(gTooling, reason);
    const llvm::StringRef function = jit::currentLoweringFunction();
    if (!function.empty())
        failUnit(function, std::string("LLVM error: ") + reason);
    claimReporter();
    markReadyFileFailed();
    llvm::errs() << ("eco-run: LLVM error: " + oneLine(reason) + "\n");
    exitHostFailure();
}

/// Parses `s`, which must be a decimal number of at most `max` and nothing else, into `out`. For any
/// other text, returns false and leaves `out` alone.
bool parseUnsigned(std::string_view s, unsigned max, unsigned &out) {
    if (s.empty())
        return false;
    unsigned v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size() || v > max)
        return false;
    out = v;
    return true;
}

// The hooks that `eco::runProgram` calls. They run on the guest's thread.

/// Checks that the engine is ready to run code, and prepares the calling thread for the crash
/// report. Returns false, with the reason in `HostState::error`, if the stack maps are not valid.
///
/// A stack map tells the garbage collector where compiled code keeps Elm values. There is nothing to
/// install, because the engine adds the maps of each unit before the unit's code can run. The check
/// also makes sure that this thread sees the code that compile threads have written.
bool installStackMap(void *) {
    // Here and not in `beforeMain`, because the guest's first code, which sets up its globals, runs
    // before that. A crash in it should be reported in full too.
    if (gTooling.crashReport)
        prepareCrashReporterThread(CrashThreadKind::Program);
    HostState &h = host();
    if (h.program->linked->stackMapsComplete())
        return true;
    h.error = "invalid stack map";
    return false;
}

/// Does what is left to do just before the guest's `main`: notes the time and the engine's totals,
/// writes the ready file, and tells the engine that `main` starts, which starts speculation and
/// tiering. Returns false, with the reason in `HostState::error`, if the ready file cannot be written.
bool beforeMain(void *) {
    HostState &h = host();
    PreparedProgram &p = *h.program;
    const Clock::time_point now = Clock::now();
    h.atMain = p.linked->lazyTotals();
    if (h.stats) {
        const Clock::duration start = now - p.preparedAt - h.atMain.pauseTotal;
        h.stats->record("Runtime start", std::max(start, Clock::duration::zero()));
        h.stats->record("eco-run: process start to guest main",
                        now - LoweringStats::processEpoch());
    }
    if (h.verbose)
        llvm::errs() << "eco-run: guest main after " << millis(now - LoweringStats::processEpoch())
                     << " ms\n";
    if (!h.readyFile.empty()) {
        std::FILE *f = std::fopen(h.readyFile.c_str(), "wb");
        int err = f ? 0 : errno;
        if (f && std::fputs("ready\n", f) < 0 && !err)
            err = errno ? errno : EIO;
        if (f && std::fclose(f) != 0 && !err)
            err = errno ? errno : EIO;
        if (!f || err) {
            h.error = "cannot write " + h.readyFile + ": " + std::strerror(err ? err : EIO);
            return false;
        }
        h.readyWritten.store(true);
    }
    // Last, so that the engine counts everything until here as work done before `main`, and on this thread,
    // because a detector that samples measures the thread that makes this call.
    p.linked->engine->markMainStarted();
    // Tiering was on when the program was loaded, but the engine could not start looking for hot units.
    // The run goes on without it.
    if (h.verbose && p.linked->tier == jit::TierPolicy::On &&
        p.linked->engine->tierPolicy() != jit::TierPolicy::On) {
        llvm::errs() << "eco-run: tier: off (" << jit::tierOffName(p.linked->engine->tierOff())
                     << ")\n";
        if (!p.linked->engine->tierOffDetail().empty())
            llvm::errs() << "eco-run: tier: " << p.linked->engine->hotSource()->name()
                         << " source: " << p.linked->engine->tierOffDetail() << "\n";
    }
    return true;
}

/// Calls the guest's `main` and stores its result in `*mainValue`. Always returns true.
bool callMain(void *, int64_t *mainValue) {
    HostState &h = host();
    h.mainEntered.store(true);
    *mainValue = h.program->entry();
    return true;
}

/// Ends the crash report's use of the calling thread, once the guest's `main` has returned.
void afterMain(void *) {
    if (gTooling.crashReport)
        forgetCrashReporterThread();
}

/// Returns the hooks through which the crash report learns of the engine's background threads and of
/// what each is working on.
jit::CompileThreadHooks crashReporterHooks() {
    jit::CompileThreadHooks hooks;
    hooks.threadStarted = [] { prepareCrashReporterThread(CrashThreadKind::Compile); };
    hooks.threadEnding = [] { forgetCrashReporterThread(); };
    // The engine has set the reason by now. It is handed over because the engine keeps it in a
    // thread-local variable, which the crash handler does not read.
    hooks.unitBegins = [](const char *rootFunction) {
        noteCrashReporterLowering(rootFunction, crashLoweringKindFor(jit::currentLoweringReason()));
    };
    hooks.unitEnds = [] { noteCrashReporterLowering(nullptr); };
    return hooks;
}

/// Prints a warning for each switch in `t` that was asked for and cannot be honoured: writing a jitdump
/// file and registering code with a debugger both need Linux and the linker JITLink.
void printLinkerWarnings(const ToolingOptions &t) {
#if defined(__linux__)
    const char *needs = "needs the JITLink linker; this eco-run links with RuntimeDyld";
#else
    const char *needs = "needs Linux and the JITLink linker";
#endif
    if (t.jitdump)
        llvm::errs() << "eco-run: warning: ECO_RUN_JITDUMP " << needs << "; ignored\n";
    if (t.debuggerExplicit)
        llvm::errs() << "eco-run: warning: ECO_RUN_DEBUGGER " << needs << "; ignored\n";
}

/// Stops the engine's work, and prints the lowering report and the closing progress lines, as far as
/// they were asked for. Only the first call does anything.
///
/// It runs after `eco::runProgram` has returned, or in the exit handler if the guest called `exit`. It
/// does not print the report if the guest's `main` was never called, and of the progress lines then only the
/// one about the code slab, the memory that holds the machine code. It waits for work in progress on the compile
/// threads, so it must not run on one of them. If it does, the process ends with
/// `kHostFailureStatus`.
///
/// It does not wait for the object cache's writer, so what is not stored when the process ends is lost. But it
/// does wait while the program's module is being written for the cache, or loaded from it. A test host can ask
/// for more waiting.
void finishRun() {
    HostState &h = host();
    if (jit::onCompileThread()) {
        llvm::errs() << "eco-run: internal error: the exit path ran on a compile thread\n";
        exitHostFailure();
    }
    if (!h.program || h.finished.exchange(true))
        return;
    jit::LinkedProgram &linked = *h.program->linked;
#ifdef ECO_RUN_TIER_TESTING
    // For the test that a tier job in progress at exit is noticed.
    if (h.skipFinish)
        return;
#endif
#ifdef ECO_RUN_TIER_TESTING
    // Lets a later run of the test find what this one stored. The snapshot is waited for at most 2 s, and
    // the cache's writer at most 10 minutes. The wait for the program store has no limit.
    if (h.runProfFlush && h.mainEntered.load() && h.program->cache) {
        linked.engine->runProfileFlush();
        (void)h.program->cache->flushProfileForTest(2000);
    }
    if (h.cacheSettle) {
        if (linked.programStore)
            linked.programStore->settle();
        if (h.program->cache)
            (void)h.program->cache->waitIdleForTest(600000);
    }
#endif
    linked.finishForExit();
    h.tierRan = linked.lazyTotals().tierPolicy != 0;
#ifdef ECO_RUN_TIER_TESTING
    // Whether tier-1 code really ran, if the test asked for it.
    if (h.mainEntered.load()) {
        bool exempt = false;
        const std::string failed = jit::tierTestCheck(&exempt);
        if (exempt)
            llvm::errs() << "eco-run: tier test: no eligible unit\n";
        if (!failed.empty()) {
            llvm::errs() << "eco-run: " << failed << "\n";
            exitHostFailure();
        }
    }
#endif
    if (h.verbose) {
        EcoJIT &j = linked.engine->jit();
        const auto [lo, hi] = j.codeSlabRange();
        llvm::errs() << "eco-run: JIT code slab: " << (hi - lo) - j.codeSlab().freeBytes() << " of "
                     << (hi - lo) << " bytes, " << j.stackMapSectionCount()
                     << " stack map sections\n";
    }
    // The number of jobs that were still waiting in the queue of the cache's writer. They are dropped.
    const uint64_t cachePending = cache::Cache::processExiting();
    if (!h.mainEntered.load())
        return;
    cache::Cache *unitCache = h.program->cache;
    const jit::LazyTotals t = linked.lazyTotals();
    const jit::LazyTotals &m = h.atMain;
    if (h.stats) {
        LoweringStats &s = *h.stats;
        const Clock::duration zero{};
        auto ns = [](uint64_t n) {
            return std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(n));
        };
        // Tools find these rows by their names. All but those of the run profile and the cache are in every
        // report, even if they are 0. A row's count need not be a number of events: some hold a number
        // of threads or a policy.
        s.recordTotal("eco-run: process start to exit report",
                      Clock::now() - LoweringStats::processEpoch(), 1);
        s.recordTotal("eco-run: functions", zero, t.functions);
        s.recordTotal("eco-run: units", zero, t.units);
        s.recordTotal("eco-run: ops", zero, t.opsPlanned);
        s.recordTotal("eco-run: units lowered before main", m.unitTime, m.unitsLowered);
        s.recordTotal("eco-run: functions lowered before main", zero, m.functionsLowered);
        s.recordTotal("eco-run: ops lowered before main", zero, t.opsLoweredBeforeMain);
        s.recordTotal("eco-run: units lowered after main", t.unitTime - m.unitTime,
                      t.unitsLowered - m.unitsLowered);
        s.recordTotal("eco-run: functions lowered after main", zero,
                      t.functionsLowered - m.functionsLowered);
        s.recordTotal("eco-run: ops lowered after main", zero, t.opsLoweredAfterMain);
        s.recordTotal("eco-run: lazy pauses", t.pauseTotal, t.pauses);
        s.recordTotal("eco-run: lazy pauses before main", t.pauseTotalBeforeMain,
                      t.pausesBeforeMain);
        s.recordTotal("eco-run: longest lazy pause", t.pauseMax, t.pauses ? 1 : 0);
        s.recordTotal("eco-run: compile threads", zero, linked.compileThreads);
        s.recordTotal("eco-run: lazy", zero, linked.lazy ? 1 : 0);
        s.recordTotal("eco-run: speculation", zero, t.policy);
        s.recordTotal("eco-run: speculative units lowered", ns(t.specNs), t.specLowered);
        s.recordTotal("eco-run: speculative units used", zero, t.specUsed);
        s.recordTotal("eco-run: speculative units unused", ns(t.specUnusedNs),
                      t.specLowered - t.specUsed);
        s.recordTotal("eco-run: speculation exit wait", ns(t.exitWaitNs), t.exitWaitNs ? 1 : 0);
        s.recordTotal("eco-run: tiering", zero, h.tierRan ? 1 : 0);
        s.recordTotal("eco-run: tier samples", ns(t.tierSampledNs), t.tierSamples);
        s.recordTotal("eco-run: tier-up units", ns(t.tierNs), t.tierPublished);
        s.recordTotal("eco-run: tier-up units abandoned", zero, t.tierAbandoned);
        s.recordTotal("eco-run: tier exit wait", ns(t.tierExitWaitNs), t.tierExitWaitNs ? 1 : 0);
        if (linked.engine->runProfileMode() != cache::RunProfileMode::Off) {
            s.recordTotal("eco-run: run profile", ns(t.runProfJoinNs), t.runProfRecords);
            s.recordTotal("eco-run: run profile predicted units", zero, t.runProfPredicted);
            s.recordTotal("eco-run: run profile low-bar tier-ups", zero, t.tierLowBarQueued);
            s.recordTotal("eco-run: run profile seeds", zero, t.runProfSeeded);
            s.recordTotal("eco-run: run profile snapshots", zero, t.runProfSnapshots);
        }
        if (unitCache)
            unitCache->recordInto(s);
        s.print(llvm::errs(), "eco-run lowering stats");
    }
    if (h.verbose) {
        llvm::errs() << "eco-run: lowered " << t.unitsLowered << " of " << t.units << " units ("
                     << t.functionsLowered << " of " << t.functions << " functions), "
                     << t.pauses << " lazy pauses, longest " << millis(t.pauseMax) << " ms\n";
        if (const uint64_t k = uint64_t(t.specFailed) + t.specFatal; k > 0)
            llvm::errs() << "eco-run: speculative lowering failed for " << k
                         << " units (lowered on first call)\n";
        if (h.tierRan) {
            if (const jit::EitherSource *either = linked.engine->eitherSource())   // samples and counts
                llvm::errs() << "eco-run: tier: " << jit::tierDetectName(linked.engine->tierDetect())
                             << ": " << linked.engine->tierUnitsOver() << " units over ("
                             << either->verdictsBy(jit::EitherSource::By::Sample) << " by "
                             << llvm::format("%g", (double)linked.engine->tierHotNs() / 1e6)
                             << " ms sampled, "
                             << either->verdictsBy(jit::EitherSource::By::Count) << " by "
                             << linked.engine->tierHotCalls() << " calls), " << t.tierSamples
                             << " samples, "
                             << llvm::format("%.3f", (double)t.tierSampledNs / 1e9)
                             << " s sampled CPU, " << t.tierSamplesDropped << " dropped\n";
            else if (linked.engine->tierDetect() != jit::TierDetect::Sample)
                llvm::errs() << "eco-run: tier: " << jit::tierDetectName(linked.engine->tierDetect())
                             << ": " << linked.engine->tierUnitsOver() << " units over "
                             << linked.engine->tierHotCalls() << " calls\n";
            else
                llvm::errs() << "eco-run: tier: " << t.tierSamples << " samples, "
                             << llvm::format("%.3f", (double)t.tierSampledNs / 1e9)
                             << " s sampled CPU, " << linked.engine->tierUnitsOver()
                             << " units over "
                             << llvm::format("%g", (double)linked.engine->tierHotNs() / 1e6)
                             << " ms, " << t.tierSamplesDropped << " dropped\n";
            llvm::errs() << "eco-run: tier: " << t.tierPublished << " units tiered up of "
                         << t.tierQueued << " queued (" << t.tierAbandoned << " abandoned, "
                         << t.tierCancelled << " cancelled), "
                         << llvm::format("%.3f", (double)t.tierNs / 1e9) << " s lowering and linking, "
                         << llvm::format("%.3f", (double)t.tierFactsNs / 1e9) << " s facts ("
                         << jit::tierFactsSourceName(linked.engine->tierFactsSource()) << " in "
                         << llvm::format("%.3f", (double)linked.engine->tierFactsWorkNs() / 1e9) << " s), "
                         << t.tierEntries << " first calls into tier-1 code\n";
            if (t.tierLookups || t.tierParked)   // jobs that came before the facts were ready
                llvm::errs() << "eco-run: tier: before the facts: " << t.tierLookups << " lookups, "
                             << t.tierLookupHits << " found, " << t.tierParked << " parked ("
                             << llvm::format("%.3f", (double)t.tierParkedMaxNs / 1e9) << " s longest, "
                             << llvm::format("%.3f", (double)t.tierParkedNs / 1e9) << " s in all)\n";
            if (linked.engine->tierSwap() != jit::TierSwap::Off)
                llvm::errs() << "eco-run: tier: swap " << jit::tierSwapName(linked.engine->tierSwap())
                             << ": " << t.tierSwapSites << " sites in " << t.tierSwapUnits
                             << " units, " << t.tierSwapArmed << " units armed, "
                             << t.tierSwapRefused << " not armed, " << t.tierSwaps
                             << " transfers\n";
            if (jit::tierSwapLazy(linked.engine->tierSwap()))
                llvm::errs() << "eco-run: tier: loop entries: " << t.tierLoopWanted << " wanted, "
                             << t.tierLoopRequested << " requested, " << t.tierLoopLowered << " lowered, "
                             << t.tierLoopArmed << " armed, " << t.tierLoopRefused << " refused, "
                             << t.tierLoopFailed << " failed, " << t.tierLoopCancelled + t.tierLoopAbandoned
                             << " dropped, " << llvm::format("%.3f", (double)t.tierLoopNs / 1e9)
                             << " s lowering and linking, " << t.tierLoopTextBytes << " bytes of code\n";
            if (linked.engine->profileArena()) {
                const jit::ProfileSummary ps = linked.engine->profileSummary();
                llvm::errs() << "eco-run: tier: profile "
                             << eco::unitProfilingName(linked.engine->tierProfile()) << ": "
                             << ps.units << " units profiled (" << ps.voidUnits << " void), " << ps.read
                             << " read at tier-up: " << ps.functions << " functions, " << ps.sites
                             << " sites (" << ps.sitesFed << " with samples), " << ps.sitesArmed
                             << " with arms, " << ps.arms << " arms; " << ps.withFeedback
                             << " units with feedback (" << ps.tierHits << " tier-1 cache hits), "
                             << ps.matched << " functions matched, " << ps.mismatch << " mismatched, "
                             << ps.armsEmitted << " arms emitted, " << ps.armsInlined << " inlined\n";
                // Tier-1 objects found in the cache under the call targets that an earlier run recorded.
                llvm::errs() << "eco-run: tier: feedback fallback "
                             << (linked.engine->tierFeedbackFallback() ? "on" : "off") << ": "
                             << ps.fallbackHits << " hits of " << ps.fallbackLookups << " lookups\n";
            }
        }
        if (unitCache) {
            const cache::Counters c = unitCache->counters();
            llvm::errs() << "eco-run: cache: " << c.hits << " hits (" << c.speculativeHits
                         << " speculative, " << c.tierHits << " tier), " << c.misses << " misses, " << c.stored << " stored, "
                         << c.storeFailed << " store failures, " << cachePending
                         << " not stored at exit, " << c.loadFailed << " load failures\n";
            if (linked.manifest)
                llvm::errs() << "eco-run: cache: manifest: " << linked.manifest->hits() << " hits, "
                             << linked.manifest->misses() << " misses ("
                             << linked.manifest->reused.load() << " keys reused, "
                             << linked.manifest->keysChecked.load() << " checked, "
                             << linked.manifest->keysDiffer.load() << " differ), "
                             << linked.manifest->size() << " entries\n";
            if (const jit::ProgramModuleLoad *ml = linked.engine->moduleLoad())
                llvm::errs() << "eco-run: cache: program module: " << ml->stateName() << " in the background ("
                             << llvm::format("%.3f", std::chrono::duration<double>(ml->loadTime()).count())
                             << " s), " << ml->waits() << " waits, "
                             << llvm::format("%.3f", std::chrono::duration<double>(ml->waitTime()).count())
                             << " s waiting\n";
            if (linked.programStore)
                llvm::errs() << "eco-run: cache: program: " << linked.programItemsNotStored << " of "
                             << linked.programStore->wanted() << " items not stored at exit"
                             << (linked.programStore->parked() ? " (serialiser parked)" : "") << "\n";
            {
                const cache::RunProfileMode m = linked.engine->runProfileMode();
                if (m == cache::RunProfileMode::Off) {
                    std::string why = linked.engine->runProfileOffReason();
                    if (why == "off")
                        why = h.runProfileGiven ? "ECO_RUN_KEEP_PROFILE=off" : "default";
                    llvm::errs() << "eco-run: run profile: off (" << why << ")\n";
                } else {
                    const cache::Counters c = unitCache->counters();
                    llvm::errs() << "eco-run: run profile: " << cache::runProfileModeName(m) << " ("
                                 << t.runProfRecords << " records of " << t.runProfRuns << " runs; ";
                    if (t.runProfJoinNs)
                        llvm::errs() << "joined at "
                                     << llvm::format("%.0f", (double)(t.runProfJoinNs) / 1e6) << " ms; ";
                    else
                        llvm::errs() << "not joined; ";
                    llvm::errs() << "use " << cache::runProfileUseName(linked.engine->runProfileUse());
                    if (!linked.engine->runProfileUseDropped().empty())
                        llvm::errs() << " (" << linked.engine->runProfileUseDropped() << ")";
                    llvm::errs() << "; " << t.runProfPredicted << " predicted units published, "
                                 << t.runProfLowBarVerdicts << " low-bar verdicts, " << t.tierLowBarQueued
                                 << " queued at the low bar, " << t.runProfSeeded << " units seeded; "
                                 << t.runProfUnits << " units keyed, " << t.runProfSnapshots
                                 << " snapshots, " << c.profileWrites << " writes, " << c.profileDropped
                                 << " dropped at exit)\n";
                }
            }
            const std::string changed = unitCache->changedSettings();
            if (!changed.empty())
                llvm::errs() << "eco-run: cache: settings changed since the last run of this "
                                "program: "
                             << changed << "\n";
        }
    }
}

/// The exit handler: calls `finishRun`, for a guest that ends by calling `exit`.
void atExit() { finishRun(); }

/// Returns the name of `s`. The text is static.
const char *statusName(ProgramStatus s) {
    switch (s) {
    case ProgramStatus::Ran: return "Ran";
    case ProgramStatus::BadHooks: return "BadHooks";
    case ProgramStatus::StackMapFailed: return "StackMapFailed";
    case ProgramStatus::BeforeMainFailed: return "BeforeMainFailed";
    case ProgramStatus::MainFailed: return "MainFailed";
    }
    return "unknown";
}

/// Prints the error `err` of loading the program as one line, worded by the stage that failed. For an error
/// in the MLIR itself the line only says that the file cannot be loaded, because MLIR has printed the
/// details.
void reportPrepareError(const Options &o, llvm::Error err) {
    llvm::handleAllErrors(
        std::move(err),
        [&](const LoweringError &e) {
            switch (e.stage()) {
            case LoweringStage::Parse:
                llvm::errs() << ("eco-run: cannot load " + o.inputPath + "\n");
                break;
            case LoweringStage::Pipeline:   // without a text, the passes have printed the details
                llvm::errs() << (e.text().empty()
                                     ? std::string("eco-run: lowering failed\n")
                                     : "eco-run: lowering failed: " + oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Plan:   // for example a bad `ECO_JIT_UNIT_MAX_OPS`
                llvm::errs() << ("eco-run: " + oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Symbols:
                llvm::errs() << ("eco-run: Failed to register runtime symbols: " +
                                 oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Backend:
            case LoweringStage::Link:
                llvm::errs() << ("eco-run: " + oneLine(e.text()) + "\n");
                break;
            }
        },
        [&](const llvm::ErrorInfoBase &e) {
            llvm::errs() << ("eco-run: " + oneLine(e.message()) + "\n");
        });
}

/// Prints the progress line about speculation, which is lowering units ahead of their first call: the policy
/// of the run, or that it is off and, where that follows from `eager` or the number of threads, why.
void printSpeculateLine(EagerReason eager, const PreparedProgram &p) {
    if (eager == EagerReason::Platform)
        llvm::errs() << "eco-run: speculate: off (platform)\n";
    else if (eager != EagerReason::None)
        llvm::errs() << "eco-run: speculate: off (eager)\n";
    else if (p.compileThreads < 2)
        llvm::errs() << "eco-run: speculate: off (one compile thread)\n";
    else if (p.linked->speculate == jit::SpeculatePolicy::Off)
        llvm::errs() << "eco-run: speculate: off\n";
    else
        llvm::errs() << "eco-run: speculate: " << jit::speculatePolicyName(p.linked->speculate)
                     << "\n";
}

/// Prints the progress line about tiering: how the loaded program will tier, or why it will not. If the run
/// tiers and finds hot units by counting alone, a second line says that a value of `ECO_RUN_TIER_HOT_MS` other
/// than 0 is ignored.
void printTierLine(const PreparedProgram &p) {
    if (p.linked->tier == jit::TierPolicy::On && p.linked->engine->eitherSource())
        // Only in a test host: samples and counts.
        llvm::errs() << "eco-run: tier: on (to -O" << jit::kTierUpLevel << ", "
                     << p.linked->tierThreads << " threads, "
                     << jit::tierDetectName(p.linked->engine->tierDetect()) << ", hot "
                     << llvm::format("%g", (double)p.linked->engine->tierHotNs() / 1e6)
                     << " ms or " << p.linked->engine->tierHotCalls() << " calls"
                     << ", swap " << jit::tierSwapName(p.linked->engine->tierSwap()) << ")\n";
    else if (p.linked->tier == jit::TierPolicy::On &&
             p.linked->engine->tierDetect() != jit::TierDetect::Sample) {
        // It counts, as in every run of `eco-run`. The time in `ECO_RUN_TIER_HOT_MS` means nothing here,
        // except that 0 makes every unit that may tier hot.
        llvm::errs() << "eco-run: tier: on (to -O" << jit::kTierUpLevel << ", "
                     << p.linked->tierThreads << " threads, "
                     << jit::tierDetectName(p.linked->engine->tierDetect()) << ", hot "
                     << p.linked->engine->tierHotCalls() << " calls"
                     << (p.linked->engine->tierHotNs() == 0 ? ", forced" : "")
                     << ", swap " << jit::tierSwapName(p.linked->engine->tierSwap()) << ")\n";
        if (const char *v = std::getenv("ECO_RUN_TIER_HOT_MS"); v && p.linked->engine->tierHotNs() != 0)
            llvm::errs() << "eco-run: tier: ECO_RUN_TIER_HOT_MS=" << v
                         << " ignored (units are hot by count; only 0 has a meaning)\n";
    } else if (p.linked->tier == jit::TierPolicy::On)
        // Only in a test host: samples.
        llvm::errs() << "eco-run: tier: on (to -O" << jit::kTierUpLevel << ", "
                     << p.linked->tierThreads << " threads, hot "
                     << llvm::format("%g", (double)p.linked->engine->tierHotNs() / 1e6)
                     << " ms" << ", swap " << jit::tierSwapName(p.linked->engine->tierSwap()) << ")\n";
    else
        llvm::errs() << "eco-run: tier: off (" << jit::tierOffName(p.linked->tierOff) << ")\n";
}
} // namespace

PreparedProgram::PreparedProgram() = default;
PreparedProgram::~PreparedProgram() = default;

bool lazyVerifiedHere() {
    // The loader applies the same rule by itself. `eco-run` asks in order to name the reason, and to choose the
    // base level.
    return jit::lazyUnsupportedReason().empty();
}

EagerReason eagerReason(const Options &o) {
    if (!lazyVerifiedHere())
        return EagerReason::Platform;
    if (o.eager)
        return EagerReason::Flag;
    if (o.eagerFromEnvironment)
        return EagerReason::Environment;
    return EagerReason::None;
}

bool parseCommandLine(int argc, const char *const *argv, Options &o, Command &command,
                      std::string &error) {
    command = Command::Run;
    bool havePath = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--") {
            for (++i; i < argc; ++i)
                o.guestArgs.emplace_back(argv[i]);
            break;
        }
        if (a == "--help" || a == "-h") {
            command = Command::Help;
            return true;
        }
        if (a == "--version") {
            command = Command::Version;
            return true;
        }
        if (a.size() == 3 && a[0] == '-' && a[1] == 'O' && a[2] >= '0' && a[2] <= '3') {
            o.optLevel = static_cast<unsigned>(a[2] - '0');
            o.levelGiven = true;
            o.optimize = false;
            continue;
        }
        // Unlike `eco make --optimize`, this cannot refuse a program that uses `Debug`: the MLIR does not
        // show it.
        if (a == "--optimize") {
            o.optLevel = 2;
            o.levelGiven = false;
            o.optimize = true;
            continue;
        }
        if (a == "--eager") {
            o.eager = true;
            continue;
        }
        if (a == "--no-cache") {
            o.noCache = true;
            o.cacheDir.clear();
            continue;
        }
        if (a == "--delete-input") {
            o.deleteInput = true;
            continue;
        }
        if (a == "--report-lowering") {
            o.reportLowering = true;
            continue;
        }
        if (a == "--verbose") {
            o.verbose = true;
            continue;
        }
        if (a.rfind("--", 0) == 0) {
            const size_t eq = a.find('=');
            const std::string name = a.substr(0, eq);
            if (name != "--jit-threads" && name != "--program-name" && name != "--cache-dir" &&
                name != "--ready-file" && name != "--speculate" && name != "--tier") {
                error = "unknown option '" + a + "'";
                return false;
            }
            if (eq == std::string::npos) {
                error = "option " + name + " needs a value: " + name + "=<...>";
                return false;
            }
            const std::string v = a.substr(eq + 1);
            if (name == "--jit-threads") {
                if (!parseUnsigned(v, kMaxJitThreads, o.jitThreads)) {
                    error = "--jit-threads needs a whole number from 0 to " +
                            std::to_string(kMaxJitThreads) + ", not '" + v + "'";
                    return false;
                }
                continue;
            }
            if (name == "--speculate") {
                jit::SpeculatePolicy p;
                if (!jit::parseSpeculatePolicy(v, p)) {
                    error = "--speculate expects off, plan or refs, not '" + v + "'";
                    return false;
                }
                o.speculate = v;
                continue;
            }
            if (name == "--tier") {
                jit::TierPolicy p;
                if (!jit::parseTierPolicy(v, p)) {
                    error = "--tier expects off or on, not '" + v + "'";
                    return false;
                }
                o.tier = v;
                continue;
            }
            if (v.empty()) {
                error = "option " + name + " needs a non-empty value";
                return false;
            }
            if (name == "--program-name") {
                o.programName = v;
            } else if (name == "--cache-dir") {
                o.cacheDir = v;
                o.noCache = false;
            } else {
                o.readyFile = v;
            }
            continue;
        }
        if (a == "-") {
            error = "the program must be a file ('-' is the guest's stdin)";
            return false;
        }
        if (a[0] == '-') {
            error = "unknown option '" + a + "'";
            return false;
        }
        if (havePath) {
            error = "unexpected argument '" + a + "'; guest arguments go after --";
            return false;
        }
        o.inputPath = a;
        havePath = true;
    }
    if (!havePath) {
        error = "no program given";
        return false;
    }
    if (o.programName.empty())
        o.programName = std::filesystem::path(o.inputPath).stem().string();
    if (const char *v = std::getenv("ECO_RUN_REPORT_LOWERING"); v && std::strcmp(v, "1") == 0)
        o.reportLowering = true;
    if (const char *v = std::getenv("ECO_JIT_EAGER"); v && std::strcmp(v, "1") == 0)
        o.eagerFromEnvironment = true;
    // Most of the variables below are read again when the program is prepared. They are checked here so that a bad
    // value fails before any work, with this message.
    if (const char *v = std::getenv("ECO_RUN_SPECULATE")) {
        jit::SpeculatePolicy p;
        if (!jit::parseSpeculatePolicy(v, p)) {
            error = std::string("ECO_RUN_SPECULATE: expected off, plan or refs, got '") + v + "'";
            return false;
        }
    }
    if (const char *v = std::getenv("ECO_RUN_TIER")) {
        jit::TierPolicy p;
        if (!jit::parseTierPolicy(v, p)) {
            error = std::string("ECO_RUN_TIER: expected off or on, got '") + v + "'";
            return false;
        }
    }
    if (std::getenv("ECO_RUN_TIER_HOT_MS")) {
        const uint64_t hotNs = jit::resolveTierHotNs(std::nullopt, error);
        if (!error.empty())
            return false;
        o.tierHotMs = hotNs / 1'000'000;
    }
    {
        jit::TierSwap swap;
        if (!jit::resolveProductTierSwap(swap, error))
            return false;
    }
    {
        bool profile;
        if (!jit::resolveProductTierProfile(profile, error))
            return false;
    }
    if (const char *v = std::getenv("ECO_RUN_KEEP_PROFILE")) {
        cache::RunProfileMode m;
        if (!cache::parseRunProfileMode(v, m)) {
            error = std::string("ECO_RUN_KEEP_PROFILE: expected off, record or on, got '") + v + "'";
            return false;
        }
        o.runProfile = v;
    }
    return true;
}

std::string usageText() {
    std::string s;
    s += "usage: eco-run [options] <program.mlir> [-- guest-arg ...]\n";
    s += "\n";
    s += "Runs a whole-program eco MLIR file (text or bytecode) in memory on the lazy JIT.\n";
    s += "Every argument after the first -- goes to the guest, verbatim.\n";
    s += "\n";
    s += "options:\n";
    s += "  -O0 | -O1 | -O2 | -O3     level of every unit, with no tiering unless --tier=on.\n";
    s += "                            With neither -O<n> nor --optimize, as eco's dev mode:\n";
    s += "                            start every unit at -O0 and lower hot units again at -O" +
         std::to_string(jit::kTierUpLevel) + "\n";
    s += "                            while the program runs; when tiering is off, every unit\n";
    s += "                            at -O0\n";
    s += "  --optimize                as eco's optimized mode: start every unit at -O0 and lower\n";
    s += "                            hot units again at -O" + std::to_string(jit::kTierUpLevel) +
         " while the program runs; when\n";
    s += "                            tiering is off (--tier=off, ECO_RUN_TIER=off, --eager, one\n";
    s += "                            compile thread, ...), every unit at -O2. The later of it\n";
    s += "                            and -O<n> wins. The level only: the input MLIR is already\n";
    s += "                            built, so the front-end mode is the one it was built in,\n";
    s += "                            and Debug uses are not refused as eco make --optimize does\n";
    s += "  --jit-threads=<n>         compile threads, 0..256; 0 = min(available CPUs, " +
         std::to_string(jit::kDefaultJitThreadsCap) + ") (default 0)\n";
    s += "  --eager                   lower and link every unit before main\n";
    s += "  --speculate=off|plan|refs lower likely units ahead on idle compile threads (default " +
         std::string(jit::speculatePolicyName(jit::kDefaultSpeculatePolicy)) + ")\n";
    s += "  --tier=off|on             lower hot units again at -O" + std::to_string(jit::kTierUpLevel) +
         " while the program runs (default: on,\n";
    s += "                            and " +
         std::string(jit::tierPolicyName(jit::kDefaultTierPolicy)) +
         " after -O<n>; only below -O" + std::to_string(jit::kTierUpLevel) + ", lazy, with\n";
    s += "                            two or more compile threads). A unit is hot after " +
         std::to_string(jit::kTierHotCalls) + "\n";
    s += "                            calls and loop iterations; there is no threshold option\n";
    s += "  --program-name=<s>        the guest's argv[0] (default: the input path's stem)\n";
    s += "  --cache-dir=<dir>         reuse and store lowered units in <dir> (private to the user)\n";
    s += "  --no-cache                do not use the object cache (the later of the two wins)\n";
    s += "  --delete-input            delete <program.mlir> right after it has been read\n";
    s += "  --ready-file=<path>       write \"ready\" there just before the guest's main\n";
    s += "  --report-lowering         print the lowering report on stderr at exit\n";
    s += "  --verbose                 progress lines \"eco-run: ...\" on stderr\n";
    s += "  --version                 print the version and exit\n";
    s += "  --help, -h                print this text and exit\n";
    s += "\n";
    s += "Environment:\n";
    s += "  ECO_RUN_REPORT_LOWERING=1   same as --report-lowering\n";
    s += "  ECO_JIT_EAGER=1             same as --eager\n";
    s += "  ECO_RUN_SPECULATE=<p>       off|plan|refs, when --speculate is not given\n";
    s += "  ECO_RUN_TIER=<p>            off|on, when --tier is not given\n";
    s += "  ECO_RUN_TIER_SWAP=<m>       off|lazy: move running hot loops into tier-1 code (default\n";
    s += "                              lazy; off for diagnosis)\n";
    s += "  ECO_RUN_TIER_PROFILE=<m>    off|on: record closure call targets in tier-0 code and call\n";
    s += "                              the common ones directly in tier-1 code (default on)\n";
    s += "  ECO_RUN_TIER_HOT_MS=<n>     0 makes every unit hot from its first call (for tests);\n";
    s += "                              any other value is ignored\n";
    s += "  ECO_JIT_UNIT_MAX_OPS=<n>    put functions together in units of up to n ops;\n";
    s += "                              0, the default, is one function per unit\n";
    s += "  ECO_JIT_LINKER=<l>          jitlink|rtdyld (JITLink is the Linux x86-64 default)\n";
    s += "  ECO_JIT_TLS=0               JIT units call for the TLS words instead of inlining\n";
    s += "  ECO_RUN_CODE_SLAB_MB=<n>    size of the JIT code slab, default 1536, at most 2048\n";
    s += "  ECO_RUN_UNIT_LOG=<prefix>   write the unit plan and timeline to <prefix>.*.csv (with\n";
    s += "                              tiering on also <prefix>.hot.csv, the count per unit)\n";
    s += "  ECO_RUN_CACHE=0             same as --no-cache\n";
    s += "  ECO_RUN_CACHE_MAX_SIZE=<n>  cache cap per directory, <n>[K|M|G], default 1G\n";
    s += "  ECO_RUN_LINK=<m>            parts (default): lower the program in parts and reuse the\n";
    s += "                              unchanged ones; whole: lower it at once; verify: do\n";
    s += "                              both and stop if they differ\n";
    s += "  ECO_RUN_CACHE_REPORT=<file> append one line per cache decision to <file>\n";
    s += "  ECO_RUN_KEEP_PROFILE=<m>    off|record|on (default on): keep a profile of hot units between runs\n";
    s += "                              in the cache directory (default off)\n";
    s += "  ECO_RUN_PERF_MAP=1          write /tmp/perf-<pid>.map for perf\n";
    s += "  ECO_RUN_JITDUMP=1           write a jitdump for perf inject --jit (JITLink only)\n";
    s += "  ECO_RUN_DEBUGGER=0|1        register JIT code with gdb (JITLink only; default: when\n";
    s += "                              eco-run starts under a debugger)\n";
    s += "  ECO_RUN_CRASH_REPORT=0      no crash report on a fatal signal\n";
    s += "See docs/eco-run.md.\n";
    s += "\n";
    s += "Exit status: the guest's; 125 and one \"eco-run: \" line on stderr when eco-run\n";
    s += "itself fails, before or after the guest's main.\n";
    return s;
}

std::string versionText() {
    return std::string("eco-run ") + ECO_RUN_VERSION + "\nLLVM " + LLVM_VERSION_STRING + "\n";
}

namespace {

/// Opens the object cache that `o` asks for, or returns null if the run has none. A problem met here does
/// not itself fail the run.
///
/// The cache is off if it was not asked for or was turned off, and also if it cannot be used safely, for
/// example because `eco-run` has no build ID or the directory's mode lets its group or others write to it.
/// With `Options::verbose` the reason is printed.
///
/// Objects are found again only by runs with the same engine key. It is made here from what holds for the
/// whole run, such as the build of `eco-run`, the processor and the settings for lowering and linking. `lo`
/// must therefore already hold the settings that the program will be loaded with, the base level included.
std::unique_ptr<cache::Cache> openUnitCache(const Options &o, const jit::LoadOptions &lo) {
    cache::Config cfg = cache::resolveConfig(o.cacheDir, o.noCache);
    cfg.verbose = o.verbose;
    (void)cache::parseRunProfileMode(o.runProfile.empty() ? cache::kRunProfileDefaultMode : o.runProfile,
                                     cfg.profileMode);
    // The path helps to name the program's run profile. An input that is deleted after reading is taken to be a
    // temporary file with a new name in each run, so its path would only prevent runs from being matched.
    cfg.inputPath = o.deleteInput ? std::string() : o.inputPath;
    if (o.verbose) {
        const std::string &id = buildId();
        llvm::errs() << "eco-run: cache: build id " << (id.empty() ? std::string("none") : id)
                     << "\n";
        if (!cfg.warning.empty())
            llvm::errs() << "eco-run: cache: " << cfg.warning << "\n";
    }
    std::unique_ptr<cache::Cache> unitCache;
    auto off = [&](std::string why) {
        cfg.enabled = false;
        cfg.offReason = std::move(why);
    };
    if (cfg.enabled && buildId().empty())
        off("eco-run has no build ID");
    std::string lowering, codegen;
    if (cfg.enabled) {
        // An error here is met again when the program is loaded, and is reported then. For the cache it is only
        // a reason to be off.
        llvm::Expected<ObjectLoweringOptions> olo = jit::objectLoweringOptionsFor(lo);
        if (!olo)
            off("lowering options: " + llvm::toString(olo.takeError()));
        else if (!jit::appendObjectLoweringKey(*olo, lowering))
            off("side output requested");
    }
    jit::appendCodegenKey(unitCodegenOptions(), codegen);
    EcoTargetIdentity id;
    if (cfg.enabled && (id = ecoTargetIdentity(unitCodegenOptions())).triple.empty())
        off("no target machine");
    jit::EngineKeyFacts facts;
    if (cfg.enabled) {
        llvm::Expected<jit::EngineKeyFacts> f = jit::engineKeyFacts(lo);
        if (!f)
            off("engine: " + llvm::toString(f.takeError()));
        else
            facts = *f;
    }
    if (cfg.enabled) {
        cache::EngineInputs in;
        in.buildId = buildId();
        in.sharedLibraryIds = sharedLibraryIds();
        in.llvmVersion = LLVM_VERSION_STRING;
        in.triple = id.triple;
        in.cpu = id.cpu;
        in.features = id.features;
        in.loweringLines = lowering;
        in.codegenLines = codegen;
        in.jitLinker = facts.linker;
        in.inlineTls = facts.inlineTls;
        in.tlsBumpState = facts.tlsBumpState;
        in.tlsRootSp = facts.tlsRootSp;
        in.environment = cache::processEnvironment();
        auto k = cache::computeEngineKey(in);
        if (auto *bypass = std::get_if<std::string>(&k)) {
            off(*bypass);
        } else {
            std::string why;
            unitCache = cache::Cache::open(cfg, std::get<cache::EngineKey>(k), buildId(),
                                           o.programName, why);
            if (!unitCache)
                off(why);
            else if (o.verbose)
                llvm::errs() << "eco-run: cache: dir " << cfg.dir << ", engine key "
                             << std::get<cache::EngineKey>(k).hex().substr(0, 12) << "\n";
        }
    }
    if (!cfg.enabled) {
        if (o.verbose)
            llvm::errs() << "eco-run: cache: off: " << cfg.offReason << "\n";
        cache::reportOff(cfg.offReason);
    }
    return unitCache;
}

} // namespace

RunLevel chooseRunLevel(const Options &o, const TierInputs &in) {
    RunLevel r;
    jit::TierPolicy requested = jit::TierPolicy::Default;
    if (!o.tier.empty())
        (void)jit::parseTierPolicy(o.tier, requested);   // the parser has checked it
    const bool undecided = requested == jit::TierPolicy::Default && !in.probes.environment;
    const bool modeLevel = o.optimize || !o.levelGiven;
    if (undecided && (modeLevel || jit::kDefaultTierPolicy == jit::TierPolicy::On))
        requested = jit::TierPolicy::On;
    // In a mode, the question is whether the run would tier from level 0. The level follows the answer.
    const unsigned asked = modeLevel ? 0 : o.optLevel;
    r.tier = jit::resolveTierPolicyWith(requested, in.lazy, asked, in.threads, in.probes, r.error,
                                        r.why);
    if (r.tier == jit::TierPolicy::On && in.preflight) {
        const jit::TierOff pre = in.preflight();
        if (pre != jit::TierOff::None) {
            r.tier = jit::TierPolicy::Off;
            r.why = pre;
        }
    }
    if (modeLevel) {
        r.baseLevel = o.optimize && r.tier != jit::TierPolicy::On ? 2 : 0;
        r.loaderTier = r.tier;
    } else {
        r.baseLevel = o.optLevel;
        // The loader decides again from what was requested, and gives the same reason. The one answer it
        // does not find is that of the pre-flight question.
        r.loaderTier = r.tier == jit::TierPolicy::Off && requested == jit::TierPolicy::On &&
                               r.why == jit::TierOff::CoreSync
                           ? jit::TierPolicy::Off
                           : requested;
    }
    return r;
}

namespace {
/// Prints the first two progress lines of a run: the input with its base level, and whether the run is lazy.
void printPreparingLines(const Options &o, unsigned baseLevel) {
    llvm::errs() << "eco-run: preparing " << o.inputPath << " at -O" << baseLevel << "\n";
    switch (eagerReason(o)) {
    case EagerReason::None: llvm::errs() << "eco-run: lazy: on\n"; break;
    case EagerReason::Flag: llvm::errs() << "eco-run: lazy: off (--eager)\n"; break;
    case EagerReason::Environment: llvm::errs() << "eco-run: lazy: off (ECO_JIT_EAGER=1)\n"; break;
    case EagerReason::Platform: llvm::errs() << "eco-run: lazy: off (platform)\n"; break;
    }
}
} // namespace

std::unique_ptr<PreparedProgram> prepareProgram(const Options &o, LoweringStats *stats) {
    eco::initializeLLVMNativeTarget();   // may be called again by the loader
    std::unique_ptr<llvm::MemoryBuffer> input;
    {
        std::optional<LoweringStats::Scope> scope, read;
        if (stats) {
            // One row for everything from the start of the process until here.
            stats->record("start: before parse", Clock::now() - LoweringStats::processEpoch());
            scope.emplace(*stats, "MLIR parse + verify");
            read.emplace(*stats, "  start: read input");
        }
        // `IsVolatile` tells LLVM that the file may change while the bytes are in use. It may be deleted
        // below, or be written again by somebody else.
        auto file = llvm::MemoryBuffer::getFile(o.inputPath, /*IsText=*/false,
                                                /*RequiresNullTerminator=*/true,
                                                /*IsVolatile=*/true);
        read.reset();
        if (!file) {
            llvm::errs() << ("eco-run: cannot read " + o.inputPath + ": " +
                             file.getError().message() + "\n");
            return nullptr;
        }
        input = std::move(*file);
    }
    if (o.deleteInput) {
        std::error_code ec;
        std::filesystem::remove(o.inputPath, ec);
        if (ec)
            llvm::errs() << ("eco-run: warning: cannot delete " + o.inputPath + ": " +
                             ec.message() + "\n");
    }

    jit::LoadOptions lo;
    lo.jitThreads = o.jitThreads;
    lo.eager = eagerReason(o) != EagerReason::None;
    lo.closedWorld = true;
    lo.verbose = o.verbose;
    lo.stats = stats;
    lo.lateFailure = [](llvm::StringRef function, llvm::StringRef error) {
        failUnit(function, error);
    };
    lo.epochMonotonicNs = static_cast<uint64_t>(   // the unit log's times start with the process
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            LoweringStats::processEpoch().time_since_epoch())
            .count());
    if (!o.speculate.empty())
        (void)jit::parseSpeculatePolicy(o.speculate, lo.speculate);   // the parser has checked it
    if (o.tierHotMs)
        lo.tierHotNs = *o.tierHotMs * 1'000'000ull;
    // Whether running loops may move to tier-1 code, and whether tier-0 code records the targets of calls
    // through closures. The parser has checked both variables. Neither has an effect unless the run tiers from
    // level 0. A test host can choose other values below.
    {
        std::string error;
        (void)jit::resolveProductTierSwap(lo.tierSwap, error);
    }
    {
        std::string error;
        bool profile = false;
        (void)jit::resolveProductTierProfile(profile, error);
        lo.tierProfile = profile ? eco::UnitProfiling::Targets : eco::UnitProfiling::None;
    }
    (void)cache::parseRunProfileMode(o.runProfile.empty() ? cache::kRunProfileDefaultMode : o.runProfile,
                                     lo.runProfile);   // the parser has checked it
    lo.runProfileUse = cache::kRunProfileKeptUse;
    host().runProfileGiven = !o.runProfile.empty();
#ifdef ECO_RUN_TIER_TESTING
    // The exit check is registered before the program is loaded, so that it runs after the exit handlers that
    // are registered later.
    {
        std::string error;
        jit::TierTestEnvironment env;
        if (!jit::applyTierTestEnvironment(lo, error, &env)) {
            llvm::errs() << "eco-run: " << error << "\n";
            return nullptr;
        }
        host().skipFinish = env.skipFinish;
        host().cacheSettle = env.cacheSettle;
        host().runProfFlush = env.runProfFlush;
        jit::installTierExitChecker("eco-run: ");
    }
#endif
    // The probes are those of the run's detector, which a test host may have chosen above.
    TierInputs inputs;
    inputs.lazy = eagerReason(o) == EagerReason::None;
    inputs.threads = jit::effectiveJitThreads(o.jitThreads, jit::availableCpuCount());
    inputs.probes = jit::tierProbesFor(lo.tierDetect, jit::processTierProbes());
    inputs.preflight = [] { return jit::tierPreflight(); };
    const RunLevel level = chooseRunLevel(o, inputs);
    if (!level.error.empty()) {
        llvm::errs() << "eco-run: " << level.error << "\n";
        return nullptr;
    }
    lo.optLevel = level.baseLevel;
    lo.tier = level.loaderTier;
    if (o.verbose)
        printPreparingLines(o, level.baseLevel);
    std::unique_ptr<cache::Cache> unitCache;
    {
        std::optional<LoweringStats::Scope> scope;
        if (stats)
            scope.emplace(*stats, "start: open cache");
        unitCache = openUnitCache(o, lo);
    }
    lo.unitCache = unitCache.get();
    jit::ProgramLinkMode link = jit::ProgramLinkMode::Whole;
    {
        std::string error;
        if (!jit::programLinkModeFromEnvironment(link, error)) {
            llvm::errs() << "eco-run: " << error << "\n";
            return nullptr;
        }
    }
    if (unitCache && unitCache->programEnabled())
        lo.partCache = unitCache.get();
    // The program key names the results of preparing this input, so that a later run can skip the work. To verify the
    // work, a run must do it.
    if (unitCache && unitCache->programEnabled() && link != jit::ProgramLinkMode::Verify) {
        std::optional<LoweringStats::Scope> scope;
        if (stats)
            scope.emplace(*stats, "start: program key");
        const llvm::StringRef bytes = input->getBuffer();
        const jit::Digest digest = llvm::BLAKE3::hash(
            llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
        lo.programKey = cache::computeProgramKey(unitCache->engineKey(), digest, bytes.size());
        lo.programCache = unitCache.get();
    }
    // Set before the load, which links the first objects. Neither the listener nor the plugins below change an
    // object or how it is linked, so the cache's keys need not know of them.
    if (!gCodeMap)
        gCodeMap = makeCodeMapListener(gTooling).release();
    lo.engine.objectListeners.push_back(gCodeMap);
    if (gTooling.jitdump || gTooling.debugger) {
        llvm::Expected<jit::JITLinkerKind> kind = jit::selectJITLinker(lo.engine.linker);
        if (!kind) {
            reportPrepareError(o, kind.takeError());
            return nullptr;
        }
#if defined(__linux__)
        if (*kind == jit::JITLinkerKind::JITLink) {
            for (jit::LinkPluginFactory &f : toolingLinkPlugins(gTooling))
                lo.engine.linkPlugins.push_back(std::move(f));
        } else {
            printLinkerWarnings(gTooling);
        }
#else
        printLinkerWarnings(gTooling);
#endif
    }
    // The loader starts the compile threads, so the hooks must be set before it is called.
    if (gTooling.crashReport)
        lo.compileThreadHooks = crashReporterHooks();
    llvm::Expected<jit::LinkedProgram> linked = jit::loadProgram(std::move(input), lo);
    if (!linked) {
        reportPrepareError(o, linked.takeError());
        return nullptr;
    }
    auto p = std::make_unique<PreparedProgram>();
    p->linked = std::make_unique<jit::LinkedProgram>(std::move(*linked));
    // In a mode the loader was only told "off", so it takes that to be the host's wish. The reason found before
    // the load is the true one.
    if (level.tier == jit::TierPolicy::Off && p->linked->tier == jit::TierPolicy::Off)
        p->linked->tierOff = level.why;
    p->entry = p->linked->entry;
    p->initGlobals = p->linked->initGlobals;
    p->lazy = p->linked->lazy;
    p->compileThreads = p->linked->compileThreads;
    p->cache = unitCache.release();   // never freed: the engine and its threads use it
    p->preparedAt = Clock::now();
    return p;
}

int runPreparedProgram(PreparedProgram &program, const Options &o, LoweringStats *stats) {
    std::vector<const char *> argv;
    argv.push_back(o.programName.c_str());
    for (const std::string &a : o.guestArgs)
        argv.push_back(a.c_str());
    eco_set_guest_argv(static_cast<int>(argv.size()), argv.data());   // copies the strings

    HostState &h = host();
    h.program = &program;
    h.stats = stats;
    h.readyFile = o.readyFile;
    h.verbose = o.verbose;

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = &installStackMap;
    hooks.initGlobals = program.initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.beforeMain = &beforeMain;
    hooks.callMain = &callMain;
    hooks.afterMain = &afterMain;

    eco::installExitStatistics();
    // In a build with GC statistics, the call above has replaced the crash reporter's signal handlers. The
    // reporter now takes the signals first and passes them on to those handlers.
    if (gTooling.crashReport)
        rearmCrashReporter();
    markGuestStarted();
    std::atexit(&atExit);   // registered after the GC statistics' handler, so it runs before it
    const eco::ProgramResult r = eco::runProgram(hooks);
    finishRun();
    if (r.status == eco::ProgramStatus::Ran)
        return r.exitCode;
    llvm::errs() << ("eco-run: " +
                     (h.error.empty() ? std::string("internal error: ") + statusName(r.status)
                                      : h.error) +
                     "\n");
    return kHostFailureStatus;
}

int runTool(int argc, char **argv) {
    eco::initProgramProcess();   // before any output
    // The signal is reserved whether or not this run needs it, so that which signals a guest can subscribe to does
    // not depend on an option. A failure is not an error here: a detector that needs the signal finds out by
    // itself.
    (void)eco_signal_reserve(jit::kTierSampleSignal);
    Options o;
    Command cmd = Command::Run;
    std::string error;
    if (!parseCommandLine(argc, argv, o, cmd, error)) {
        llvm::errs() << ("eco-run: " + error + "\neco-run: try 'eco-run --help'\n");
        return kHostFailureStatus;
    }
    if (cmd == Command::Help) {
        llvm::outs() << usageText();
        llvm::outs().flush();
        return 0;
    }
    if (cmd == Command::Version) {
        llvm::outs() << versionText();
        llvm::outs().flush();
        return 0;
    }

    gTooling = ToolingOptions::fromEnvironment();
    if (gTooling.crashReport)
        installCrashReporter(o.programName.c_str());

    try {   // on the guest's thread the same exception would call `std::terminate`
        uint32_t jitter = 0;
        (void)Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    } catch (const std::exception &e) {
        llvm::errs() << (std::string("eco-run: invalid heap configuration: ") + e.what() + "\n");
        return kHostFailureStatus;
    }

    // Installed for the rest of the process, because units may be lowered until it ends.
    llvm::install_fatal_error_handler(&fatalLlvmError);
    llvm::install_bad_alloc_error_handler(&fatalLlvmError);

    const EagerReason eager = eagerReason(o);
    std::unique_ptr<LoweringStats> stats;
    if (o.reportLowering)
        stats = std::make_unique<LoweringStats>();
    const auto t0 = Clock::now();
    std::unique_ptr<PreparedProgram> program = prepareProgram(o, stats.get());
    if (!program) {
        (void)stats.release();   // a compile thread may still hold it
        return kHostFailureStatus;
    }
    if (o.verbose) {
        llvm::errs() << "eco-run: prepared " << o.inputPath << " in " << millis(Clock::now() - t0)
                     << " ms, " << program->compileThreads << " compile threads\n";
        printSpeculateLine(eager, *program);
        printTierLine(*program);
        llvm::errs() << "eco-run: JIT linker: "
                     << jit::jitLinkerName(program->linked->engine->jit().linker()) << "\n";
        // Whether units reach the runtime's thread-local variables directly. The function gives the same answer
        // each time in one process, so this is what the loader went by.
        EcoJITOptions used;
        used.linker = program->linked->engine->jit().linker();
        std::string reason;
        if (jit::decideHostTls(used, &reason))
            llvm::errs() << "eco-run: TLS fast paths: on\n";
        else
            llvm::errs() << "eco-run: TLS fast paths: off (" << reason << ")\n";
    }

    const int status = runPreparedProgram(*program, o, stats.get());
    (void)program.release();   // never destroyed: compile threads and exit handlers use it
    (void)stats.release();     // the same
    gReturnedStatus.store(status);
#if defined(_WIN32)
    eco_terminate_process(status);   // returning could hang in `exit`, as `eco_terminate_process` explains
#endif
    return status;
}

} // namespace eco::run

namespace eco::run::cache {

// Defined here and not with the rest of the class, so that the cache's library need not link the lowering
// statistics.
void Cache::recordInto(LoweringStats &stats) const {
    const Counters c = counters();
    stats.recordTotal("  cache store (background)", std::chrono::microseconds(c.storeMicros),
                      c.stored);
    stats.recordTotal("  cache evict (background)", std::chrono::microseconds(c.evictMicros),
                      c.evicted);
}

} // namespace eco::run::cache
