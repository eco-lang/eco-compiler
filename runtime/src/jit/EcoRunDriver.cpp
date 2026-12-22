//===- EcoRunDriver.cpp - The eco-run host ----------------------------------===//
//
// eco-run prepares a whole-program eco MLIR file on sub-plan 05's lazy engine and runs it
// (plans/eco-run-jit-07-host-binary.md). This file holds only what eco-run has and the shared
// loader must not: the command line, the version text, the heap configuration check, the mode
// and platform rule, the program hooks, the ready file, the lowering report at exit, the
// mapping of every failure to status 125 (SYS_009 EcoRunHostContract), and the tooling switches
// and crash reporter of plans/eco-run-jit-15-tooling-and-release.md (SYS_011 EcoRunCrashReport).
//
//===----------------------------------------------------------------------===//
#include "EcoRunDriver.h"

#include "EcoBackend.h"          // eco::ecoTargetIdentity (13)
#include "EcoRunBuildId.h"       // eco::run::buildId (13)
#include "EcoRunCache.h"         // eco::run::cache (13)
#include "EcoUnitLoweringKey.h"  // eco::jit::appendObjectLoweringKey (13)

#include "EcoJITLink.h"          // eco::jit::jitLinkerName (11)
#include "EcoJitTls.h"           // eco::jit::decideHostTls (12)
#include "EcoJITTypes.h"         // eco::jit::SpeculatePolicy, parseSpeculatePolicy (06)
#include "EcoJitResolver.h"      // eco::jit::onCompileThread (05)
#include "EcoLazyEngine.h"       // eco::jit::currentLoweringFunction, absorbSpeculativeFatal
#include "EcoNativeDriver.h"     // eco::initializeLLVMNativeTarget
#include "EcoObjectLowering.h"   // eco::LoweringError, eco::LoweringStage (05)
#include "EcoProgramLoader.h"    // eco::jit::loadProgram, LoadOptions, LinkedProgram (05)
#include "EcoSpeculation.h"      // eco::jit::kDefaultSpeculatePolicy (06)
#include "EcoTiering.h"          // eco::jit::TierPolicy, resolveTierHotNs (tiering 05)
#ifdef ECO_RUN_TIER_TESTING
#include "EcoTierTesting.h"      // the test host's switches and checks (tiering 06)
#endif
#include "EcoUnitLowering.h"     // eco::unitCodegenOptions (05)
#include "EcoUnitScheduler.h"    // eco::jit::LazyTotals, kDefaultJitThreadsCap (05)
#include "JitCrashReport.h"      // eco::run::installCrashReporter, ... (15)
#include "JitTooling.h"          // eco::run::ToolingOptions, makeCodeMapListener (15)
#include "LoweringStats.h"
#include "allocator/Allocator.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/ProgramStart.hpp"
#include "platform/SignalReserve.hpp"   // eco_signal_reserve (SYS_013)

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
void eco_register_all_effect_managers();   // elm-kernel/src/KernelExports.h
void Eco_Kernel_register_all_gc_roots();   // eco-kernel/src/eco-kernel/MVarExports.cpp
}

