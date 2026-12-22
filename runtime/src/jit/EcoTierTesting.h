//===- EcoTierTesting.h - The test hosts' tiering switches ----------------===//
//
// What only the test hosts of eco-run's tiering do
// (plans/eco-run-tiering-06-tier-scheduler.md, Design 10): they read the
// ECO_RUN_TIER_TEST_* variables into the plain `LoadOptions` fields no
// shipped host sets, check after a run that tier-1 code really ran, and check
// at process exit that no tier work is still in flight.
//
// The hosts are those compiled with ECO_RUN_TIER_TESTING: `eco-run-tiertest`'s
// driver library, `EcoRunner` and `ecoc` (none of them is installed), and the
// test sources that test this header (JitTierTestEnvTest.cpp, JitRunProfTest.cpp). The engine is the same library in
// every host and knows nothing of the macro.
//
// Every function is `inline`: the copies in several translation units are one
// definition.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TIER_TESTING_H
#define ECO_JIT_TIER_TESTING_H

#ifndef ECO_RUN_TIER_TESTING
#error "EcoTierTesting.h is for the test hosts of tiering only (compile with ECO_RUN_TIER_TESTING=1)"
#endif

#include "EcoProgramLoader.h"
#include "EcoTiering.h"
#include "EcoUnitScheduler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace eco::jit {

// How long ECO_RUN_TIER_TEST_DRAIN=1 lets `finishForExit` wait for the tier
// queues.
inline constexpr std::chrono::seconds kTierTestDrainLimit{120};

/**
 * What `applyTierTestEnvironment` read, for the host's own use.
 */
struct TierTestEnvironment {
    bool any = false;          // one of the variables was set
    bool sync = false;         // ECO_RUN_TIER_TEST_SYNC=1
    bool drain = false;        // ECO_RUN_TIER_TEST_DRAIN=1
    bool hold = false;         // ECO_RUN_TIER_TEST_HOLD=lower or lower-no-finish
    bool skipFinish = false;   // ECO_RUN_TIER_TEST_HOLD=lower-no-finish: the host skips finishForExit
    bool cacheSettle = false;  // ECO_RUN_TIER_TEST_CACHE_SETTLE=1: the host waits for the cache's stores
    bool runProfFlush = false; // ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1: a last snapshot, written before exit
};

