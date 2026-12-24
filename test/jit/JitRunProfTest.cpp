// Tests of how the JIT engine uses a run profile.
//
// The engine compiles a program in units, here one function each. It compiles a unit quickly, at tier 0, and compiles
// one that proves busy, which is called hot, again with optimisation, at tier 1. A run profile is the unit cache's
// record of which units were hot in earlier runs, so that a later run can move them to tier 1 sooner. A mistake here
// would normally show in no program's result, only in its speed, so these tests look at the engine's counts.
//
// The engine's monitor thread looks for hot units in rounds. In a round it also joins the profile, which means that it
// takes the profile from the cache once the cache has it. The engine reports what it saw of its own units back to the
// cache in snapshots. In mode `Record` the profile changes nothing about how units are compiled. In mode `On` the
// engine can use two techniques. The low bar (`kRunProfileLB`) lowers the count of calls and loop iterations at which a
// unit is hot, for a unit that the profile predicts to be hot. It is a sixteenth of the usual count, and at least 1.
// Seeding (`kRunProfileSD`) hands to speculation, which compiles units ahead of their first call, units that the last
// recorded run linked and that this run has not linked yet. It takes them from the cache's record of that run, not from
// the profile.
//
// Every case runs many_units_2000.mlir in a forked child. That program has the functions f0 to f1999, and its main
// calls f0, f40, ..., f1960 once each. The unit cache, where a run has one, is a `ProfCache`, which stores no objects,
// can hand the engine a profile that the test made, and keeps the snapshots.
//
// - recordsVerdicts: in mode `Record`, a snapshot lists each unit that main calls, under its right key.
// - offModes: three reasons for having no profile, by the text the engine gives for each.
// - lowBarTiersPredicted: with the low bar at one call, the 25 predicted units tier and no other does. In mode `Record`
//   the same profile makes none tier.
// - lbRunsUnderTierProfile: the 25 units also tier when the run asks for the call-target profile (`tierProfile`).
// - joinIsAsynchronous: main runs to its end while the cache gives no answer about the profile, and the engine joins
//   once it does.
// - seedsFromRecord: how many units of the last run's record are given to speculation.
//
// Among what is not tested: the profile's file, its reader and its writer, which EcoRunCacheTest.cpp and
// EcoRunProfileTest.cpp cover; snapshots that list a unit as seen but not hot; whether a unit published before the join
// is treated like one published after it; and whether speculation compiles the units that it is given.
//
// The cases exist only on POSIX systems. The `test` program leaves them out on macOS. Elsewhere none is skipped,
// although most of them fail where the engine cannot tier, as it cannot on hosts other than x86-64 Linux.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTierTesting.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitCache.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"

#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

