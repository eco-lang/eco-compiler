// Tier-up in the engine (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106): hot units are
// lowered again at kTierUpLevel on the tier threads and published by compile thread 0 while the
// program runs. Every case runs in a forked child, since an engine reserves process-wide state.
// The cases are registered as JitTier/<name>; the scheduler's own cases are in
// UnitSchedulerTest.cpp ("UnitScheduler: tier: ..."), the test host's switches in
// JitTierTestEnvTest.cpp.
//
// No case asserts how long anything took: waits are bounded, and a bound reached fails the case.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"

#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

// Fails the child's scenario (which returns its exit status) with the condition's text.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // every case forks a child: POSIX only

using namespace std::chrono_literals;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::TierOff;
using eco::jit::TierPolicy;
using eco::jit::TierSeam;
using eco::jit::TierState;

constexpr int64_t kManyUnitsResult = 1667225;

std::string readFile(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// 2,000 one-function units reached through a table, of which main calls 50 (gen_many_units.py).
const std::string &manyUnits() {
    static const std::string text = readFile(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
    return text;
}

// A function with a vector parameter: its unit is pinned.
const char *kPinnedProgram = R"mlir(
module {
  llvm.func @vsum(%v: vector<4xi32>) -> i32 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %a = llvm.extractelement %v[%z : i64] : vector<4xi32>
    %b = llvm.extractelement %v[%o : i64] : vector<4xi32>
    %r = llvm.add %a, %b : i32
    llvm.return %r : i32
  }
  llvm.func @twice(%x: i64) -> i64 {
    %r = llvm.add %x, %x : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %v = llvm.mlir.constant(dense<[20, 22, 1, 1]> : vector<4xi32>) : vector<4xi32>
    %r = llvm.call @vsum(%v) : (vector<4xi32>) -> i32
    %r64 = llvm.sext %r : i32 to i64
    %t = llvm.call @twice(%r64) : (i64) -> i64
    llvm.return %t : i64
  }
}
)mlir";

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// Tiering on and forced (theta 0), base -O0, no speculation, the environment's tiering variables
// cleared. One function per unit.
LoadOptions forcedOptions() {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    unsetenv("ECO_RUN_TIER");
    unsetenv("ECO_RUN_TIER_HOT_MS");
    unsetenv("ECO_CALL_CENSUS");
    unsetenv("ECO_RUN_UNIT_LOG");
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitTier: ";
    o.tier = TierPolicy::On;
    o.tierHotNs = 0;
    return o;
}

llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "tier-up"), o);
}

#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

// The number of units in each tier state.
std::map<TierState, uint32_t> stateCounts(const LazyEngine &e) {
    std::map<TierState, uint32_t> n;
    for (uint32_t u = 0; u <= e.dataUnitId(); ++u) ++n[e.tierState(u)];
    return n;
}

/**
 * Records the names of the objects linked.
 */
struct NameListener : eco::jit::JitObjectListener {
    std::mutex m;
    std::vector<std::string> names;
    void objectLinked(const eco::jit::JitObject &o) override {
        std::lock_guard<std::mutex> lock(m);
        names.push_back(o.name);
    }
    size_t hot() {
        std::lock_guard<std::mutex> lock(m);
        size_t n = 0;
        for (const std::string &s : names) n += s.rfind("eco-hot-", 0) == 0 ? 1 : 0;
        return n;
    }
};

