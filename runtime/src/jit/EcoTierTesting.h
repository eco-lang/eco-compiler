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
// one test source that tests this header. The engine is the same library in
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
};

// Reads the test variables into `options`:
//
//   ECO_RUN_TIER_TEST_SELECT=half         every second eligible unit, from the first
//   ECO_RUN_TIER_TEST_SELECT=list:<file>  the units whose head's public name is a line of <file>
//   ECO_RUN_TIER_TEST_SYNC=1              sync mode (`LoadOptions::tierSync`)
//   ECO_RUN_TIER_TEST_DRAIN=1             `tierDrainLimit` = kTierTestDrainLimit
//   ECO_RUN_TIER_TEST_HOLD=lower|lower-no-finish   `tierHoldLower`
//   ECO_RUN_TIER_TEST_DETECT=sample|count|count-loops|both|both-loops   `tierDetect` (CGEN_108)
//   ECO_RUN_TIER_TEST_HOT_CALLS=<n>       `tierHotCalls`, 1 to kTierHotCallsMax
//   ECO_RUN_TIER_TEST_COUNT_SCAN_MS=<n>   `tierCountScanNs`, 1 to 60000 ms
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
        if (v != "lower" && v != "lower-no-finish") {
            error = "ECO_RUN_TIER_TEST_HOLD: expected lower or lower-no-finish, got '" + v + "'";
            return false;
        }
        options.tierHoldLower = env.hold = true;
        env.skipFinish = v == "lower-no-finish";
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
    if (seen)
        *seen = env;
    return true;
}

// The per-program check, after the engine's `finishForExit`: reads the
// process-wide `TierTestSnapshot`. Returns an empty string when the run
// passes (also when tiering did not run or main was not entered), else the
// failure:
//
//   sync mode:    "tier test: tier-1 code did not run" (no first call entered
//                 a tier-1 body), or "tier test: <n> first calls ran tier 0"
//   drain alone:  "tier test: no unit tiered up"
//
// A program with no eligible unit is exempt: `exempt` is then set and the
// result is empty; the host prints "tier test: no eligible unit".
inline std::string tierTestCheck(bool *exempt = nullptr) {
    if (exempt)
        *exempt = false;
    const TierTestSnapshot s = tierTestSnapshot();
    if (!s.filled || !s.ran || !s.mainStarted || (!s.sync && !s.drained))
        return {};
    if (s.eligible == 0) {
        if (exempt)
            *exempt = true;
        return {};
    }
    if (s.sync) {
        if (s.firstCallsTier0 != 0)
            return "tier test: " + std::to_string(s.firstCallsTier0) + " first calls ran tier 0";
        if (s.entries == 0)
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