namespace {

#if !defined(_WIN32)

/// Makes the enclosing function return 1 if `cond` is false, after printing `cond` and the line on stderr. It is a
/// macro for the sake of that return, so the function must return `int`. `cond` is evaluated once.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

using namespace std::chrono_literals;
namespace rp = eco::run::cache;
using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::LowerReason;
using eco::jit::TierPolicy;
using eco::jit::UnitCacheKey;

/// What main of many_units_2000.mlir returns.
constexpr int64_t kManyUnitsResult = 1667225;

/// Returns the text of many_units_2000.mlir, or an empty string if it cannot be read. The file is read on the first
/// call, and the reference is valid until the process exits.
const std::string &manyUnits() {
    static const std::string text = [] {
        std::ifstream in(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }();
    return text;
}

/// Returns the names of the 50 functions that main calls: f0, f40, ..., f1960. Each is the head of its unit, which is
/// the unit's first function and gives it its name.
std::set<std::string> calledHeads() {
    std::set<std::string> s;
    for (int k = 0; k < 50; ++k)
        s.insert("f" + std::to_string(40 * k));
    return s;
}

/// A unit cache that stores no objects, so that every lookup misses, and that holds a run profile in memory.
///
/// It notes the keys of the code units and the snapshots that the engine gives it. The engine calls it from several
/// threads. `m` guards `codeKeys`, `notes` and `read` in the member functions. The tests read `codeKeys` and `notes`
/// without it, once `run` has returned and the engine is gone.
struct ProfCache : eco::jit::UnitObjectCache {
    std::mutex m;
    std::map<std::string, rp::ProfileKey> codeKeys;   ///< The last key made for each code unit at tier 0, by head.
    std::vector<rp::ProfileSnapshot> notes;            ///< The snapshots, the latest last.
    /// What `runProfile` returns once `ready` is true. If it is null, the first such call sets it to a result with no
    /// profile.
    std::shared_ptr<const rp::RunProfileRead> read;
    std::atomic<bool> ready{true};   ///< False plays a cache that is still reading the profile.
    std::atomic<int> asked{0};       ///< How often `runProfile` was called.
    /// What `lastRunHeads` returns for code units. Set it before the run, because nothing guards it.
    std::vector<std::string> recordHeads;

    /// The digest is `content` with a hash of `kind`, `head` and `requestLines` mixed into its first 8 bytes.
    UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                     const eco::jit::Digest &content, llvm::StringRef requestLines) override {
        UnitCacheKey k;
        k.digest = content;
        uint64_t h = 1469598103934665603ull ^ static_cast<uint64_t>(kind);
        for (llvm::StringRef s : {head, requestLines})
            for (char c : s)
                h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        for (int i = 0; i < 8; ++i)
            k.digest[i] ^= static_cast<uint8_t>(h >> (8 * i));
        k.kind = kind;
        k.head = head.str();
        k.why = why;
        if (kind == CachedKind::CodeUnit) {
            std::lock_guard<std::mutex> lock(m);
            rp::ProfileKey pk;
            std::copy(k.digest.begin(), k.digest.end(), pk.begin());
            codeKeys[k.head] = pk;
        }
        return k;
    }
    std::optional<CachedUnit> lookup(const UnitCacheKey &) override { return std::nullopt; }
    void linked(const UnitCacheKey &, LowerReason, std::optional<CachedUnit>) override {}
    void loadFailed(const UnitCacheKey &, llvm::StringRef) override {}
    std::vector<std::string> lastRunHeads(CachedKind kind) override {
        return kind == CachedKind::CodeUnit ? recordHeads : std::vector<std::string>();
    }
    std::shared_ptr<const rp::RunProfileRead> runProfile() override {
        asked.fetch_add(1);
        if (!ready.load())
            return nullptr;
        std::lock_guard<std::mutex> lock(m);
        if (!read) {
            auto r = std::make_shared<rp::RunProfileRead>();
            r->engine = std::string(64, '0');
            read = r;
        }
        return read;
    }
    void noteProfile(rp::ProfileSnapshot s) override {
        std::lock_guard<std::mutex> lock(m);
        notes.push_back(std::move(s));
    }
    /// Sets the profile to one that predicts the units `heads` to be hot: one earlier run saw each of them and found it
    /// hot. `keys` gives their keys. Throws `std::out_of_range` if one is missing.
    void predict(const std::set<std::string> &heads, const std::map<std::string, rp::ProfileKey> &keys) {
        auto p = std::make_shared<rp::RunProfile>();
        rp::ProfileSection s;
        s.engine = std::string(64, '0');
        s.runs = 1;
        for (const std::string &h : heads) {
            rp::ProfileRecord r;
            r.key = keys.at(h);
            r.seen = 1;
            r.hot = 1;
            r.head = h;
            s.records.push_back(r);
        }
        p->sections.push_back(std::move(s));
        auto r = std::make_shared<rp::RunProfileRead>();
        r->engine = std::string(64, '0');
        r->profile = p;
        std::lock_guard<std::mutex> lock(m);
        read = r;
    }
};

/// Returns the options for a run that tiers from optimisation level 0, without speculation, and uses the run profile as
/// `mode` and `use` say. Also changes the environment of the process: it makes each unit one function, and unsets
/// `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS` and `ECO_RUN_UNIT_LOG`.
///
/// If `hotCalls` is 0, the run is in forced mode, which treats every unit that may tier as hot. Otherwise a unit is hot
/// once it has counted `hotCalls` calls and loop iterations, and the monitor makes a round every 5 ms. The exit waits
/// up to 120 s for tier-1 work.
///
/// `cache` may be null, for a run without one. It must outlive the engine.
LoadOptions options(ProfCache *cache, rp::RunProfileMode mode, uint8_t use = 0, uint64_t hotCalls = 0) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    unsetenv("ECO_RUN_TIER");
    unsetenv("ECO_RUN_TIER_HOT_MS");
    unsetenv("ECO_RUN_UNIT_LOG");
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitRunProf: ";
    o.unitCache = cache;
    o.tier = TierPolicy::On;
    o.tierDrainLimit = 120s;
    if (hotCalls) {
        o.tierHotNs = 1'000'000'000ull;   // Any value but 0 will do: the detector counts and does not use it.
        o.tierHotCalls = hotCalls;
        o.tierCountScanNs = 5'000'000;
    } else {
        o.tierHotNs = 0;
    }
    o.runProfile = mode;
    o.runProfileUse = use;
    return o;
}