std::vector<std::string> splitOn(const std::string &s, char c) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : s) {
        if (ch == c) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string unitLogPrefix() {
    char dir[] = "/tmp/eco-tier-up-XXXXXX";
    return mkdtemp(dir) ? std::string(dir) + "/u" : std::string();
}

// ForcedAllHot: every eligible unit that is published becomes Hot once the queues drained, each
// from an object named eco-hot-*, and the program's result is exact.
void testForcedAllHot() {
    inChild([] {
        static NameListener listener;
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        o.engine.objectListeners.push_back(&listener);
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(p->tier == TierPolicy::On && p->tierOff == TierOff::None);
        CHILD_CHECK(p->tierThreads >= 1 && p->tierThreads <= eco::jit::kTierThreadsMax);
        CHILD_CHECK(e.tierThreads() == p->tierThreads);
        CHILD_CHECK(e.tierEligibleUnits() > 2000);
        CHILD_CHECK(!e.tierEligible(e.dataUnitId()));
        CHILD_CHECK(listener.hot() == 0);
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPolicy == 1 && t.tierThreads == p->tierThreads);
        CHILD_CHECK(t.tierQueued >= 50 && t.tierPublished == t.tierQueued);
        CHILD_CHECK(t.tierAbandoned == 0 && t.tierCancelled == 0 && t.tierLowered == t.tierQueued);
        const auto n = stateCounts(e);
        CHILD_CHECK(n.count(TierState::Queued) == 0 && n.count(TierState::Lowering) == 0);
        CHILD_CHECK(n.count(TierState::Linking) == 0);
        CHILD_CHECK(n.at(TierState::Hot) == t.tierPublished);
        CHILD_CHECK(listener.hot() == t.tierPublished);
        // Every member of a Hot unit runs its __eco_hot. body now; a Cold unit's slot is untouched.
        uint32_t checked = 0;
        for (uint32_t u = 0; u < e.dataUnitId(); ++u) {
            if (e.tierState(u) != TierState::Hot) continue;
            for (uint32_t i : e.plan().units[u].members) {
                const std::string name = e.plan().index.functions[i].name;
                auto at = e.jit().lookupAll({"__eco_hot." + name, "__eco_body." + name});
                CHILD_CHECK(!!at);
                CHILD_CHECK(e.stubs()->slotValue(i) == (*at)[0] && (*at)[0] != (*at)[1]);
                ++checked;
            }
        }
        CHILD_CHECK(checked >= t.tierPublished);
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // again, through the tier-1 bodies
        const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
        CHILD_CHECK(snap.filled && snap.ran && snap.mainStarted && snap.drained && !snap.drainTimedOut);
        CHILD_CHECK(snap.published == t.tierPublished && snap.eligible == e.tierEligibleUnits());
        return 0;
    });
}

// SyncRunsTierOne: in sync mode every first call after main enters tier-1 code; without it (and
// without a drain) the same program enters little or none, which is why the forced legs use it.
void testSyncRunsTierOne() {
    inChild([] {
        uint64_t syncEntries = 0, asyncEntries = 0;
        for (bool sync : {true, false}) {
            LoadOptions o = forcedOptions();
            o.tierSync = sync;
            LOAD_OR_FAIL(p, manyUnits(), o);
            LazyEngine &e = *p->engine;
            e.markMainStarted();
            const LazyTotals atMain = p->lazyTotals();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            if (sync) {
                // every unit published before main was terminal when markMainStarted returned
                CHILD_CHECK(atMain.tierPublished >= 1 && atMain.tierPublished == atMain.tierQueued);
                const uint64_t firstCalls = t.unitsLowered - atMain.unitsLowered;
                CHILD_CHECK(firstCalls >= 50);
                CHILD_CHECK(t.tierFirstCallsTier0 == 0);
                CHILD_CHECK(t.tierEntries >= firstCalls);
                CHILD_CHECK(t.tierPublished == t.tierQueued && t.tierAbandoned == 0);
                CHILD_CHECK(e.speculativeThreads() == 0);   // sync mode lowers nothing ahead
                syncEntries = t.tierEntries;
                const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
                CHILD_CHECK(snap.sync && snap.entries == t.tierEntries && snap.firstCallsTier0 == 0);
            } else {
                CHILD_CHECK(t.tierFirstCallsTier0 == 0);   // counted in sync mode only
                asyncEntries = t.tierEntries;
            }
        }
        std::fprintf(stderr, "  first calls into tier-1 code: sync %llu, not sync %llu\n",
                     (unsigned long long)syncEntries, (unsigned long long)asyncEntries);
        CHILD_CHECK(syncEntries > asyncEntries);
        return 0;
    });
}