// Reads the test variables into `options`:
//
//   ECO_RUN_TIER_TEST_SELECT=half         every second eligible unit, from the first
//   ECO_RUN_TIER_TEST_SELECT=list:<file>  the units whose head's public name is a line of <file>
//   ECO_RUN_TIER_TEST_SYNC=1              sync mode (`LoadOptions::tierSync`)
//   ECO_RUN_TIER_TEST_DRAIN=1             `tierDrainLimit` = kTierTestDrainLimit
//   ECO_RUN_TIER_TEST_HOLD=lower|lower-no-finish   `tierHoldLower`
//   ECO_RUN_TIER_TEST_HOLD=extern-check   `externCheckHold` (tiering 12, B4)
//   ECO_RUN_TIER_TEST_HOLD=serialise|serialise-between|serialise-fatal   `programStoreHold`
//                                         (tiering 12, A3): the program-item serialiser held
//                                         inside the module item's write or after it until exit
//                                         is asked, or a bad-alloc report inside the write
//   ECO_RUN_TIER_TEST_HOLD=module-load|module-load-exit   `moduleLoadHold` (tiering 12, A5): the
//                                         background module load waits until main has started,
//                                         or until the run exits (it then never loads)
//   ECO_RUN_TIER_TEST_MODULE_LOAD=fail-parse   `moduleLoadFailParse` (tiering 12, R-B38)
//   ECO_RUN_TIER_TEST_CACHE_SETTLE=1      the host waits for the program-item serialiser and the
//                                         cache's writer before it exits (tiering 12)
//   ECO_RUN_TIER_TEST_DETECT=sample|count|count-loops|both|both-loops   `tierDetect` (CGEN_108)
//   ECO_RUN_TIER_TEST_HOT_CALLS=<n>       `tierHotCalls`, 1 to kTierHotCallsMax
//   ECO_RUN_TIER_TEST_COUNT_SCAN_MS=<n>   `tierCountScanNs`, 1 to 60000 ms
//   ECO_RUN_TIER_TEST_SWAP=off|check|on|only|lazy|lazy-check|lazy-only   `tierSwap` (CGEN_109,
//                                         CGEN_110); `only` and `lazy-only` need sync mode, and
//                                         `lazy-only` a counting detector (not `sample`);
//                                         overrides the product's ECO_RUN_TIER_SWAP (U13)
//   ECO_RUN_TIER_TEST_LOOP_AFTER=<n>      `tierLoopRequestAfter`, 1 to kTierLoopRequestAfterMax
//   ECO_RUN_TIER_TEST_SWAP_LOG=<file>     read by `tierTestCheck`: one line per program appended
//   ECO_RUN_TIER_TEST_STARTUP=eager|lazy  `startupEager` (tiering 12): eager is the start-up
//                                         before step 12, for the object-identity gate
//   ECO_RUN_TIER_TEST_PROFILE=off|targets `tierProfile` (CGEN_112, CGEN_113): overrides the
//                                         product's ECO_RUN_TIER_PROFILE (U20)
//   ECO_RUN_TIER_TEST_FALLBACK=off|on     `tierFeedbackFallback` (U21, JITC_001): off turns the
//                                         tier-1 lookup's fallback to the manifest's recorded
//                                         feedback off, for measurement
//   ECO_RUN_TIER_TEST_PROFILE_MIN=<n>     `tierProfileMin`, 0 to 2^32 (0: every named target
//                                         with a count is an arm)
//   ECO_RUN_TIER_TEST_RUNPROF=<lb,sd,pt|none>   `runProfileUse` (JitRunProfile,
//                                         plans/jit-runtime-opt-02-cached-profiles.md): the
//                                         techniques ECO_RUN_KEEP_PROFILE=on uses (pt is not built)
//   ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1     the host builds a last snapshot before exit and waits at
//                                         most 2 s for its write
//   ECO_RUN_TIER_TEST_RUNPROF_TRUST=1     `runProfileTrust`: every record of the own section is
//                                         predicted
//
// A selection and sync mode need forced mode (theta 0: `options.tierHotNs`,
// else ECO_RUN_TIER_HOT_MS). Returns false with a message in `error` for a
// bad value, a selection or sync without forced mode, or a list file that
// cannot be read. Unset variables change nothing.
inline bool applyTierTestEnvironment(LoadOptions &options, std::string &error,
                                     TierTestEnvironment *seen = nullptr) {
    TierTestEnvironment env;
    auto value = [](const char *name) -> std::string {
        const char *v = std::getenv(name);
        return v ? std::string(v) : std::string();
    };
    auto forced = [&](const char *name) {
        std::string hotError;
        if (resolveTierHotNs(options.tierHotNs, hotError) == 0 && hotError.empty())
            return true;
        error = std::string(name) + " needs forced mode (ECO_RUN_TIER_HOT_MS=0)";
        return false;
    };
    if (const std::string v = value("ECO_RUN_TIER_TEST_SELECT"); !v.empty()) {
        env.any = true;
        if (v == "half") {
            options.tierSelect.kind = TierSelection::Kind::Half;
        } else if (v.rfind("list:", 0) == 0) {
            options.tierSelect.kind = TierSelection::Kind::Heads;
            options.tierSelect.heads.clear();
            std::ifstream in(v.substr(5));
            if (!in) {
                error = "ECO_RUN_TIER_TEST_SELECT: cannot read " + v.substr(5);
                return false;
            }
            for (std::string line; std::getline(in, line);) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                if (!line.empty())
                    options.tierSelect.heads.push_back(line);
            }
        } else {
            error = "ECO_RUN_TIER_TEST_SELECT: expected half or list:<file>, got '" + v + "'";
            return false;
        }
        if (!forced("ECO_RUN_TIER_TEST_SELECT"))
            return false;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_SYNC"); !v.empty()) {
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_SYNC: expected 1, got '" + v + "'";
            return false;
        }
        if (!forced("ECO_RUN_TIER_TEST_SYNC"))
            return false;
        options.tierSync = env.sync = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_DRAIN"); !v.empty()) {
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_DRAIN: expected 1, got '" + v + "'";
            return false;
        }
        options.tierDrainLimit = kTierTestDrainLimit;
        env.drain = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_HOLD"); !v.empty()) {
        env.any = true;
        if (v != "lower" && v != "lower-no-finish" && v != "extern-check" && v != "serialise" &&
            v != "serialise-between" && v != "serialise-fatal" && v != "module-load" &&
            v != "module-load-exit") {
            error = "ECO_RUN_TIER_TEST_HOLD: expected lower, lower-no-finish, extern-check, "
                    "serialise, serialise-between, serialise-fatal, module-load or "
                    "module-load-exit, got '" + v + "'";
            return false;
        }
        if (v == "extern-check") {
            options.externCheckHold = true;
        } else if (v == "serialise") {
            options.programStoreHold = ProgramStoreHold::InModuleWrite;
        } else if (v == "serialise-between") {
            options.programStoreHold = ProgramStoreHold::BetweenItems;
        } else if (v == "serialise-fatal") {
            options.programStoreHold = ProgramStoreHold::FatalInModuleWrite;
        } else if (v == "module-load") {
            options.moduleLoadHold = ModuleLoadHold::UntilMain;
        } else if (v == "module-load-exit") {
            options.moduleLoadHold = ModuleLoadHold::UntilExit;
        } else {
            options.tierHoldLower = env.hold = true;
            env.skipFinish = v == "lower-no-finish";
        }
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_DETECT"); !v.empty()) {
        env.any = true;
        if (!parseTierDetect(v, options.tierDetect)) {
            error = "ECO_RUN_TIER_TEST_DETECT: expected sample, count, count-loops, both or both-loops, got '" + v + "'";
            return false;
        }
    }
    // A whole decimal number in [lo, hi]; anything else is an error.
    auto number = [&](const char *name, const std::string &v, uint64_t lo, uint64_t hi,
                      uint64_t &out) {
        uint64_t n = 0;
        bool good = !v.empty() && v.size() <= 19;
        for (char c : v) {
            if (c < '0' || c > '9') {
                good = false;
                break;
            }
            n = n * 10 + (uint64_t)(c - '0');
        }
        if (!good || n < lo || n > hi) {
            error = std::string(name) + ": expected a whole number from " + std::to_string(lo) +
                    " to " + std::to_string(hi) + ", got '" + v + "'";
            return false;
        }
        out = n;
        return true;
    };
    if (const std::string v = value("ECO_RUN_TIER_TEST_HOT_CALLS"); !v.empty()) {
        env.any = true;
        if (!number("ECO_RUN_TIER_TEST_HOT_CALLS", v, 1, kTierHotCallsMax, options.tierHotCalls))
            return false;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_COUNT_SCAN_MS"); !v.empty()) {
        env.any = true;
        uint64_t ms = 0;
        if (!number("ECO_RUN_TIER_TEST_COUNT_SCAN_MS", v, 1, 60000, ms))
            return false;
        options.tierCountScanNs = ms * 1'000'000ull;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_SWAP"); !v.empty()) {
        env.any = true;
        if (!parseTierSwap(v, options.tierSwap)) {
            error = "ECO_RUN_TIER_TEST_SWAP: expected off, check, on, only, lazy, lazy-check or lazy-only, got '" +
                    v + "'";
            return false;
        }
        // Without the slots redirected, only a tier-up inside the first
        // call's pause makes what runs deterministic.
        if ((options.tierSwap == TierSwap::Only || options.tierSwap == TierSwap::LazyOnly) && !options.tierSync) {
            error = std::string("ECO_RUN_TIER_TEST_SWAP=") + tierSwapName(options.tierSwap) +
                    " needs sync mode (ECO_RUN_TIER_TEST_SYNC=1)";
            return false;
        }
        // A waiting back edge is served by the monitor's scan, which only a
        // counting detector's monitor runs often enough (HEAP_108).
        if (options.tierSwap == TierSwap::LazyOnly && options.tierDetect == TierDetect::Sample) {
            error = "ECO_RUN_TIER_TEST_SWAP=lazy-only needs a counting detector, not ECO_RUN_TIER_TEST_DETECT=sample";
            return false;
        }
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_LOOP_AFTER"); !v.empty()) {
        env.any = true;
        if (!number("ECO_RUN_TIER_TEST_LOOP_AFTER", v, 1, kTierLoopRequestAfterMax, options.tierLoopRequestAfter))
            return false;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_CACHE_SETTLE"); !v.empty()) {
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_CACHE_SETTLE: expected 1, got '" + v + "'";
            return false;
        }
        env.cacheSettle = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_MANIFEST_VERIFY"); !v.empty()) {
        // R-B37: recompute every reused manifest key and count those that differ.
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_MANIFEST_VERIFY: expected 1, got '" + v + "'";
            return false;
        }
        options.manifestVerifyKeys = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_MODULE_LOAD"); !v.empty()) {
        env.any = true;
        if (v != "fail-parse") {
            error = "ECO_RUN_TIER_TEST_MODULE_LOAD: expected fail-parse, got '" + v + "'";
            return false;
        }
        options.moduleLoadFailParse = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_PROFILE"); !v.empty()) {
        env.any = true;
        if (v == "off") {
            options.tierProfile = UnitProfiling::None;
        } else if (v == "targets") {
            options.tierProfile = UnitProfiling::Targets;
        } else {
            error = "ECO_RUN_TIER_TEST_PROFILE: expected off or targets, got '" + v + "'";
            return false;
        }
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_FALLBACK"); !v.empty()) {
        env.any = true;
        if (v != "off" && v != "on") {
            error = "ECO_RUN_TIER_TEST_FALLBACK: expected off or on, got '" + v + "'";
            return false;
        }
        options.tierFeedbackFallback = v == "on";
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_PROFILE_MIN"); !v.empty()) {
        env.any = true;
        uint64_t n = 0;
        if (!number("ECO_RUN_TIER_TEST_PROFILE_MIN", v, 0, 1ull << 32, n))
            return false;
        options.tierProfileMin = (int64_t)n;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_RUNPROF"); !v.empty()) {
        env.any = true;
        if (!eco::run::cache::parseRunProfileUse(v, options.runProfileUse)) {
            error = "ECO_RUN_TIER_TEST_RUNPROF: expected a list of lb, sd, pt, or none, got '" + v + "'";
            return false;
        }
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_RUNPROF_FLUSH"); !v.empty()) {
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_RUNPROF_FLUSH: expected 1, got '" + v + "'";
            return false;
        }
        env.runProfFlush = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_RUNPROF_TRUST"); !v.empty()) {
        env.any = true;
        if (v != "1") {
            error = "ECO_RUN_TIER_TEST_RUNPROF_TRUST: expected 1, got '" + v + "'";
            return false;
        }
        options.runProfileTrust = true;
    }
    if (const std::string v = value("ECO_RUN_TIER_TEST_STARTUP"); !v.empty()) {
        if (v != "eager" && v != "lazy") {
            error = "ECO_RUN_TIER_TEST_STARTUP: expected eager or lazy, got '" + v + "'";
            return false;
        }
        options.startupEager = v == "eager";
    }
    if (seen)
        *seen = env;
    return true;
}