/// What `run` found out about a finished run. `off` says why there was no run profile. In mode `On`, `dropped` names
/// any technique that was asked for but is not available, and why. In mode `Record` it is empty even if techniques were
/// asked for. Each is empty if there is nothing to say.
struct Ran {
    LazyTotals totals;
    rp::RunProfileMode mode = rp::RunProfileMode::Off;
    std::string off, dropped;
    uint8_t use = 0;
};

/// Loads many_units_2000.mlir with `o`, runs its main, and stores the engine's state after the exit in `out`. Returns
/// false, with a message on stderr, if the load fails or main returns a wrong result.
///
/// `afterMain`, if given, is called once main has returned, while the engine's threads still work. With `flush`, an
/// engine that has a run profile then hands the cache a snapshot in which no unit is left out as published too
/// recently. Main is run again after `finishForExit`, and its result is checked again.
bool run(const LoadOptions &o, Ran &out, bool flush = false,
         const std::function<void(eco::jit::LazyEngine &)> &afterMain = {}) {
    auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(manyUnits(), "runprof"), o);
    if (!p) {
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
        return false;
    }
    p->engine->markMainStarted();
    if (p->entry() != kManyUnitsResult) {
        std::fprintf(stderr, "wrong result\n");
        return false;
    }
    if (afterMain)
        afterMain(*p->engine);
    if (flush)
        p->engine->runProfileFlush();
    p->finishForExit();
    if (p->entry() != kManyUnitsResult) {
        std::fprintf(stderr, "wrong result after the exit\n");
        return false;
    }
    out.totals = p->lazyTotals();
    out.mode = p->engine->runProfileMode();
    out.off = p->engine->runProfileOffReason();
    out.dropped = p->engine->runProfileUseDropped();
    out.use = p->engine->runProfileUse();
    return true;
}

/// Runs `scenario` in a forked child, and fails the test with the child's stderr unless it exits with status 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Checks the last snapshot of a run in mode `Record`. It lists each unit that main calls. Each unit it lists is marked
/// hot and has the key that the cache made for its tier-0 object, and there are as many as the engine counted. No unit
/// is predicted, and none is queued for tier 1 at the low bar.
///
/// The run is in forced mode, where the engine marks every unit hot that it lists. So this does not show that a unit is
/// found hot.
void testRecordsVerdicts() {
    inChild([] {
        static ProfCache cache;
        Ran r;
        CHILD_CHECK(run(options(&cache, rp::RunProfileMode::Record), r, /*flush=*/true));
        CHILD_CHECK(r.mode == rp::RunProfileMode::Record && r.off.empty());
        CHILD_CHECK(!cache.notes.empty());
        const rp::ProfileSnapshot &s = cache.notes.back();
        std::set<std::string> heads;
        for (const rp::ProfileObservation &o : s.observations) {
            CHILD_CHECK(o.verdict == rp::ProfileVerdict::Hot);
            CHILD_CHECK(cache.codeKeys.count(o.head) && cache.codeKeys[o.head] == o.key);
            heads.insert(o.head);
        }
        for (const std::string &h : calledHeads())
            CHILD_CHECK(heads.count(h));
        CHILD_CHECK(r.totals.runProfPredicted == 0 && r.totals.tierLowBarQueued == 0);
        CHILD_CHECK(r.totals.runProfUnits == s.observations.size());
        return 0;
    });
}