// LinkBadAllocEnds125: std::bad_alloc before the link begins abandons the unit; once the link is
// done it ends the run with one line and 125.
void testLinkBadAlloc() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        static std::atomic<int> thrown{0};
        o.tierSeam = [](TierSeam point, uint32_t, eco::LoweredUnit *) -> bool {
            if (point == TierSeam::HotBeforeLink && thrown.fetch_add(1) == 0) throw std::bad_alloc();
            return false;
        };
        LOAD_OR_FAIL(p, manyUnits(), o);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierAbandoned == 1 && t.tierPublished == t.tierQueued - 1);
        return 0;
    });
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        o.tierSeam = [](TierSeam point, uint32_t, eco::LoweredUnit *) -> bool {
            if (point == TierSeam::HotAfterLink) throw std::bad_alloc();
            return false;
        };
        auto p = load(manyUnits(), o);
        if (!p) return 1;
        p->engine->markMainStarted();
        (void)p->entry();
        p->finishForExit();   // the drain waits for the tier link that ends the process
        return 0;
    });
    TEST_ASSERT(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 125);
    TEST_ASSERT(r.stderrText.find("out of memory while linking its unit's tier-1 object") != std::string::npos);
    TEST_ASSERT(r.stderrText.find("JitTier: cannot lower or link ") != std::string::npos);
}

// FatalBeforeBackendEnds125: an LLVM fatal error of a tier job outside the backend stage is not
// absorbed: one line and 125.
void testFatalBeforeBackend() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        eco::jit::installDefaultFatalHandlers("JitTier: ");
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        // (a tier job's hook, not the one around the build of the tier split facts)
        o.compileThreadHooks.unitBegins = [](const char *root) {
            if (eco::jit::currentLoweringReason() == eco::jit::LowerReason::TierUp &&
                std::strcmp(root, eco::jit::kTierSplitFactsName) != 0)
                llvm::report_fatal_error("tier test fatal");
        };
        auto p = load(manyUnits(), o);
        if (!p) return 1;
        p->engine->markMainStarted();
        (void)p->entry();
        p->finishForExit();
        return 0;
    });
    TEST_ASSERT(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 125);
    TEST_ASSERT(r.stderrText.find("JitTier: cannot lower or link ") != std::string::npos);
    TEST_ASSERT(r.stderrText.find("tier test fatal") != std::string::npos);
}

// AbsorbablePredicate: only a speculative job's and a tier job's fatal error may be absorbed.
void testAbsorbablePredicate() {
    using eco::jit::LowerReason;
    TEST_ASSERT(eco::jit::absorbableLowerReason(LowerReason::Speculative));
    TEST_ASSERT(eco::jit::absorbableLowerReason(LowerReason::TierUp));
    TEST_ASSERT(!eco::jit::absorbableLowerReason(LowerReason::Start));
    TEST_ASSERT(!eco::jit::absorbableLowerReason(LowerReason::Demand));
}

// TierZeroAbiUnstable: a unit whose tier-0 lowering changed an ABI is abandoned at its
// publication and never tiered; --verbose says so once.
void testTierZeroAbiUnstable() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        o.verbose = true;
        static std::atomic<int64_t> chosen{-1};
        o.tierSeam = [](TierSeam point, uint32_t unit, eco::LoweredUnit *lowered) -> bool {
            int64_t none = -1;
            if (point == TierSeam::TierZeroLowered && unit >= 100 &&
                (chosen.compare_exchange_strong(none, unit) || none == (int64_t)unit)) {
                lowered->abiStable = false;
                lowered->abiChanged = {"seam_changed"};
            }
            return false;
        };
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        CHILD_CHECK(chosen >= 0);
        CHILD_CHECK(e.tierState((uint32_t)chosen.load()) == TierState::Abandoned);
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierAbandoned == 1 && t.tierPublished == t.tierQueued && t.tierPublished >= 49);
        return 0;
    });
    TEST_ASSERT(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0);
    size_t at = r.stderrText.find("JitTier: tier: not tiering ");
    TEST_ASSERT(at != std::string::npos);
    TEST_ASSERT(r.stderrText.find(": tier-0 ABI changed: seam_changed", at) != std::string::npos);
    TEST_ASSERT(r.stderrText.find("JitTier: tier: not tiering ", at + 1) == std::string::npos);
}

