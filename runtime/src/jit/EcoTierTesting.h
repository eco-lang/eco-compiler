//===- EcoTierTesting.h - The test hosts' tiering switches ----------------===//
//
// A test of tiering must be able to force it, hold it up and prove that it happened, and a shipped program must have no
// such switches. This header keeps them apart from the engine, which is the same library in both.
//
// Tiering means that the JIT compiles the busy parts of a running program, its hot units, again at a higher level.
// `EcoTiering.h` explains it and defines the terms used here. In an ordinary run it depends on timing: a short program
// may end before any tier-1 code exists, and a test of that program would pass without having tested any. A test host,
// which is a program that runs Elm code through the JIT and is built with `ECO_RUN_TIER_TESTING`, therefore does three
// things:
//
// - Before it loads the program, `applyTierTestEnvironment` turns the variables `ECO_RUN_TIER_TEST_*` into fields of
//   `LoadOptions`. Some make the run predictable. In sync mode a unit normally gets to tier 1 before its first call
//   goes on, and a drain makes the exit wait for the tier-1 work that is queued. Sync mode needs forced mode, in
//   which a unit counts as hot without being measured and which the host or `ECO_RUN_TIER_HOT_MS=0` selects. Other
//   variables hold a step of the run, so that a test can see what happens around it.
// - After the run, `tierTestCheck` says whether tier-1 code was made and used as the test asked.
// - At process exit, the check that `installTierExitChecker` registers makes sure that no tier work is still running.
//
// The engine does not know `ECO_RUN_TIER_TESTING`. Without the macro this header does not compile, so a host built
// without it cannot use the header by mistake.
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

/// The longest time that `ECO_RUN_TIER_TEST_DRAIN=1` lets the engine's `finishForExit` wait for queued tier-1 work.
inline constexpr std::chrono::seconds kTierTestDrainLimit{120};

/// What `applyTierTestEnvironment` read that the host may have to act on itself, or may want to know.
///
/// `skipFinish`, `cacheSettle` and `runProfFlush` have no counterpart in `LoadOptions`, so they do nothing unless the
/// host does what they ask.
struct TierTestEnvironment {
    /// Whether one of the variables was set. `ECO_RUN_TIER_TEST_STARTUP` and `ECO_RUN_TIER_TEST_SWAP_LOG` do not count.
    bool any = false;
    bool sync = false;
    bool drain = false;
    bool hold = false;         ///< Whether tier-1 lowering is held. Holds of other steps do not count.
    bool skipFinish = false;   ///< The host is to exit without calling `finishForExit`.
    /// The host is to wait, before it exits, for what the run stores in the cache to be written.
    bool cacheSettle = false;
    /// The host is to have the engine record the run profile a last time before it exits, and to wait for the write.
    bool runProfFlush = false;
};