/// Checks that the engine has no run profile, and gives the right reason, when the mode is `Off`, when there is no
/// cache and when tiering is off. In the two runs with a cache, it is given no snapshot.
void testOffModes() {
    inChild([] {
        static ProfCache cache;
        Ran r;
        CHILD_CHECK(run(options(&cache, rp::RunProfileMode::Off), r, true));
        CHILD_CHECK(r.mode == rp::RunProfileMode::Off && r.off == "off" && cache.notes.empty());
        Ran n;
        CHILD_CHECK(run(options(nullptr, rp::RunProfileMode::On), n, true));
        CHILD_CHECK(n.mode == rp::RunProfileMode::Off && n.off == "no cache");
        LoadOptions t = options(&cache, rp::RunProfileMode::On);
        t.tier = TierPolicy::Off;
        Ran f;
        CHILD_CHECK(run(t, f, true));
        CHILD_CHECK(f.mode == rp::RunProfileMode::Off && f.off == "tiering off" && cache.notes.empty());
        return 0;
    });
}

/// Checks that a predicted unit tiers at the low bar. A unit is hot after 16 calls, so the low bar is one call, and
/// main calls each unit once. The profile predicts 25 of the 50 called units. All 25 are found hot at the low bar and
/// reach tier 1, and no other unit is queued. The profile must be joined within 300 ms of main's return, or the test
/// fails.
///
/// A second run with the same profile in mode `Record` predicts no unit and queues none. Whether the engine had joined
/// the profile in that run is not checked.
void testLowBarTiersPredicted() {
    inChild([] {
        static ProfCache first, cache;
        Ran r0;
        CHILD_CHECK(run(options(&first, rp::RunProfileMode::Record), r0, true));   // for the keys
        std::set<std::string> predicted;
        for (int k = 0; k < 25; ++k)   // every other called unit
            predicted.insert("f" + std::to_string(80 * k));
        cache.predict(predicted, first.codeKeys);
        Ran r;
        CHILD_CHECK(run(options(&cache, rp::RunProfileMode::On, rp::kRunProfileLB, 16), r, false,
                        [](eco::jit::LazyEngine &) { std::this_thread::sleep_for(300ms); }));
        CHILD_CHECK(r.use == rp::kRunProfileLB && r.dropped.empty());
        CHILD_CHECK(r.totals.runProfJoinNs > 0);
        CHILD_CHECK(r.totals.runProfPredicted == 25);
        CHILD_CHECK(r.totals.runProfLowBarVerdicts == 25);
        CHILD_CHECK(r.totals.tierLowBarQueued == 25 && r.totals.tierQueued == 25);
        CHILD_CHECK(r.totals.tierPublished == 25);
        static ProfCache rec;
        rec.predict(predicted, first.codeKeys);
        Ran q;
        CHILD_CHECK(run(options(&rec, rp::RunProfileMode::Record, rp::kRunProfileLB, 16), q, false,
                        [](eco::jit::LazyEngine &) { std::this_thread::sleep_for(300ms); }));
        CHILD_CHECK(q.totals.tierQueued == 0 && q.totals.runProfPredicted == 0);
        return 0;
    });
}

/// Checks that the low bar works in the same way when the run asks for the call-target profile (`tierProfile`), as
/// eco-run does by default. In that profile tier-0 code records which functions its calls through closures reach. It
/// guides tier 1 within one run and is separate from the run profile. This program makes no calls through closures, so
/// nothing is recorded here. The 25 predicted units, and no others, are queued for tier 1 at the low bar, and they
/// reach it.
void testLbRunsUnderTierProfile() {
    inChild([] {
        static ProfCache first, cache;
        // The run that supplies the keys must have `tierProfile` too, because it is part of the key of a tier-0 object.
        LoadOptions o0 = options(&first, rp::RunProfileMode::Record);
        o0.tierProfile = eco::UnitProfiling::Targets;
        Ran r0;
        CHILD_CHECK(run(o0, r0, true));
        std::set<std::string> predicted;
        for (int k = 0; k < 25; ++k)
            predicted.insert("f" + std::to_string(80 * k));
        cache.predict(predicted, first.codeKeys);
        LoadOptions w = options(&cache, rp::RunProfileMode::On, rp::kRunProfileLB, 16);
        w.tierProfile = eco::UnitProfiling::Targets;
        Ran r;
        CHILD_CHECK(run(w, r, false, [](eco::jit::LazyEngine &) { std::this_thread::sleep_for(300ms); }));
        CHILD_CHECK(r.use == rp::kRunProfileLB && r.dropped.empty());
        CHILD_CHECK(r.totals.runProfPredicted == 25);
        CHILD_CHECK(r.totals.runProfLowBarVerdicts == 25);
        CHILD_CHECK(r.totals.tierLowBarQueued == 25 && r.totals.tierQueued == 25);
        CHILD_CHECK(r.totals.tierPublished == 25);
        return 0;
    });
}