// SlabReserveAbandons: with less than kTierSlabReserve of the code slab free, every tier-up is
// abandoned, silently, and the program runs at tier 0.
void testSlabReserveAbandons() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        o.engine.codeSlabBytes = 32ull << 20;
        LOAD_OR_FAIL(p, manyUnits(), o);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierQueued >= 50 && t.tierPublished == 0 && t.tierAbandoned == t.tierQueued);
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    TEST_ASSERT(r.stderrText.find("tier:") == std::string::npos);   // nothing without --verbose
}

// LinkFailureAbandons: a tier-1 object that does not link leaves the unit at tier 0; never 125.
void testLinkFailureAbandons() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        o.engine.objectTransform =
            [](std::unique_ptr<llvm::MemoryBuffer> object) -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
            if (object->getBufferIdentifier().starts_with("eco-hot-"))
                return llvm::MemoryBuffer::getMemBufferCopy(object->getBuffer().substr(0, 40),
                                                            object->getBufferIdentifier());
            return std::move(object);
        };
        LOAD_OR_FAIL(p, manyUnits(), o);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierQueued >= 50 && t.tierPublished == 0 && t.tierAbandoned == t.tierQueued);
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        return 0;
    });
}

// ExitCancels: finishForExit with the tier queue full returns, and nothing tier-related happens
// afterwards.
void testExitCancels() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.eager = false;
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // 50 units published and queued
        p->finishForExit();
        const LazyTotals a = p->lazyTotals();
        CHILD_CHECK(eco::jit::UnitScheduler::tierWorkInFlightForTest() == 0);
        std::this_thread::sleep_for(200ms);
        const LazyTotals b = p->lazyTotals();
        CHILD_CHECK(a.tierPublished == b.tierPublished && a.tierLowered == b.tierLowered);
        CHILD_CHECK(a.tierCancelled == b.tierCancelled && a.tierAbandoned == b.tierAbandoned);
        CHILD_CHECK(a.tierNs == b.tierNs);
        CHILD_CHECK(a.tierCancelled + a.tierPublished + a.tierAbandoned <= a.tierQueued);
        CHILD_CHECK(a.tierQueued >= 50);
        const auto n = stateCounts(e);
        CHILD_CHECK(n.count(TierState::Lowering) == 0 && n.count(TierState::Linking) == 0);
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // every unit it needs is published
        return 0;
    });
}

// DestroyWithoutFinish: an engine with tier work queued and in flight is destroyed without
// finishForExit; the destructor quiets everything first.
void testDestroyWithoutFinish() {
    inChild([] {
        for (int round = 0; round < 3; ++round) {
            LoadOptions o = forcedOptions();
            if (round == 2) o.tierHotNs = std::nullopt;   // the sampler and its monitor run too
            LOAD_OR_FAIL(p, manyUnits(), o);
            p->engine->markMainStarted();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            // destroyed here, with the queue as it is
        }
        CHILD_CHECK(eco::jit::UnitScheduler::tierWorkInFlightForTest() == 0);
        return 0;
    });
}