namespace eco::run {
namespace {
using Clock = LoweringStats::Clock;

// The ECO_RUN_* tooling switches (plans/eco-run-jit-15-tooling-and-release.md, D1), read once in
// runTool after the command line.
ToolingOptions gTooling;
// The code-map listener every object of the run passes (D2). Never deleted: the crash handler may
// read the map until the process ends.
jit::JitObjectListener *gCodeMap = nullptr;
// The status runTool returned, which the process then exits with; -1 until it returned.
std::atomic<int> gReturnedStatus{-1};

// Returns `d` in whole milliseconds.
long long millis(Clock::duration d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}

/**
 * What the hooks, the exit report and the failure paths share. eco-run runs one program per
 * process. Allocated once and never freed, so that a compile thread or an atexit handler can use
 * it while the process exits.
 */
struct HostState {
    PreparedProgram *program = nullptr;
    LoweringStats *stats = nullptr;          // null without a report
    std::string readyFile;                   // empty without --ready-file
    bool verbose = false;
    std::atomic<bool> readyWritten{false};   // beforeMain wrote the ready file, not yet marked failed
    std::atomic<bool> mainEntered{false};    // callMain called the guest's main
    std::atomic<bool> finished{false};       // finishRun ran
    std::atomic<bool> failing{false};        // a failure is being reported (one reporter)
    bool tierRan = false;                    // finishRun: tiering was running at main
    bool skipFinish = false;                 // test host only: leave the engine running at exit
    bool cacheSettle = false;                // test host only: wait for the cache's stores at exit
    bool runProfFlush = false;               // test host only: a last run-profile snapshot, written
    bool runProfileGiven = false;            // ECO_RUN_KEEP_PROFILE was set (the verbose reason)
    jit::LazyTotals atMain{};                // the engine's totals when main was reached
    std::string error;                       // the reason a hook failed
};

// Returns the process's one HostState.
HostState &host() {
    static HostState *state = new HostState;
    return *state;
}

// Returns `text` on one line: newlines become "; ", trailing ones are dropped.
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

// Rewrites the ready file to "failed\n" if beforeMain wrote it, so that a 125 after the guest
// started looks like every other failure eco-run detects: status 125 and no "ready\n" file
// (M33g, M35c). Only if the rewrite fails is the file deleted.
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

// Ends the process with 125 without atexit handlers, after flushing every stdio stream (sub-plan
// 05 Design 14: _Exit does not flush, and guest output must not be lost).
[[noreturn]] void exitHostFailure() {
    std::cout.flush();
    std::fflush(nullptr);
    std::_Exit(kHostFailureStatus);
}

// Lets only the first failing thread report: any later one (a second compile thread failing at
// the same time) waits here until the first ends the process. A thread that fails again while it
// reports ends the process at once.
void claimReporter() {
    thread_local bool reporting = false;
    if (reporting)
        exitHostFailure();
    if (host().failing.exchange(true))
        for (;;)
            std::this_thread::sleep_for(std::chrono::hours(1));
    reporting = true;
}

// A unit failed to lower or link after prepareProgram returned, or LLVM reported a fatal error
// while one was being lowered on demand, at start-up or eagerly (M33g). Runs on the compile
// thread, the mutator parked. Speculative jobs never get here (06 Design 8).
[[noreturn]] void failUnit(llvm::StringRef function, llvm::StringRef error) {
    claimReporter();
    markReadyFileFailed();
    // One string, one write on the unbuffered stderr.
    llvm::errs() << ("eco-run: cannot lower or link " + function.str() + ": " + oneLine(error) +
                     "\n");
    exitHostFailure();
}

// LLVM's fatal-error and bad-alloc handler for the whole run. Never returns.
void fatalLlvmError(void *, const char *reason, bool) {
    // An LLVM output stream with a write error left pending reports it when it is destroyed. The
    // jitdump writer's stream is a static of LLVM's, destroyed at exit, so a jitdump file that hit
    // RLIMIT_FSIZE or a full disk would end the process with 125 after the guest finished (review
    // round 2026-12-17, R7). Once the run finished that is a warning, and the process keeps the
    // status it is exiting with (SYS_009): runTool's, or the code the guest exited with. Written
    // with stdio: llvm::errs() may already be destroyed here.
    if (host().finished.load() && llvm::StringRef(reason).starts_with("IO failure on output stream")) {
        const std::string line = std::string("eco-run: warning: ") +
                                 (gTooling.jitdump ? "ECO_RUN_JITDUMP: " : "") + oneLine(reason) +
                                 (gTooling.jitdump ? " (the jitdump file is incomplete)\n" : "\n");
        std::fputs(line.c_str(), stderr);
        const int returned = gReturnedStatus.load();
        std::fflush(nullptr);
        std::_Exit(returned >= 0 ? returned : eco_get_exit_code());
    }
    // Sub-plan 06 Design 8: on a compile thread running a speculative job this marks the unit,
    // parks the thread for ever and never returns; the unit is lowered again on its first call.
    // Sub-plan 15 D6 step 7b: a crash report then lists the parked thread. It returns on any
    // other thread.
    parkSpeculativeFatal(gTooling, reason);
    const llvm::StringRef function = jit::currentLoweringFunction();
    if (!function.empty())
        failUnit(function, std::string("LLVM error: ") + reason);
    claimReporter();
    markReadyFileFailed();
    llvm::errs() << ("eco-run: LLVM error: " + oneLine(reason) + "\n");
    exitHostFailure();
}

// Parses a whole decimal string in [0, max] into `out`; false otherwise.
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

// ========== Program hooks (02's eco::ProgramHooks) ==========

bool installStackMap(void *) {
    // The program thread's stack and alternate signal stack (D6), before __eco_init_globals runs
    // the program's first code: a crash or a stack overflow there is reported in full (review
    // round 2026-12-17, R2). 02 calls this hook on the program thread right before initGlobals.
    if (gTooling.crashReport)
        prepareCrashReporterThread(CrashThreadKind::Program);
    HostState &h = host();
    // Every unit linked so far added its stack-map section before prepareProgram returned
    // (M33f); later units add theirs before any of their code can run. Nothing to install: ask
    // the engine whether every section verifies (it runs a serialising instruction too).
    if (h.program->linked->stackMapsComplete())
        return true;
    h.error = "invalid stack map";
    return false;
}

bool beforeMain(void *) {
    HostState &h = host();
    PreparedProgram &p = *h.program;
    // No echoSessionErrors: 05's failure texts carry the session errors (03 open question 3).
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
    // Last: 05's split of the totals at main; 06 starts speculation here, and the engine starts
    // its hot source on this thread (SYS_014).
    p.linked->engine->markMainStarted();
    // The load resolved tiering on, and the hot source could not start after all: the run goes
    // on without it.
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

bool callMain(void *, int64_t *mainValue) {
    HostState &h = host();
    h.mainEntered.store(true);
    *mainValue = h.program->entry();
    return true;
}

// Runs on the program thread after the guest's main returned (02 calls it after callMain).
void afterMain(void *) {
    if (gTooling.crashReport)
        forgetCrashReporterThread();
}

// The lazy engine's compile-thread hooks (05 calls them, CompileThreadHooks): register each
// compile thread's stack with the crash reporter and name the unit it lowers (D6).
jit::CompileThreadHooks crashReporterHooks() {
    jit::CompileThreadHooks hooks;
    hooks.threadStarted = [] { prepareCrashReporterThread(CrashThreadKind::Compile); };
    hooks.threadEnding = [] { forgetCrashReporterThread(); };
    // 06 sets currentLoweringReason() before it calls unitBegins; the crash handler never reads a
    // thread_local, so the kind is copied into the thread's slot here.
    hooks.unitBegins = [](const char *rootFunction) {
        noteCrashReporterLowering(rootFunction, crashLoweringKindFor(jit::currentLoweringReason()));
    };
    hooks.unitEnds = [] { noteCrashReporterLowering(nullptr); };
    return hooks;
}

// Prints D1's warning for a tooling switch this engine cannot honour: jitdump and debugger
// registration need the JITLink linker on Linux. Printed once per switch, always.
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

// Every exit path after runProgram started: quiets the engine, then prints the report once if
// the guest's main was entered. Called after runProgram returns and from atExit.
void finishRun() {
    HostState &h = host();
    // finishForExit waits for the compile threads' work, so it must never run on one (06 review
    // S4): the late-failure and fatal-error paths end by _Exit, and no compile thread calls exit.
    if (jit::onCompileThread()) {
        llvm::errs() << "eco-run: internal error: the exit path ran on a compile thread\n";
        exitHostFailure();
    }
    if (!h.program || h.finished.exchange(true))
        return;
    jit::LinkedProgram &linked = *h.program->linked;
#ifdef ECO_RUN_TIER_TESTING
    // ECO_RUN_TIER_TEST_HOLD=lower-no-finish: the control of the exit tests. The engine is not
    // quieted, so the held tier job is in flight when the exit checker runs.
    if (h.skipFinish)
        return;
#endif
#ifdef ECO_RUN_TIER_TESTING
    // ECO_RUN_TIER_TEST_CACHE_SETTLE=1 (tiering 12): the program-item serialiser and the cache's
    // writer finish their stores before the exit stops them, so a later run of a test finds them.
    // Shipped hosts never wait for the cache (JITC_003).
    // ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1 (JitRunProfile, Design 5): a last snapshot (settle 0),
    // written before the exit; at most 2 s.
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
    linked.finishForExit();   // 05 (N5): nothing in flight, speculation and tier work stopped
    h.tierRan = linked.lazyTotals().tierPolicy != 0;   // tiering was running at main
#ifdef ECO_RUN_TIER_TESTING
    // The per-program check of the forced legs: tier-1 code really ran.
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
    if (h.verbose) {   // sub-plan 15 (index 3.2): how much of the code slab the run used
        EcoJIT &j = linked.engine->jit();
        const auto [lo, hi] = j.codeSlabRange();
        llvm::errs() << "eco-run: JIT code slab: " << (hi - lo) - j.codeSlab().freeBytes() << " of "
                     << (hi - lo) << " bytes, " << j.stackMapSectionCount()
                     << " stack map sections\n";
    }
    // Sub-plan 13: the cache's writer and prefetch stop at their next check; pending writes are
    // dropped, never awaited (JITC_003). Nothing here waits for them.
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
        // 01 "The lowering report" item 4 (all 16 rows are required) and 06 Design 13 (five).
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
        // Tiering 05: whether hot detection ran, and what it sampled.
        s.recordTotal("eco-run: tiering", zero, h.tierRan ? 1 : 0);
        s.recordTotal("eco-run: tier samples", ns(t.tierSampledNs), t.tierSamples);
        // Tiering 06: the units lowered again and published, those left at tier 0, the exit.
        s.recordTotal("eco-run: tier-up units", ns(t.tierNs), t.tierPublished);
        s.recordTotal("eco-run: tier-up units abandoned", zero, t.tierAbandoned);
        s.recordTotal("eco-run: tier exit wait", ns(t.tierExitWaitNs), t.tierExitWaitNs ? 1 : 0);
        // The run profile (JitRunProfile, Design 11): rows only when the run has one.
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
        if (const uint64_t k = uint64_t(t.specFailed) + t.specFatal; k > 0)   // sub-plan 06
            llvm::errs() << "eco-run: speculative lowering failed for " << k
                         << " units (lowered on first call)\n";
        if (h.tierRan) {   // tiering 05 and 06
            if (const jit::EitherSource *either = linked.engine->eitherSource())   // CGEN_108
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
            if (t.tierLookups || t.tierParked)   // U21: before the tier facts were prepared
                llvm::errs() << "eco-run: tier: before the facts: " << t.tierLookups << " lookups, "
                             << t.tierLookupHits << " found, " << t.tierParked << " parked ("
                             << llvm::format("%.3f", (double)t.tierParkedMaxNs / 1e9) << " s longest, "
                             << llvm::format("%.3f", (double)t.tierParkedNs / 1e9) << " s in all)\n";
            if (linked.engine->tierSwap() != jit::TierSwap::Off)   // CGEN_109, CGEN_110
                llvm::errs() << "eco-run: tier: swap " << jit::tierSwapName(linked.engine->tierSwap())
                             << ": " << t.tierSwapSites << " sites in " << t.tierSwapUnits
                             << " units, " << t.tierSwapArmed << " units armed, "
                             << t.tierSwapRefused << " not armed, " << t.tierSwaps
                             << " transfers\n";
            if (jit::tierSwapLazy(linked.engine->tierSwap()))   // CGEN_110, HEAP_108
                llvm::errs() << "eco-run: tier: loop entries: " << t.tierLoopWanted << " wanted, "
                             << t.tierLoopRequested << " requested, " << t.tierLoopLowered << " lowered, "
                             << t.tierLoopArmed << " armed, " << t.tierLoopRefused << " refused, "
                             << t.tierLoopFailed << " failed, " << t.tierLoopCancelled + t.tierLoopAbandoned
                             << " dropped, " << llvm::format("%.3f", (double)t.tierLoopNs / 1e9)
                             << " s lowering and linking, " << t.tierLoopTextBytes << " bytes of code\n";
            if (linked.engine->profileArena()) {   // CGEN_112, CGEN_113: only with a profile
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
                // U21 (JITC_001): tier-1 objects found through the manifest's recorded feedback.
                llvm::errs() << "eco-run: tier: feedback fallback "
                             << (linked.engine->tierFeedbackFallback() ? "on" : "off") << ": "
                             << ps.fallbackHits << " hits of " << ps.fallbackLookups << " lookups\n";
            }
        }
        if (unitCache) {   // sub-plan 13, Design 11
            const cache::Counters c = unitCache->counters();
            llvm::errs() << "eco-run: cache: " << c.hits << " hits (" << c.speculativeHits
                         << " speculative, " << c.tierHits << " tier), " << c.misses << " misses, " << c.stored << " stored, "
                         << c.storeFailed << " store failures, " << cachePending
                         << " not stored at exit, " << c.loadFailed << " load failures\n";
            if (linked.manifest)   // tiering 12, A4
                llvm::errs() << "eco-run: cache: manifest: " << linked.manifest->hits() << " hits, "
                             << linked.manifest->misses() << " misses ("
                             << linked.manifest->reused.load() << " keys reused, "
                             << linked.manifest->keysChecked.load() << " checked, "
                             << linked.manifest->keysDiffer.load() << " differ), "
                             << linked.manifest->size() << " entries\n";
            if (const jit::ProgramModuleLoad *ml = linked.engine->moduleLoad())   // tiering 12, A5
                llvm::errs() << "eco-run: cache: program module: " << ml->stateName() << " in the background ("
                             << llvm::format("%.3f", std::chrono::duration<double>(ml->loadTime()).count())
                             << " s), " << ml->waits() << " waits, "
                             << llvm::format("%.3f", std::chrono::duration<double>(ml->waitTime()).count())
                             << " s waiting\n";
            if (linked.programStore)   // tiering 12: what the serialiser had not handed over
                llvm::errs() << "eco-run: cache: program: " << linked.programItemsNotStored << " of "
                             << linked.programStore->wanted() << " items not stored at exit"
                             << (linked.programStore->parked() ? " (serialiser parked)" : "") << "\n";
            // The run profile (JitRunProfile, Design 11).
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

// The atexit handler: a guest that calls exit ends here (registered after the GC statistics'
// handler, so it runs before it).
void atExit() { finishRun(); }

// Returns the name of a ProgramStatus.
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

// Prints the "eco-run: " line for an error of loadProgram (plan, "Exit status").
void reportPrepareError(const Options &o, llvm::Error err) {
    llvm::handleAllErrors(
        std::move(err),
        [&](const LoweringError &e) {
            switch (e.stage()) {
            case LoweringStage::Parse:   // MLIR's diagnostics are already on stderr
                llvm::errs() << ("eco-run: cannot load " + o.inputPath + "\n");
                break;
            case LoweringStage::Pipeline:   // pass diagnostics are already on stderr
                llvm::errs() << (e.text().empty()
                                     ? std::string("eco-run: lowering failed\n")
                                     : "eco-run: lowering failed: " + oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Plan:   // for example a malformed ECO_JIT_UNIT_MAX_OPS (05)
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

// Prints the --verbose line of sub-plan 06's speculation policy as the engine resolved it.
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

// Prints the --verbose line of tiering as the load resolved it: hot units are lowered again at
// kTierUpLevel on <k> threads (HEAP_106), or the reason tiering is off.
void printTierLine(const PreparedProgram &p) {
    if (p.linked->tier == jit::TierPolicy::On && p.linked->engine->eitherSource())
        // A test host's either detector (CGEN_108).
        llvm::errs() << "eco-run: tier: on (to -O" << jit::kTierUpLevel << ", "
                     << p.linked->tierThreads << " threads, "
                     << jit::tierDetectName(p.linked->engine->tierDetect()) << ", hot "
                     << llvm::format("%g", (double)p.linked->engine->tierHotNs() / 1e6)
                     << " ms or " << p.linked->engine->tierHotCalls() << " calls"
                     << ", swap " << jit::tierSwapName(p.linked->engine->tierSwap()) << ")\n";
    else if (p.linked->tier == jit::TierPolicy::On &&
             p.linked->engine->tierDetect() != jit::TierDetect::Sample) {
        // A counting detector (CGEN_108): count-loops is the default of every host. Theta
        // (ECO_RUN_TIER_HOT_MS) plays no part unless it is 0, which forces every unit.
        llvm::errs() << "eco-run: tier: on (to -O" << jit::kTierUpLevel << ", "
                     << p.linked->tierThreads << " threads, "
                     << jit::tierDetectName(p.linked->engine->tierDetect()) << ", hot "
                     << p.linked->engine->tierHotCalls() << " calls"
                     << (p.linked->engine->tierHotNs() == 0 ? ", forced" : "")
                     << ", swap " << jit::tierSwapName(p.linked->engine->tierSwap()) << ")\n";
        // There is no threshold option under counting (plans/eco-run-tiering-10-switch-on.md):
        // say so rather than let a value pass silently.
        if (const char *v = std::getenv("ECO_RUN_TIER_HOT_MS"); v && p.linked->engine->tierHotNs() != 0)
            llvm::errs() << "eco-run: tier: ECO_RUN_TIER_HOT_MS=" << v
                         << " ignored (units are hot by count; only 0 has a meaning)\n";
    } else if (p.linked->tier == jit::TierPolicy::On)
        // A test host's sampler alone (SYS_014).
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
    // 05's platform rule (M33c): empty on Linux x86-64; "platform" on macOS arm64 until 05's Mac
    // step passes, on Windows in this series, and on any other CPU. 05's loader applies the same
    // rule by itself; eco-run asks only to name the reason in --verbose.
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
        // `eco`'s --optimize; the later of it and -O<n> wins. eco-run cannot change the
        // front-end mode (its input is built) and cannot see Debug uses, so it refuses nothing.
        // The level it gives is chosen by `chooseRunLevel`: -O0 with tiering, else -O2.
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
            if (name == "--speculate") {   // sub-plan 06's policies
                jit::SpeculatePolicy p;
                if (!jit::parseSpeculatePolicy(v, p)) {
                    error = "--speculate expects off, plan or refs, not '" + v + "'";
                    return false;
                }
                o.speculate = v;
                continue;
            }
            if (name == "--tier") {   // tiering 05; the later occurrence wins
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
    // Applied by 05's loader (06 Design 11); checked here so the message reaches the user as is.
    if (const char *v = std::getenv("ECO_RUN_SPECULATE")) {
        jit::SpeculatePolicy p;
        if (!jit::parseSpeculatePolicy(v, p)) {
            error = std::string("ECO_RUN_SPECULATE: expected off, plan or refs, got '") + v + "'";
            return false;
        }
    }
    // Tiering 05: the same for ECO_RUN_TIER and ECO_RUN_TIER_HOT_MS, through the functions the
    // loader resolves them with.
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
    // Loop swapping (user ruling U13): ECO_RUN_TIER_SWAP=off|lazy, checked before any work.
    {
        jit::TierSwap swap;
        if (!jit::resolveProductTierSwap(swap, error))
            return false;
    }
    // The tier-0 target profile and its arms (user ruling U20): ECO_RUN_TIER_PROFILE=off|on,
    // checked before any work.
    {
        bool profile;
        if (!jit::resolveProductTierProfile(profile, error))
            return false;
    }
    // The run profile (JitRunProfile): ECO_RUN_KEEP_PROFILE=off|record|on, default on; a bad
    // value fails before any work.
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
    s += "  ECO_JIT_UNIT_MAX_OPS=<n>    unit size cap in ops; 0 = one function per unit\n";
    s += "  ECO_JIT_LINKER=<l>          jitlink|rtdyld (JITLink is the Linux x86-64 default)\n";
    s += "  ECO_JIT_TLS=0               JIT units call for the TLS words instead of inlining\n";
    s += "  ECO_RUN_CODE_SLAB_MB=<n>    size of the JIT code slab, default 1536, at most 2048\n";
    s += "  ECO_RUN_UNIT_LOG=<prefix>   write the unit plan and timeline to <prefix>.*.csv (with\n";
    s += "                              tiering on also <prefix>.hot.csv, the count per unit)\n";
    s += "  ECO_RUN_CACHE=0             same as --no-cache\n";
    s += "  ECO_RUN_CACHE_MAX_SIZE=<n>  cache cap per directory, <n>[K|M|G], default 1G\n";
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

// Opens the object cache the command line asks for (plans/eco-run-jit-13-warm-start-cache.md,
// Design 6), or returns null: with --no-cache, ECO_RUN_CACHE=0 or no --cache-dir, and whenever
// the cache cannot be used safely (no build ID, a diagnostic variable, a directory that is not
// private or is on a network file system, ...). Never fails the run.
std::unique_ptr<cache::Cache> openUnitCache(const Options &o, const jit::LoadOptions &lo) {
    cache::Config cfg = cache::resolveConfig(o.cacheDir, o.noCache);
    cfg.verbose = o.verbose;
    // JitRunProfile: unset means the default mode (`on`, OD2).
    (void)cache::parseRunProfileMode(o.runProfile.empty() ? cache::kRunProfileDefaultMode : o.runProfile,
                                     cfg.profileMode);
    // The profile id's input path (Design 3): not under `eco run`, whose input is a per-process
    // file (eco-run-<Root>-<pid>.mlir, deleted once read): its id is the record's (02.0 Notes).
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
        // The function loadProgram calls; an error here is loadProgram's error too, which it
        // reports itself, so the cache only turns off.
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
        (void)jit::parseTierPolicy(o.tier, requested);   // validated by the parser
    const bool undecided = requested == jit::TierPolicy::Default && !in.probes.environment;
    // A run with no -O<n> is in one of eco's two modes (dev, or optimized under --optimize), and
    // both tier by default (user ruling U8); a run at an explicit level has this host's default.
    const bool modeLevel = o.optimize || !o.levelGiven;
    if (undecided && (modeLevel || jit::kDefaultTierPolicy == jit::TierPolicy::On))
        requested = jit::TierPolicy::On;
    // In a mode the question is asked for base level 0: the level follows the answer.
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
        // Untiered, dev mode is -O0 throughout and optimized mode -O2 throughout.
        r.baseLevel = o.optimize && r.tier != jit::TierPolicy::On ? 2 : 0;
        r.loaderTier = r.tier;
    } else {
        r.baseLevel = o.optLevel;
        // The loader resolves the same request again and names the same reason; a pre-flight
        // refusal is the one answer it cannot find by itself.
        r.loaderTier = r.tier == jit::TierPolicy::Off && requested == jit::TierPolicy::On &&
                               r.why == jit::TierOff::CoreSync
                           ? jit::TierPolicy::Off
                           : requested;
    }
    return r;
}

namespace {
// The first two --verbose lines of a run: the input and the base level `chooseRunLevel` gave
// it, then whether units are lowered lazily.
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
    eco::initializeLLVMNativeTarget();   // idempotent
    std::unique_ptr<llvm::MemoryBuffer> input;
    {
        std::optional<LoweringStats::Scope> scope, read;
        if (stats) {
            // Start-up rows (tiering 12, S0): everything before the input is read, as one span.
            stats->record("start: before parse", Clock::now() - LoweringStats::processEpoch());
            scope.emplace(*stats, "MLIR parse + verify");
            read.emplace(*stats, "  start: read input");
        }
        // IsVolatile: read into private memory, never mapped, so the bytes stay valid after the
        // file is deleted or changed (M5).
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
    lo.verbose = o.verbose;   // 05 prints "eco-run: pinned units: <k>" with it
    lo.stats = stats;
    lo.lateFailure = [](llvm::StringRef function, llvm::StringRef error) {
        failUnit(function, error);
    };
    lo.epochMonotonicNs = static_cast<uint64_t>(   // the unit log's epoch (05 Design 18)
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            LoweringStats::processEpoch().time_since_epoch())
            .count());
    if (!o.speculate.empty())
        (void)jit::parseSpeculatePolicy(o.speculate, lo.speculate);   // validated by the parser
    if (o.tierHotMs)
        lo.tierHotNs = *o.tierHotMs * 1'000'000ull;
    // Loop swapping (user ruling U13, CGEN_110, HEAP_108): lazy loop entries in every tiered run
    // unless ECO_RUN_TIER_SWAP=off (validated by the parser). It does nothing when the run does
    // not tier or its base level is not 0. A test host's ECO_RUN_TIER_TEST_SWAP overrides it below.
    {
        std::string error;
        (void)jit::resolveProductTierSwap(lo.tierSwap, error);
    }
    // The tier-0 target profile and the guarded arms of tier 1 (user ruling U20, CGEN_112,
    // CGEN_113): in every tiered run at base level 0 unless ECO_RUN_TIER_PROFILE=off (validated
    // by the parser). It does nothing when the run does not tier or its base level is not 0. A
    // test host's ECO_RUN_TIER_TEST_PROFILE overrides it below.
    {
        std::string error;
        bool profile = false;
        (void)jit::resolveProductTierProfile(profile, error);
        lo.tierProfile = profile ? eco::UnitProfiling::Targets : eco::UnitProfiling::None;
    }
    // The run profile (JitRunProfile): the mode (unset: `on`, OD2), and the techniques the product
    // keeps (LB and SD; a test host's ECO_RUN_TIER_TEST_RUNPROF chooses below).
    (void)cache::parseRunProfileMode(o.runProfile.empty() ? cache::kRunProfileDefaultMode : o.runProfile,
                                     lo.runProfile);   // checked by the parser
    lo.runProfileUse = cache::kRunProfileKeptUse;
    host().runProfileGiven = !o.runProfile.empty();
#ifdef ECO_RUN_TIER_TESTING
    // This driver is the test host's (eco-run-tiertest): the test variables, and the check at
    // exit that no tier work is in flight, registered before the program is loaded.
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
    // The base level and the tier policy, before the load (tiering 10, user ruling U8): a run
    // with no -O<n> tiers from -O0; when it cannot, dev mode stays at -O0 and --optimize is -O2
    // throughout. The probes are those of the run's detector (a test host may have chosen
    // another above).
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
    // Tiering 12, A1: the program key of this input, when the cache and its program level are on.
    if (unitCache && unitCache->programEnabled()) {
        std::optional<LoweringStats::Scope> scope;
        if (stats)
            scope.emplace(*stats, "start: program key");
        const llvm::StringRef bytes = input->getBuffer();
        const jit::Digest digest = llvm::BLAKE3::hash(
            llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
        lo.programKey = cache::computeProgramKey(unitCache->engineKey(), digest, bytes.size());
        lo.programCache = unitCache.get();
    }
    // Sub-plan 15: every object of the run passes the code map (D2), before the stub block and
    // the data unit exist: the stub object (announceObject), the data unit, each unit lowered
    // fresh, ahead (06) or loaded from the cache (13), as it links. Neither the listener nor the
    // plugins below change an object or how it links, so the cache key does not see them.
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
    // Before loadProgram starts the compile threads (D6).
    if (gTooling.crashReport)
        lo.compileThreadHooks = crashReporterHooks();
    llvm::Expected<jit::LinkedProgram> linked = jit::loadProgram(std::move(input), lo);
    if (!linked) {
        reportPrepareError(o, linked.takeError());
        return nullptr;
    }
    auto p = std::make_unique<PreparedProgram>();
    p->linked = std::make_unique<jit::LinkedProgram>(std::move(*linked));
    // The reason this driver found before the load (in either mode the loader was told "off"
    // and would name the flag).
    if (level.tier == jit::TierPolicy::Off && p->linked->tier == jit::TierPolicy::Off)
        p->linked->tierOff = level.why;
    p->entry = p->linked->entry;
    p->initGlobals = p->linked->initGlobals;
    p->lazy = p->linked->lazy;
    p->compileThreads = p->linked->compileThreads;
    p->cache = unitCache.release();   // like the engine, it lives until the process ends
    p->preparedAt = Clock::now();
    return p;
}

int runPreparedProgram(PreparedProgram &program, const Options &o, LoweringStats *stats) {
    std::vector<const char *> argv;
    argv.push_back(o.programName.c_str());
    for (const std::string &a : o.guestArgs)
        argv.push_back(a.c_str());
    eco_set_guest_argv(static_cast<int>(argv.size()), argv.data());   // 02 copies it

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
    // newThread and honourExitMajorGc keep their defaults (true): 02 item 5.

    eco::installExitStatistics();
    // Sub-plan 15 D6 stage 2: installExitStatistics replaced the crash reporter's handlers with
    // the GC-statistics handler where the build has one; reinstall the reporter, chaining to it.
    if (gTooling.crashReport)
        rearmCrashReporter();
    markGuestStarted();
    std::atexit(&atExit);   // after the statistics handler, so it runs before it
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
    eco::initProgramProcess();   // first, before any output (02 item 1)
    // SYS_013, SYS_014: eco-run keeps the sample signal for itself whether this run tiers or
    // not, so what a guest can subscribe never depends on a switch. A failure (somebody handles
    // the signal already) shows when tiering is resolved: off, reason timer.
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

    // Sub-plan 15: the tooling switches, and the crash reporter's first stage (D6).
    gTooling = ToolingOptions::fromEnvironment();
    if (gTooling.crashReport)
        installCrashReporter(o.programName.c_str());

    try {   // 02 item 7: the same throw Allocator::initialize would make on the program thread
        uint32_t jitter = 0;
        (void)Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    } catch (const std::exception &e) {
        llvm::errs() << (std::string("eco-run: invalid heap configuration: ") + e.what() + "\n");
        return kHostFailureStatus;
    }

    // Units are lowered until the process ends, so LLVM's fatal errors are eco-run's for the
    // whole run (plan, "Exit status"). Never removed.
    llvm::install_fatal_error_handler(&fatalLlvmError);
    llvm::install_bad_alloc_error_handler(&fatalLlvmError);

    const EagerReason eager = eagerReason(o);
    std::unique_ptr<LoweringStats> stats;
    if (o.reportLowering)
        stats = std::make_unique<LoweringStats>();
    const auto t0 = Clock::now();
    std::unique_ptr<PreparedProgram> program = prepareProgram(o, stats.get());
    if (!program) {
        (void)stats.release();   // compile threads that ran may still hold it
        return kHostFailureStatus;
    }
    if (o.verbose) {
        llvm::errs() << "eco-run: prepared " << o.inputPath << " in " << millis(Clock::now() - t0)
                     << " ms, " << program->compileThreads << " compile threads\n";
        printSpeculateLine(eager, *program);
        printTierLine(*program);
        // Sub-plan 11: the linker the engine links with (ECO_JIT_LINKER, or the default).
        llvm::errs() << "eco-run: JIT linker: "
                     << jit::jitLinkerName(program->linked->engine->jit().linker()) << "\n";
        // Sub-plan 12: whether the units read the TLS words inline (CGEN_104).
        // decideHostTls is deterministic within a process, so this is the
        // answer loadProgram acted on.
        EcoJITOptions used;
        used.linker = program->linked->engine->jit().linker();
        std::string reason;
        if (jit::decideHostTls(used, &reason))
            llvm::errs() << "eco-run: TLS fast paths: on\n";
        else
            llvm::errs() << "eco-run: TLS fast paths: off (" << reason << ")\n";
    }

    const int status = runPreparedProgram(*program, o, stats.get());
    (void)program.release();   // JIT code, module and input stay valid until the process ends
    (void)stats.release();     // compile threads may hold it until the process ends
    gReturnedStatus.store(status);
#if defined(_WIN32)
    eco_terminate_process(status);   // as eco_entry.cpp does; 02 item 6
#endif
    return status;
}

} // namespace eco::run

namespace eco::run::cache {

// Declared in EcoRunCache.h; defined here, where the lowering statistics are linked, so the cache
// library stays free of codegen. The writer itself never records (Design 11).
void Cache::recordInto(LoweringStats &stats) const {
    const Counters c = counters();
    stats.recordTotal("  cache store (background)", std::chrono::microseconds(c.storeMicros),
                      c.stored);
    stats.recordTotal("  cache evict (background)", std::chrono::microseconds(c.evictMicros),
                      c.evicted);
}

} // namespace eco::run::cache