/// Checks that a profile the cache does not have yet does not hold up the program. Main returns the right result
/// meanwhile, and 100 ms later the engine has not joined. When the cache then answers, the engine joins within about
/// 2 s, which is at least 100 ms after main started, having asked at least three times. The answer has no profile in
/// it, so nothing is checked of how a late one is used.
void testJoinIsAsynchronous() {
    inChild([] {
        static ProfCache cache;
        cache.ready = false;
        Ran r;
        CHILD_CHECK(run(options(&cache, rp::RunProfileMode::On, rp::kRunProfileLB, 16), r, false,
                        [](eco::jit::LazyEngine &e) {
                            std::this_thread::sleep_for(100ms);
                            if (e.totals().runProfJoinNs != 0)
                                std::_Exit(3);   // It joined although the cache had given it nothing.
                            cache.ready = true;
                            for (int i = 0; i < 200 && e.totals().runProfJoinNs == 0; ++i)
                                std::this_thread::sleep_for(10ms);
                        }));
        CHILD_CHECK(cache.asked.load() > 2);
        CHILD_CHECK(r.totals.runProfJoinNs >= 100'000'000ull);
        return 0;
    });
}

/// Checks that three of the five names in the record of the last run are given to speculation as seeds. The two that
/// should be left out are `nosuch`, which the program does not have, and `f0`, which main has already called. Only the
/// number is checked, not which units they are, their order, or whether they get compiled.
void testSeedsFromRecord() {
    inChild([] {
        static ProfCache cache;
        cache.recordHeads = {"f1999", "nosuch", "f1998", "f0", "f1997"};
        LoadOptions o = options(&cache, rp::RunProfileMode::On, rp::kRunProfileSD);
        o.speculate = eco::jit::SpeculatePolicy::Plan;
        o.jitThreads = 4;
        Ran r;
        CHILD_CHECK(run(o, r, false, [](eco::jit::LazyEngine &e) {
            for (int i = 0; i < 200 && e.totals().runProfJoinNs == 0; ++i)
                std::this_thread::sleep_for(10ms);
        }));
        CHILD_CHECK(r.use == rp::kRunProfileSD);
        // `f0` is left out only if it was published before the join. It is the first unit that main calls, and the join
        // is made at the earliest in the monitor's first round, 10 ms after the monitor starts. Nothing here waits for
        // it.
        CHILD_CHECK(r.totals.runProfSeeded == 3);
        return 0;
    });
}

#endif

} // namespace

/// Adds the JitRunProf cases to `suite`. On Windows there are none.
void registerJitRunProfTests(Testing::TestSuite &suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitRunProf/recordsVerdicts", testRecordsVerdicts));
    suite.add(Testing::TestCase("JitRunProf/offModes", testOffModes));
    suite.add(Testing::TestCase("JitRunProf/lowBarTiersPredicted", testLowBarTiersPredicted));
    suite.add(Testing::TestCase("JitRunProf/lbRunsUnderTierProfile", testLbRunsUnderTierProfile));
    suite.add(Testing::TestCase("JitRunProf/joinIsAsynchronous", testJoinIsAsynchronous));
    suite.add(Testing::TestCase("JitRunProf/seedsFromRecord", testSeedsFromRecord));
#else
    (void)suite;
#endif
}