// OffReasons: what resolves tiering off at the load, and what keeps it on.
void testOffReasons() {
    inChild([] {
        auto off = [](LoadOptions o, const char *what, TierOff want) {
            auto p = load(manyUnits(), o);
            if (!p) {
                std::fprintf(stderr, "%s: load: %s\n", what, llvm::toString(p.takeError()).c_str());
                return false;
            }
            const bool ok = p->tier == TierPolicy::Off && p->tierOff == want && p->tierThreads == 0 &&
                            p->engine->tierPolicy() == TierPolicy::Off && !p->engine->hotMonitor();
            if (!ok)
                std::fprintf(stderr, "%s: tier %s, off reason '%s'\n", what,
                             eco::jit::tierPolicyName(p->tier), eco::jit::tierOffName(p->tierOff));
            p->engine->markMainStarted();
            const bool ran = p->entry() == kManyUnitsResult;
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            return ok && ran && t.tierPolicy == 0 && t.tierQueued == 0;
        };
        LoadOptions o = forcedOptions();
        o.optLevel = 2;
        CHILD_CHECK(off(o, "level 2", TierOff::Level));
        o.optLevel = 3;
        CHILD_CHECK(off(o, "level 3", TierOff::Level));
        o = forcedOptions();
        o.eager = true;
        CHILD_CHECK(off(o, "eager", TierOff::Eager));
        o = forcedOptions();
        o.jitThreads = 1;
        CHILD_CHECK(off(o, "one thread", TierOff::OneThread));
        // ECO_CALL_CENSUS is read once per process (callCensusEnabled), before this child was
        // forked: that reason is checked end to end (run-eco-run-tests.sh, tier-verbose-off) and
        // by JitTiering's resolveTierPolicyWith case.
        o = forcedOptions();
        o.tier = TierPolicy::Default;
        CHILD_CHECK(off(o, "default", TierOff::Default));
        setenv("ECO_RUN_TIER", "bogus", 1);
        {
            auto p = load(manyUnits(), o);
            CHILD_CHECK(!p);
            llvm::consumeError(p.takeError());
        }
        unsetenv("ECO_RUN_TIER");
        // Level 1 is below the tier-up level: on, with two threads.
        o = forcedOptions();
        o.optLevel = 1;
        o.jitThreads = 2;
        o.tierDrainLimit = 120s;
        LOAD_OR_FAIL(p, manyUnits(), o);
        CHILD_CHECK(p->tier == TierPolicy::On && p->tierThreads == 1);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        p->finishForExit();
        CHILD_CHECK(p->lazyTotals().tierPublished >= 50);
        return 0;
    });
}

// ThreadCount and Eligible: the pure rules.
void testThreadCountAndEligible() {
    using eco::jit::tierThreadCount;
    TEST_ASSERT(tierThreadCount(8, 3, 12) == 2);    // the 12-CPU default
    TEST_ASSERT(tierThreadCount(4, 3, 4) == 0);     // 4 CPUs: no idle thread, the fallback
    TEST_ASSERT(tierThreadCount(4, 1, 4) == 1);
    TEST_ASSERT(tierThreadCount(8, 0, 12) == 2);
    TEST_ASSERT(tierThreadCount(2, 0, 2) == 1);     // at least one when a thread is free
    TEST_ASSERT(tierThreadCount(2, 1, 2) == 0);
    TEST_ASSERT(tierThreadCount(1, 0, 12) == 0);
    TEST_ASSERT(tierThreadCount(8, 7, 12) == 0);
    TEST_ASSERT(tierThreadCount(8, 3, 6) == 1);     // cpus - 2 - S
    TEST_ASSERT(eco::jit::tierEligible(1, false, false));
    TEST_ASSERT(eco::jit::tierEligible(eco::jit::kTierMaxUnitOps, false, false));
    TEST_ASSERT(!eco::jit::tierEligible(eco::jit::kTierMaxUnitOps + 1, false, false));
    TEST_ASSERT(!eco::jit::tierEligible(1, true, false));
    TEST_ASSERT(!eco::jit::tierEligible(1, false, true));
}

// IneligibleUnits: the data unit and a pinned unit are never tiered; the others, including the
// units published before main, are.
void testIneligibleUnits() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        LOAD_OR_FAIL(p, kPinnedProgram, o);
        LazyEngine &e = *p->engine;
        const uint32_t pinned = unitOf(e, "vsum"), twice = unitOf(e, "twice"), main = unitOf(e, "eco_main");
        CHILD_CHECK(e.plan().units[pinned].pinned);
        CHILD_CHECK(!e.tierEligible(pinned) && !e.tierEligible(e.dataUnitId()));
        CHILD_CHECK(e.tierEligible(twice) && e.tierEligible(main));
        CHILD_CHECK(e.tierState(pinned) == TierState::Ineligible);
        CHILD_CHECK(e.tierState(e.dataUnitId()) == TierState::Ineligible);
        CHILD_CHECK(e.tierState(main) == TierState::Cold);
        e.markMainStarted();
        CHILD_CHECK(p->entry() == 84);
        p->finishForExit();
        CHILD_CHECK(e.tierState(pinned) == TierState::Ineligible);
        CHILD_CHECK(e.tierState(twice) == TierState::Hot && e.tierState(main) == TierState::Hot);
        CHILD_CHECK(p->entry() == 84);
        return 0;
    });
}

