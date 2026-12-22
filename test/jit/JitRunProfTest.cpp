// The run profile of plans/jit-runtime-opt-02-cached-profiles.md in the engine (JITC_007):
// JitRunProf/*. Each case runs many_units_2000.mlir (main calls f0, f40, ..., f1960 once each) in a
// forked child against an in-memory unit cache that hands the engine a run profile and keeps the
// snapshots it notes. The file, the reader and the writer are covered by EcoRunCacheTest.cpp
// (run-eco-run-cache-test).
//
// No case asserts how long anything took; waits are bounded and generous.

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

constexpr int64_t kManyUnitsResult = 1667225;

const std::string &manyUnits() {
    static const std::string text = [] {
        std::ifstream in(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }();
    return text;
}

// The heads main calls: f0, f40, ..., f1960.
std::set<std::string> calledHeads() {
    std::set<std::string> s;
    for (int k = 0; k < 50; ++k)
        s.insert("f" + std::to_string(40 * k));
    return s;
}

/**
 * An in-memory unit cache with a run profile: no entries (every lookup misses), the code-unit
 * keys it computed by head, the profile it hands the engine once `ready`, the snapshots noted and
 * the record heads `lastRunHeads` returns.
 */
struct ProfCache : eco::jit::UnitObjectCache {
    std::mutex m;
    std::map<std::string, rp::ProfileKey> codeKeys;   // by head
    std::vector<rp::ProfileSnapshot> notes;
    std::shared_ptr<const rp::RunProfileRead> read;
    std::atomic<bool> ready{true};
    std::atomic<int> asked{0};
    std::vector<std::string> recordHeads;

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
    // A profile whose own section has one record per head: hot in the latest run.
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

// Base -O0, no speculation, one function per unit, tiering on; forced (theta 0) unless
// `hotCalls` is given (the counting detector at that threshold, scanned every 5 ms).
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
        o.tierHotNs = 1'000'000'000ull;   // not forced: the counting detector decides
        o.tierHotCalls = hotCalls;
        o.tierCountScanNs = 5'000'000;
    } else {
        o.tierHotNs = 0;
    }
    o.runProfile = mode;
    o.runProfileUse = use;
    return o;
}

struct Ran {
    LazyTotals totals;
    rp::RunProfileMode mode = rp::RunProfileMode::Off;
    std::string off, dropped;
    uint8_t use = 0;
};

// Loads and runs the program; `afterMain` runs once main returned (the engine still running);
// with `flush` the engine's last snapshot is noted before the exit.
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

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// recordsVerdicts: `record`, forced: the last snapshot holds every unit main called (and main's
// own), each hot, keyed by its tier-0 entry key and named by its head; nothing is predicted.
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

// offModes: the switch off, no cache, tiering off: no profile, the reason given, nothing noted.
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

// lowBarTiersPredicted: `on` with LB under the counting detector at 32 calls (low bar 2): main
// calls each unit once, so nothing reaches either bar... except that a predicted unit at the low
// bar of max(1, 32/16) = 2 does not either; at 16 calls the low bar is 1 and every predicted unit
// called once gets a class-B verdict and tiers; an unpredicted one never does.
void testLowBarTiersPredicted() {
    inChild([] {
        static ProfCache first, cache;
        Ran r0;
        CHILD_CHECK(run(options(&first, rp::RunProfileMode::Record), r0, true));   // the keys
        std::set<std::string> predicted;
        for (int k = 0; k < 25; ++k)   // half of the called units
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
        // The same run with the profile recorded only: nothing tiers.
        static ProfCache rec;
        rec.predict(predicted, first.codeKeys);
        Ran q;
        CHILD_CHECK(run(options(&rec, rp::RunProfileMode::Record, rp::kRunProfileLB, 16), q, false,
                        [](eco::jit::LazyEngine &) { std::this_thread::sleep_for(300ms); }));
        CHILD_CHECK(q.totals.tierQueued == 0 && q.totals.runProfPredicted == 0);
        return 0;
    });
}

// lbRunsUnderTierProfile: LB runs beside plan 01's tier-0 profile (Design 13's rule retired by the
// user's OD11 ruling, 2026-12-21): every predicted unit called once gets a low-bar verdict and
// tiers, as in lowBarTiersPredicted, with the profile form the eco-run default (U20).
void testLbRunsUnderTierProfile() {
    inChild([] {
        static ProfCache first, cache;
        // Recorded under the tier-0 profile too: its `profiling=targets` line is part of the
        // tier-0 entry key a record is keyed by.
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

// joinIsAsynchronous: the reader not done at main: nothing waits, the run is right, the engine
// asks again each round; once the profile appears it joins.
void testJoinIsAsynchronous() {
    inChild([] {
        static ProfCache cache;
        cache.ready = false;
        Ran r;
        CHILD_CHECK(run(options(&cache, rp::RunProfileMode::On, rp::kRunProfileLB, 16), r, false,
                        [](eco::jit::LazyEngine &e) {
                            std::this_thread::sleep_for(100ms);
                            if (e.totals().runProfJoinNs != 0)
                                std::_Exit(3);   // joined without a profile
                            cache.ready = true;
                            for (int i = 0; i < 200 && e.totals().runProfJoinNs == 0; ++i)
                                std::this_thread::sleep_for(10ms);
                        }));
        CHILD_CHECK(cache.asked.load() > 2);
        CHILD_CHECK(r.totals.runProfJoinNs >= 100'000'000ull);
        return 0;
    });
}

// seedsFromRecord: SD seeds the record's code units not yet published, in record order, mapped
// by head; unknown heads and non-head names are dropped.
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
        // f0 is published by main's first call before any join; the three others are seeded.
        CHILD_CHECK(r.totals.runProfSeeded == 3);
        return 0;
    });
}

#endif

} // namespace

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