/// Reads the test variables from the environment into `options`, and what the host itself must act on into `*seen`.
///
/// `seen` may be null. A variable that is not set, or is empty, changes nothing. A variable that is set replaces what
/// `options` holds, so call this after the host has applied its other settings.
///
/// Returns false, with a message for the user in `error`, at the first bad value, unmet condition or list file that
/// cannot be opened. `options` may then have been changed in part, and `*seen` is left alone. On success `error` is
/// left alone.
///
/// The variables follow, without their common prefix `ECO_RUN_TIER_TEST_`. A variable shown with one value accepts only
/// that value. The members named are those of `LoadOptions`, whose comments say what they do.
///
/// Which units tier, and when:
/// - `SELECT=half`: `tierSelect` takes every second unit that may tier, from the first. Needs forced mode.
/// - `SELECT=list:<file>`: `tierSelect` takes the units whose head has its public name on a line of the file. Spaces
///   and carriage returns at the end of a line, and empty lines, are ignored. Needs forced mode.
/// - `SYNC=1`: `tierSync`. Needs forced mode.
/// - `DETECT=sample|count|count-loops|both|both-loops`: `tierDetect`.
/// - `HOT_CALLS=<n>`: `tierHotCalls`, from 1 to `kTierHotCallsMax`.
/// - `COUNT_SCAN_MS=<n>`: `tierCountScanNs`, given in milliseconds from 1 to 60000.
///
/// Forced mode is a theta of 0, from `options.tierHotNs` or else from `ECO_RUN_TIER_HOT_MS`.
///
/// Loop swapping and profiles:
/// - `SWAP=off|check|on|only|lazy|lazy-check|lazy-only`: `tierSwap`. `only` and `lazy-only` need sync mode, and
///   `lazy-only` does not accept the detector `sample`. It overrides `ECO_RUN_TIER_SWAP` if the host has applied that.
/// - `LOOP_AFTER=<n>`: `tierLoopRequestAfter`, from 1 to `kTierLoopRequestAfterMax`.
/// - `PROFILE=off|targets`: `tierProfile`. It overrides `ECO_RUN_TIER_PROFILE` if the host has applied that.
/// - `PROFILE_MIN=<n>`: `tierProfileMin`, from 0 to 2^32.
/// - `FALLBACK=off|on`: `tierFeedbackFallback`.
/// - `RUNPROF=<list>`: `runProfileUse`, from `none` or a list of `lb`, `sd` and `pt` as `parseRunProfileUse` reads it.
/// - `RUNPROF_TRUST=1`: `runProfileTrust`.
/// - `RUNPROF_FLUSH=1`: only `TierTestEnvironment::runProfFlush`.
///
/// Starting and ending the run, and the program cache:
/// - `STARTUP=eager|lazy`: `startupEager`. It does not set `TierTestEnvironment::any`.
/// - `DRAIN=1`: `tierDrainLimit` is set to `kTierTestDrainLimit`.
/// - `CACHE_SETTLE=1`: only `TierTestEnvironment::cacheSettle`.
/// - `MANIFEST_VERIFY=1`: `manifestVerifyKeys`.
/// - `MODULE_LOAD=fail-parse`: `moduleLoadFailParse`.
///
/// Holding one step of the run, so that a test can see what happens around it. `HOLD` takes one of these values:
/// - `lower`: `tierHoldLower`.
/// - `lower-no-finish`: the same, and `TierTestEnvironment::skipFinish`.
/// - `extern-check`: `externCheckHold`.
/// - `serialise`, `serialise-between`, `serialise-fatal`: `programStoreHold` is `InModuleWrite`, `BetweenItems` or
///   `FatalInModuleWrite`. The first two hold the thread that stores the program, inside its write of the module or
///   after it, until the run exits. Do not combine these two with `CACHE_SETTLE`: a host that waits for the store
///   before the exit begins may then wait for ever. The third makes that write report a failed allocation.
/// - `module-load`, `module-load-exit`: `moduleLoadHold` is `UntilMain` or `UntilExit`. The background load of the
///   program's module waits until `main` starts, or never runs.
///
/// `ECO_RUN_TIER_TEST_SWAP_LOG` is not read here but by `tierTestCheck`.
inline bool applyTierTestEnvironment(LoadOptions &options, std::string &error,
                                     TierTestEnvironment *seen = nullptr) {
    TierTestEnvironment env;
    // Returns the value of the environment variable `name`, or an empty string if it is not set.
    auto value = [](const char *name) -> std::string {
        const char *v = std::getenv(name);
        return v ? std::string(v) : std::string();
    };
    // Returns whether the run is in forced mode. If it is not, or ECO_RUN_TIER_HOT_MS is read and has a bad value,
    // sets `error` to say that the variable `name` needs forced mode.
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
    // Parses `v`, a whole decimal number from `lo` to `hi` in at most 19 digits, into `out`. For any other text, sets
    // `error`, leaves `out` alone and returns false.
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
        // The slots keep their tier-0 bodies in these modes. What runs is then predictable only if a unit gets to
        // tier 1 while its first call waits.
        if ((options.tierSwap == TierSwap::Only || options.tierSwap == TierSwap::LazyOnly) && !options.tierSync) {
            error = std::string("ECO_RUN_TIER_TEST_SWAP=") + tierSwapName(options.tierSwap) +
                    " needs sync mode (ECO_RUN_TIER_TEST_SYNC=1)";
            return false;
        }
        // A waiting loop goes on only after the monitor thread has seen its request. The time between the monitor's
        // rounds can be shortened, with ECO_RUN_TIER_TEST_COUNT_SCAN_MS, only under a counting detector.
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

/// Checks that the tier-1 code a test asked for was really made and used. Returns an empty string if so, and
/// otherwise a message that starts with "tier test: ".
///
/// It reads the process's `TierTestSnapshot`, which the first call of the engine's `finishForExit` stores, so call it
/// after that. The engine may be destroyed by then.
///
/// Nothing is checked, and the result is empty, if there is no record, if `main` had not started, if tiering was off
/// when it started, or if the run had neither sync mode nor a drain limit. The result is also empty if a run that
/// would be checked has no unit that may tier. Only then is `*exempt` set to true; in every other case it is set to
/// false. `exempt` may be null.
///
/// What is checked depends on the run, and the first line that applies decides:
/// - Sync mode with swap mode `LazyOnly`: a unit was published at tier 1, waiting was switched on for loops that ask
///   for their tier-1 entry, and every request seen ended with an armed entry.
/// - Sync mode with swap mode `Only`: a unit was published at tier 1, and no such unit with swap sites or loop entries
///   was left unarmed.
/// - Sync mode otherwise: no first call entered tier 0 that should have entered tier 1, and tier 1 was entered at least
///   once, by a first call or by `main`. The second is not asked under a `TierSelection`, because the program may never
///   make a first call to the chosen units once they are at tier 1.
/// - A drain limit alone: a unit was published at tier 1. A drain that timed out is not a failure here.
///
/// If `ECO_RUN_TIER_TEST_SWAP_LOG` names a file, the function also appends one line to it with the run's
/// loop-swapping counts. It does so for a run in which tiering and loop swapping were on when `main` started, whether
/// or not the run is checked. A file that cannot be opened is ignored.
inline std::string tierTestCheck(bool *exempt = nullptr) {
    if (exempt)
        *exempt = false;
    const TierTestSnapshot s = tierTestSnapshot();
    // Before the early returns, so that a run which is not checked is logged as well.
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
    // In the two modes that keep the slots, first calls enter tier-0 bodies, so tier-1 code is reached only from
    // running loops. What can be asked is whether those loops were given a way there.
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

/// Makes the process check, as it exits, that no tier work is still in flight in it.
///
/// If some is, the check writes "tier test: tier work in flight at exit" to stderr, after `prefix`, and ends the
/// process at once with status 125. The work counted is that of `UnitScheduler::tierWorkInFlightForTest`: units and
/// loop entries being lowered or linked, and builds of the split facts.
///
/// `prefix` must not be null, and is copied. Only the first call in a process has an effect, so a later `prefix` is
/// ignored. Calls must not overlap.
///
/// The check is an `atexit` handler, and those run in reverse order of registration. Call this before the program is
/// loaded, so that the check runs after the handlers registered later. Those include the destructors of statics that
/// LLVM first constructs on a compile thread. The check does not run if the process ends without its exit handlers, as
/// with `_Exit`.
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