// CountsUnchanged: tier jobs are not first calls: the units lowered, the pauses and the ops
// lowered after main are those of the untiered run.
void testCountsUnchanged() {
    inChild([] {
        LazyTotals totals[2];
        for (int on = 0; on < 2; ++on) {
            LoadOptions o = forcedOptions();
            if (!on) o.tier = TierPolicy::Off;
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, manyUnits(), o);
            p->engine->markMainStarted();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            p->finishForExit();
            totals[on] = p->lazyTotals();
        }
        CHILD_CHECK(totals[1].tierPublished >= 50 && totals[0].tierPublished == 0);
        CHILD_CHECK(totals[0].unitsLowered == totals[1].unitsLowered);
        CHILD_CHECK(totals[0].functionsLowered == totals[1].functionsLowered);
        CHILD_CHECK(totals[0].pauses == totals[1].pauses);
        CHILD_CHECK(totals[0].pausesBeforeMain == totals[1].pausesBeforeMain);
        CHILD_CHECK(totals[0].opsLoweredAfterMain == totals[1].opsLoweredAfterMain);
        CHILD_CHECK(totals[0].opsLoweredBeforeMain == totals[1].opsLoweredBeforeMain);
        return 0;
    });
}

// LogRows and TierZeroUnchanged: the unit log of a forced run, and the tier-0 objects' hashes
// equal to an untiered run's.
void testLogRows() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        std::map<std::string, std::string> unitSha[2];   // objects.csv: unit -> sha, per run
        for (int on = 0; on < 2; ++on) {
            LoadOptions o = forcedOptions();
            if (!on) o.tier = TierPolicy::Off;
            o.tierDrainLimit = 120s;
            // Under the sampler: it alone leaves the tier-0 objects of a tiered run equal to an
            // untiered run's. The default detector's tier-0 objects count (CGEN_108) and its
            // log rows are JitCount's.
            o.tierDetect = eco::jit::TierDetect::Sample;
            const std::string pre = prefix + (on ? "-on" : "-off");
            setenv("ECO_RUN_UNIT_LOG", pre.c_str(), 1);
            LOAD_OR_FAIL(p, manyUnits(), o);
            LazyEngine &e = *p->engine;
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            unsetenv("ECO_RUN_UNIT_LOG");

            const std::vector<std::string> events = splitOn(readFile(pre + ".events.csv"), '\n');
            CHILD_CHECK(events.size() > 2);
            const std::string &head = events[0];
            const std::string want = std::string(" tier=") + (on ? "on" : "off") +
                                     " tier_hot_ms=0 tier_level=2 tier_threads=" +
                                     std::to_string(e.tierThreads()) + " tier_eligible=" +
                                     std::to_string(e.tierEligibleUnits());
            CHILD_CHECK(head.size() > want.size() && head.substr(head.size() - want.size()) == want);
            std::set<std::string> hotUnits;
            size_t tierRows = 0, checkRows = 0;
            for (size_t k = 2; k < events.size(); ++k) {
                const std::vector<std::string> c = splitOn(events[k] + ",", ',');
                // splitOn drops nothing but a trailing empty piece: 12 cells
                std::vector<std::string> cells;
                {
                    std::string cur;
                    for (char ch : events[k]) {
                        if (ch == ',') {
                            cells.push_back(cur);
                            cur.clear();
                        } else {
                            cur += ch;
                        }
                    }
                    cells.push_back(cur);
                }
                CHILD_CHECK(cells.size() >= 12);
                if (cells[1] == "tier") {
                    ++tierRows;
                    CHILD_CHECK(cells[11] == "hot" && cells[2].empty() && cells[7].empty());
                    const double hot = std::stod(cells[3]), start = std::stod(cells[4]);
                    const double lowered = std::stod(cells[5]), published = std::stod(cells[6]);
                    CHILD_CHECK(hot <= start && start <= lowered && lowered <= published);
                    CHILD_CHECK(std::stoi(cells[8]) >= 1);        // never compile thread 0
                    CHILD_CHECK(std::stoull(cells[9]) > 0 && cells[10] == "none");
                    CHILD_CHECK(hotUnits.insert(cells[0]).second);   // one tier row per unit
                } else if (cells[1] == "tier-check") {
                    ++checkRows;
                    CHILD_CHECK(cells[0] == "-5");
                    CHILD_CHECK(cells[11] == "entries=" + std::to_string(t.tierEntries) +
                                                 " first_calls_tier0=0 published=" +
                                                 std::to_string(t.tierPublished));
                }
            }
            CHILD_CHECK(tierRows == t.tierPublished && checkRows == (on ? 1u : 0u));
            CHILD_CHECK(on ? tierRows >= 50 : tierRows == 0);

            // code.csv: the tier column; tier-1 rows repeat a tier-0 function.
            const std::vector<std::string> code = splitOn(readFile(pre + ".code.csv"), '\n');
            CHILD_CHECK(code[0] == "function,start,size,tier");
            std::set<std::string> tier0, tier1;
            for (size_t k = 1; k < code.size(); ++k) {
                const std::vector<std::string> c = splitOn(code[k], ',');
                CHILD_CHECK(c.size() == 4 && (c[3] == "0" || c[3] == "1"));
                (c[3] == "0" ? tier0 : tier1).insert(c[0]);
            }
            for (const std::string &f : tier1) CHILD_CHECK(tier0.count(f) == 1);
            CHILD_CHECK(on ? tier1.size() >= tierRows : tier1.empty());

            // objects.csv: `hot` rows for the tier-1 objects; the `unit` rows' hashes.
            const std::vector<std::string> objects = splitOn(readFile(pre + ".objects.csv"), '\n');
            size_t hotObjects = 0;
            for (size_t k = 1; k < objects.size(); ++k) {
                const std::vector<std::string> c = splitOn(objects[k], ',');
                CHILD_CHECK(c.size() >= 7);   // the stub row has no hash
                if (c[0] == "hot") {
                    ++hotObjects;
                    CHILD_CHECK(hotUnits.count(c[1]) == 1 && std::stoull(c[3]) > 0);
                } else if (c[0] == "unit") {
                    unitSha[on][c[1]] = c.back();
                }
            }
            CHILD_CHECK(hotObjects == tierRows);
            // hot.csv is the sampler's: forced mode with no timer failure still writes it
            if (on) {
                const std::string hot = readFile(pre + ".hot.csv");
                CHILD_CHECK(hot.rfind("# eco-run hot samples v1 ", 0) == 0);
                CHILD_CHECK(hot.find(" theta_ms=0 tier1_s=") != std::string::npos);
            }
        }
        // TierZeroUnchanged: tiering changes no tier-0 object.
        CHILD_CHECK(unitSha[0].size() >= 50 && unitSha[0] == unitSha[1]);
        return 0;
    });
}