// The per-program check, after the engine's `finishForExit`: reads the
// process-wide `TierTestSnapshot`. Returns an empty string when the run
// passes (also when tiering did not run or main was not entered), else the
// failure:
//
//   swap `only`:  "tier test: no unit tiered up", or "tier test: <n> units with
//                 swap sites not armed"
//   swap `lazy-only`: "tier test: no unit tiered up", "tier test: the loop wait was
//                 not set" (no monitor when main started), or "tier test: <n> loop
//                 entries not armed"
//   sync mode:    "tier test: tier-1 code did not run" (no first call entered
//                 a tier-1 body; not asked under a unit selection), or "tier test: <n> first calls ran tier 0"
//   drain alone:  "tier test: no unit tiered up"
//
// A program with no eligible unit is exempt: `exempt` is then set and the
// result is empty; the host prints "tier test: no eligible unit".
inline std::string tierTestCheck(bool *exempt = nullptr) {
    if (exempt)
        *exempt = false;
    const TierTestSnapshot s = tierTestSnapshot();
    // With loop swapping (CGEN_109) and a log named, what this program's run
    // came to, whatever its mode: the swap legs count programs with it.
    if (s.filled && s.ran && s.mainStarted && s.swap != TierSwap::Off)
        if (const char *path = std::getenv("ECO_RUN_TIER_TEST_SWAP_LOG"); path && *path)
            if (std::FILE *f = std::fopen(path, "a")) {
                std::fprintf(f, "mode=%s swap_sites=%llu swap_units=%llu armed=%llu refused=%llu swaps=%llu published=%llu"
                                " requested=%llu lowered=%llu loop_armed=%llu loop_refused=%llu loop_failed=%llu\n",
                             tierSwapName(s.swap), (unsigned long long)s.swapSites,
                             (unsigned long long)s.swapUnits, (unsigned long long)s.swapArmed,
                             (unsigned long long)s.swapRefused, (unsigned long long)s.swaps,
                             (unsigned long long)s.published, (unsigned long long)s.loopRequested,
                             (unsigned long long)s.loopLowered, (unsigned long long)s.loopArmed,
                             (unsigned long long)s.loopRefused, (unsigned long long)s.loopFailed);
                std::fclose(f);
            }
    if (!s.filled || !s.ran || !s.mainStarted || (!s.sync && !s.drained))
        return {};
    if (s.eligible == 0) {
        if (exempt)
            *exempt = true;
        return {};
    }
    // The swap mode `only`: no slot is redirected, so no first call enters a
    // tier-1 body; tier-1 code runs through transfers. Every unit with swap
    // sites that tiered must have been armed.
    // `lazy-only`: tier-1 code runs through loop entries alone; every request
    // seen must have ended armed (HEAP_108).
    if (s.sync && s.swap == TierSwap::LazyOnly) {
        if (s.published == 0)
            return "tier test: no unit tiered up";
        if (!s.loopWait)
            return "tier test: the loop wait was not set";
        if (s.loopNotArmed != 0)
            return "tier test: " + std::to_string(s.loopNotArmed) + " loop entries not armed";
        return {};
    }
    if (s.sync && s.swap == TierSwap::Only) {
        if (s.published == 0)
            return "tier test: no unit tiered up";
        if (s.swapRefused != 0)
            return "tier test: " + std::to_string(s.swapRefused) + " units with swap sites not armed";
        return {};
    }
    if (s.sync) {
        if (s.firstCallsTier0 != 0)
            return "tier test: " + std::to_string(s.firstCallsTier0) + " first calls ran tier 0";
        // Under a selection the chosen units may be none of those the program calls
        // again after they tiered (a small program's main unit): nothing to demand.
        if (s.entries == 0 && !s.selection)
            return "tier test: tier-1 code did not run";
        return {};
    }
    if (s.published == 0)
        return "tier test: no unit tiered up";
    return {};
}

// Registers, once per process, an `atexit` handler that ends the process
// with status 125 and "<prefix>tier test: tier work in flight at exit" when
// a tier job, a tier facts build or a tier link is still running as the
// process exits. Call it before the program is loaded: handlers run in
// reverse order, so this one runs after everything registered later,
// including the statics LLVM first constructs on a tier thread.
inline void installTierExitChecker(const char *prefix) {
    static bool installed = false;
    static std::string text;
    if (installed)
        return;
    installed = true;
    text = prefix;
    std::atexit([] {
        if (UnitScheduler::tierWorkInFlightForTest() == 0)
            return;
        std::fflush(nullptr);
        std::fprintf(stderr, "%stier test: tier work in flight at exit\n", text.c_str());
        std::fflush(nullptr);
        std::_Exit(125);
    });
}

} // namespace eco::jit

#endif // ECO_JIT_TIER_TESTING_H