// Select: a selection fixes the set (the test host's ECO_RUN_TIER_TEST_SELECT); a name that is no
// unit's head fails the load.
void testSelect() {
    inChild([] {
        uint32_t all = 0;
        for (int mode = 0; mode < 3; ++mode) {
            LoadOptions o = forcedOptions();
            o.tierDrainLimit = 120s;
            if (mode == 1) o.tierSelect.kind = eco::jit::TierSelection::Kind::Half;
            if (mode == 2) {
                o.tierSelect.kind = eco::jit::TierSelection::Kind::Heads;
                o.tierSelect.heads = {"eco_main"};
            }
            LOAD_OR_FAIL(p, manyUnits(), o);
            LazyEngine &e = *p->engine;
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierPublished == t.tierQueued);
            if (mode == 0) all = t.tierPublished;
            if (mode == 1) CHILD_CHECK(t.tierPublished >= 1 && t.tierPublished < all);
            if (mode == 2) {
                CHILD_CHECK(t.tierPublished == 1);
                CHILD_CHECK(e.tierState(unitOf(e, "eco_main")) == TierState::Hot);
            }
        }
        LoadOptions o = forcedOptions();
        o.tierSelect.kind = eco::jit::TierSelection::Kind::Heads;
        o.tierSelect.heads = {"no_such_function"};
        auto p = load(manyUnits(), o);
        CHILD_CHECK(!p);
        const std::string why = llvm::toString(p.takeError());
        CHILD_CHECK(why.find("the tier selection names no_such_function") != std::string::npos);
        return 0;
    });
}

// FactsCancel and FactsSerial: the split facts build of the tier level can be cancelled, and
// built serially it gives a usable set (the engine builds it that way on a tier thread).
void testFactsCancel() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.tier = TierPolicy::Off;
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        // The engine's own entry: cancelled before it starts, it reports failure and leaves
        // nothing; then it builds, and a tier job lowers with what it built.
        std::atomic<bool> cancel{true};
        const eco::SplitFactsParams base = eco::splitFactsParamsForLevel(0);
        const eco::SplitFactsParams tier = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        const bool same = base.imports == tier.imports && base.leafMaxOps == tier.leafMaxOps &&
                          base.soloThreshold == tier.soloThreshold;
        CHILD_CHECK(!same);   // -O0 and the tier level cut different import copies: a real build
        CHILD_CHECK(!e.prepareTier(cancel));
        cancel = false;
        CHILD_CHECK(e.prepareTier(cancel));
        const uint32_t u = unitOf(e, "eco_main");
        CHILD_CHECK(e.lowerHot(u, std::chrono::steady_clock::now(), nullptr) ==
                    eco::jit::TierLowerResult::Lowered);
        std::atomic<bool> stop{true};
        CHILD_CHECK(e.lowerHot(u, std::chrono::steady_clock::now(), &stop) ==
                    eco::jit::TierLowerResult::Cancelled);
        p->finishForExit();
        return 0;
    });
}

#endif   // !_WIN32

}  // namespace

void registerJitTierUpTests(Testing::TestSuite &suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitTier/ThreadCount and Eligible", testThreadCountAndEligible));
    suite.add(Testing::TestCase("JitTier/AbsorbablePredicate", testAbsorbablePredicate));
    suite.add(Testing::TestCase("JitTier/ForcedAllHot", testForcedAllHot));
    suite.add(Testing::TestCase("JitTier/SyncRunsTierOne", testSyncRunsTierOne));
    suite.add(Testing::TestCase("JitTier/LinkBadAllocEnds125", testLinkBadAlloc));
    suite.add(Testing::TestCase("JitTier/FatalBeforeBackendEnds125", testFatalBeforeBackend));
    suite.add(Testing::TestCase("JitTier/TierZeroAbiUnstable", testTierZeroAbiUnstable));
    suite.add(Testing::TestCase("JitTier/SlabReserveAbandons", testSlabReserveAbandons));
    suite.add(Testing::TestCase("JitTier/LinkFailureAbandons", testLinkFailureAbandons));
    suite.add(Testing::TestCase("JitTier/ExitCancels", testExitCancels));
    suite.add(Testing::TestCase("JitTier/DestroyWithoutFinish", testDestroyWithoutFinish));
    suite.add(Testing::TestCase("JitTier/OffReasons", testOffReasons));
    suite.add(Testing::TestCase("JitTier/IneligibleUnits", testIneligibleUnits));
    suite.add(Testing::TestCase("JitTier/CountsUnchanged", testCountsUnchanged));
    suite.add(Testing::TestCase("JitTier/LogRows and TierZeroUnchanged", testLogRows));
    suite.add(Testing::TestCase("JitTier/Select", testSelect));
    suite.add(Testing::TestCase("JitTier/FactsCancel", testFactsCancel));
#else
    (void)suite;
#endif
}
