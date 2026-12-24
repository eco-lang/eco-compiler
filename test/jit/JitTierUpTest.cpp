// The JIT can lower a busy unit again at a higher optimisation level and publish it while the program runs. If that
// went wrong, a program could give a wrong result, stop where it should have gone on without the better code, or hang
// at its exit. These tests load whole programs with tiering on and check what the engine did.
//
// A unit is a group of functions that are lowered and linked together. Tier 0 is a unit's first lowering, made here at
// -O0 unless a test says otherwise, and tier 1 the later one at `kTierUpLevel`. A call from another unit reaches a
// function through its slot, a word that holds the address of its current body once the unit is published, so
// publishing a unit at tier 1 here means redirecting its slots. A unit that has got there is `Hot`. One that the engine
// gives up on is `Abandoned` and stays at tier 0. A drain is a wait at the exit for the queued tier work.
//
// The fixture is `many_units_2000.mlir`: functions `f0` to `f1999` and a `main` that calls 50 of them through a table
// and returns the sum. Each function is a unit of its own. `kPinnedProgram` is a second, small program. The options
// come from `forcedOptions`, which selects forced mode: a unit that may tier is queued as soon as it is published and
// main has started, however little it runs. There is no object cache, speculation, loop swapping or call-target
// profile.
//
// An engine reserves state of the whole process, so each test that loads a program does so in a forked child. The tests
// `JitTier/ThreadCount and Eligible` and `JitTier/AbsorbablePredicate` load none and run in the test process. No test
// compares times with a limit, but a drain is limited to 120 s. Nothing limits a test as a whole, so a hang in the
// engine hangs it.
//
// Most tests need tiering to be available. That takes Linux x86-64 (see `TierOff::Platform`) and, as they leave the
// number of compile threads to the engine, at least two CPUs. On a Linux machine without these they are not skipped,
// but fail. On Windows none is registered, and `test/main.cpp` leaves the suite out on macOS.
//
// What the tests establish, by their names after `JitTier/`:
// - ThreadCount and Eligible: nine results of `tierThreadCount` and five of `tierEligible`.
// - AbsorbablePredicate: `absorbableLowerReason` is true for `Speculative` and `TierUp`, false for `Start` and
//   `Demand`.
// - ForcedAllHot: after a drain every queued unit is `Hot`, its slots hold the `__eco_hot.` bodies, and main gives its
//   result before and after.
// - SyncRunsTierOne: in sync mode each first call made after main started enters tier-1 code.
// - LinkBadAllocEnds125: `std::bad_alloc` just before a tier-1 link abandons that unit alone; just after the link it
//   ends the process with status 125 and a message.
// - FatalBeforeBackendEnds125: an LLVM fatal error at the start of a tier job ends the process in the same way.
// - TierZeroAbiUnstable: a unit whose tier-0 lowering changed an ABI is abandoned, and one line says so.
// - SlabReserveAbandons, LinkFailureAbandons: if the code slab is too small, or no tier-1 object can be linked, all
//   queued units are abandoned and main still gives its result.
// - ExitCancels: once `finishForExit` has returned, no tier work is in flight, and four tier counts and the tier time
//   are the same 200 ms later.
// - DestroyWithoutFinish: engines destroyed without `finishForExit` leave no tier work in flight.
// - OffReasons: the reasons `Level`, `Eager`, `OneThread` and `Default`, a bad `ECO_RUN_TIER`, and tiering from -O1.
// - IneligibleUnits: the data unit and a pinned unit do not tier; the other two units of the program do.
// - CountsUnchanged: the counts of first calls and tier-0 lowerings are those of a run without tiering.
// - LogRows and TierZeroUnchanged: the rows about tiering in the unit log, and tier-0 objects equal to those of a run
//   without tiering, under the sampling detector.
// - Select: a `TierSelection` narrows the set of units, and one with an unknown name fails the load.
// - FactsCancel: `prepareTier` and `lowerHot`, called directly, can be cancelled, and otherwise succeed.
//
// Among what is not tested: units found hot by a detector, tier work beside speculation, an LLVM fatal error inside the
// back end of a tier job, `prepareTier` cancelled halfway, and the reasons for no tiering that are not listed above.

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

/// Returns 1 from the enclosing function if `cond` is false, after printing its text and line on stderr.
///
/// It is for a scenario that runs in a forked child, whose result becomes the child's exit status. It is a macro so
/// that it can return from the scenario.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // the tests fork, which needs POSIX

using namespace std::chrono_literals;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::TierOff;
using eco::jit::TierPolicy;
using eco::jit::TierSeam;
using eco::jit::TierState;

/// What `main` of the program of `manyUnits` returns.
constexpr int64_t kManyUnitsResult = 1667225;

/// Returns the contents of the file at `path`, or an empty string if it cannot be read.
std::string readFile(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Returns the text of `many_units_2000.mlir`, or an empty string if it cannot be read. The reference stays valid until
/// the process exits.
///
/// The program has 2,000 functions that `main` can reach only through a table, and `main` calls 50 of them once each.
const std::string &manyUnits() {
    static const std::string text = readFile(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
    return text;
}

/// A program in which the unit of `vsum` is pinned, because `vsum` has a vector parameter.
///
/// A pinned unit cannot wait for a first call, so it is linked at the start, and it never tiers. `main` returns 84.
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

/// Runs `scenario` in a forked child, and fails the test with the child's stderr if the child ends in any way other
/// than by exiting with status 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Returns options for a load at -O0 with tiering on, in forced mode (`tierHotNs` 0) and without speculation.
///
/// It also changes the environment of the process, so call it in a child: `ECO_JIT_UNIT_MAX_OPS` is set to 0, which
/// gives each function of these programs a unit of its own, and `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS` and the variables
/// for the call census and the unit log are removed.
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

/// Loads the program in `text` with options `o`. Objects that `o` points to must outlive the result.
llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "tier-up"), o);
}

/// Declares `p` as the result of loading `text` with options `o`, or prints the error and returns 1 from the enclosing
/// function.
///
/// It expands to several statements, so it cannot be the body of an `if` without braces.
#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

/// Returns the unit of the function with public name `name`, which must be in the program. For any other name the
/// result is the unit of the first function.
uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Returns the number of units in each tier state, the data unit included. A state that no unit is in has no entry.
std::map<TierState, uint32_t> stateCounts(const LazyEngine &e) {
    std::map<TierState, uint32_t> n;
    for (uint32_t u = 0; u <= e.dataUnitId(); ++u) ++n[e.tierState(u)];
    return n;
}

/// A listener that records the names of the objects the engine links. Its functions may be called from several threads.
struct NameListener : eco::jit::JitObjectListener {
    std::mutex m;   ///< Guards `names`.
    std::vector<std::string> names;
    void objectLinked(const eco::jit::JitObject &o) override {
        std::lock_guard<std::mutex> lock(m);
        names.push_back(o.name);
    }
    /// Returns how many tier-1 objects, those named `eco-hot-...`, have been linked so far.
    size_t hot() {
        std::lock_guard<std::mutex> lock(m);
        size_t n = 0;
        for (const std::string &s : names) n += s.rfind("eco-hot-", 0) == 0 ? 1 : 0;
        return n;
    }
};

/// Returns the pieces of `s` between occurrences of `c`. An empty piece is kept, except at the end.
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

/// Creates a new directory under `/tmp` and returns a path prefix for unit logs in it, or an empty string if that
/// failed. Nothing removes the directory.
std::string unitLogPrefix() {
    char dir[] = "/tmp/eco-tier-up-XXXXXX";
    return mkdtemp(dir) ? std::string(dir) + "/u" : std::string();
}

/// Checks that forced mode brings every queued unit to tier 1.
///
/// After main and a drain, at least 50 units were queued, and all of them are `Hot`. As many `eco-hot-...` objects
/// were linked, and no unit was abandoned or cancelled. The slot of each of their functions holds the `__eco_hot.`
/// body, which is not the `__eco_body.` one. main returns the right result, and does so again when called through the
/// tier-1 bodies. The thread counts, the number of units that may tier and the process's `TierTestSnapshot` are
/// checked as well.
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
        // Units that are not `Hot` are passed over: their slots are not checked.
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
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // now through the tier-1 bodies
        const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
        CHILD_CHECK(snap.filled && snap.ran && snap.mainStarted && snap.drained && !snap.drainTimedOut);
        CHILD_CHECK(snap.published == t.tierPublished && snap.eligible == e.tierEligibleUnits());
        return 0;
    });
}

/// Checks that in sync mode, where a first call waits for its unit's tier-1 code, each first call enters that code.
///
/// The units published before main have no tier work left when `markMainStarted` returns. After that there are at
/// least 50 first calls, none enters tier 0, and the calls that entered tier-1 code are at least as many. No unit is
/// abandoned. The program then runs without sync mode and without a drain, and must enter tier-1 code less often.
/// That number depends on timing.
///
/// The check that no thread speculates says nothing about sync mode, because `forcedOptions` turns speculation off
/// already.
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
                // `markMainStarted` waited for the units published before it.
                CHILD_CHECK(atMain.tierPublished >= 1 && atMain.tierPublished == atMain.tierQueued);
                const uint64_t firstCalls = t.unitsLowered - atMain.unitsLowered;
                CHILD_CHECK(firstCalls >= 50);
                CHILD_CHECK(t.tierFirstCallsTier0 == 0);
                CHILD_CHECK(t.tierEntries >= firstCalls);
                CHILD_CHECK(t.tierPublished == t.tierQueued && t.tierAbandoned == 0);
                CHILD_CHECK(e.speculativeThreads() == 0);
                syncEntries = t.tierEntries;
                const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
                CHILD_CHECK(snap.sync && snap.entries == t.tierEntries && snap.firstCallsTier0 == 0);
            } else {
                CHILD_CHECK(t.tierFirstCallsTier0 == 0);   // it is counted only in sync mode
                asyncEntries = t.tierEntries;
            }
        }
        std::fprintf(stderr, "  first calls into tier-1 code: sync %llu, not sync %llu\n",
                     (unsigned long long)syncEntries, (unsigned long long)asyncEntries);
        CHILD_CHECK(syncEntries > asyncEntries);
        return 0;
    });
}

/// Checks what `std::bad_alloc` does on either side of a tier-1 link.
///
/// Thrown once before the link begins, it abandons that one unit, the other queued units are published, and main gives
/// its result. Thrown after the link, it ends the process with status 125 and a message that names the cause.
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
        p->finishForExit();   // the drain waits for the link that ends the process
        return 0;
    });
    TEST_ASSERT(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 125);
    TEST_ASSERT(r.stderrText.find("out of memory while linking its unit's tier-1 object") != std::string::npos);
    TEST_ASSERT(r.stderrText.find("JitTier: cannot lower or link ") != std::string::npos);
}

/// Checks that an LLVM fatal error at the start of a tier job, before its back end runs, ends the process with status
/// 125 and a message that holds LLVM's reason.
///
/// Such an error in the back end would be absorbed: the thread would stop and the unit stay at tier 0. Earlier the
/// thread may hold a lock of the MLIR context that all threads share, so the engine does not absorb it there (see
/// `absorbSpeculativeFatal`).
void testFatalBeforeBackend() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        eco::jit::installDefaultFatalHandlers("JitTier: ");
        LoadOptions o = forcedOptions();
        o.tierDrainLimit = 120s;
        // The hook is also called with this reason for the build of the tier-1 split facts, which is no unit's job.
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

/// Checks that `absorbableLowerReason` accepts `Speculative` and `TierUp` and refuses `Start` and `Demand`. `Eager` is
/// not tried.
void testAbsorbablePredicate() {
    using eco::jit::LowerReason;
    TEST_ASSERT(eco::jit::absorbableLowerReason(LowerReason::Speculative));
    TEST_ASSERT(eco::jit::absorbableLowerReason(LowerReason::TierUp));
    TEST_ASSERT(!eco::jit::absorbableLowerReason(LowerReason::Start));
    TEST_ASSERT(!eco::jit::absorbableLowerReason(LowerReason::Demand));
}

/// Checks that a unit whose tier-0 lowering changed the ABI of a function is not tiered.
///
/// The seam marks one unit so, the first with a number of 100 or more to be lowered. That unit ends `Abandoned` without
/// having been queued, every queued unit is published, and main gives its result. In a verbose run exactly one line
/// says that a unit is not tiered, and it names the function given by the seam.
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

/// Checks that a code slab smaller than `kTierSlabReserve` makes the engine refuse every tier-1 link.
///
/// All queued units, at least 50, are abandoned, and main gives its result. The run is not verbose, and stderr does not
/// contain `tier:`, which the line that a verbose run prints for an abandoned unit does.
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
    TEST_ASSERT(r.stderrText.find("tier:") == std::string::npos);
}

/// Checks that tier-1 objects that cannot be linked leave the program at tier 0.
///
/// The object transform cuts each `eco-hot-...` object to its first 40 bytes. All queued units, at least 50, are
/// abandoned, and main gives its result before and after that. The child exits normally.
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

/// Checks that tier work has ended when `finishForExit` returns, in a run without a drain.
///
/// At least 50 units were queued. No tier work is in flight after the call, and no unit is `Lowering` or `Linking`.
/// The numbers of units lowered, published, cancelled and abandoned, and the tier time, are the same 200 ms later. A
/// unit that no thread had taken stays `Queued`, so the units published, cancelled and abandoned may be fewer than
/// those queued. How many there are of each depends on timing, and the test does not require that any was cancelled.
/// main can run again.
void testExitCancels() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.eager = false;
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // publishes the 50 units it calls, which queues them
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
        CHILD_CHECK(p->entry() == kManyUnitsResult);   // it needs no unit that is not published
        return 0;
    });
}

/// Checks that engines can be destroyed right after main, without a call of `finishForExit`.
///
/// Three engines are made and destroyed in turn, and afterwards no tier work is in flight in the process. In the first
/// two rounds, in forced mode, units were queued. In the third the engine looks for hot units with its default
/// threshold, which this program does not reach, so no unit is queued.
void testDestroyWithoutFinish() {
    inChild([] {
        for (int round = 0; round < 3; ++round) {
            LoadOptions o = forcedOptions();
            if (round == 2) o.tierHotNs = std::nullopt;   // the default: units must be found hot
            LOAD_OR_FAIL(p, manyUnits(), o);
            p->engine->markMainStarted();
            CHILD_CHECK(p->entry() == kManyUnitsResult);
            // `p` is destroyed here, whatever is still queued or in flight.
        }
        CHILD_CHECK(eco::jit::UnitScheduler::tierWorkInFlightForTest() == 0);
        return 0;
    });
}

/// Checks when a load turns tiering off, and which reason it gives.
///
/// The cases are -O2 and -O3 (`Level`), eager mode (`Eager`), one compile thread (`OneThread`) and no request
/// (`Default`). In each, the engine has no tier threads and no monitor, queues no unit, and main gives its result. With
/// no request, the load also fails if `ECO_RUN_TIER` is `bogus`; the error is not looked at. A base level of -O1 with
/// two threads tiers, with one tier thread.
void testOffReasons() {
    inChild([] {
        // Loads and runs the program with `o`, and returns whether tiering was off for the reason `want`.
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
        // `TierOff::Census` cannot be tried here: `callCensusEnabled` reads the environment once in a process, and the
        // loads above have already asked it.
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
        // Level 1 is below `kTierUpLevel`, and two threads are enough, so this run tiers.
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

/// Checks `tierThreadCount` for nine combinations of threads, speculative threads and CPUs, and `tierEligible` at the
/// largest number of operations, one above it, for a pinned unit and for the data unit.
void testThreadCountAndEligible() {
    using eco::jit::tierThreadCount;
    TEST_ASSERT(tierThreadCount(8, 3, 12) == 2);    // at most `kTierThreadsMax`
    TEST_ASSERT(tierThreadCount(4, 3, 4) == 0);     // no thread is left over
    TEST_ASSERT(tierThreadCount(4, 1, 4) == 1);
    TEST_ASSERT(tierThreadCount(8, 0, 12) == 2);
    TEST_ASSERT(tierThreadCount(2, 0, 2) == 1);     // the limit from the CPUs is never below 1
    TEST_ASSERT(tierThreadCount(2, 1, 2) == 0);
    TEST_ASSERT(tierThreadCount(1, 0, 12) == 0);
    TEST_ASSERT(tierThreadCount(8, 7, 12) == 0);
    TEST_ASSERT(tierThreadCount(8, 3, 6) == 1);     // limited by the CPUs: 6 - 2 - 3
    TEST_ASSERT(eco::jit::tierEligible(1, false, false));
    TEST_ASSERT(eco::jit::tierEligible(eco::jit::kTierMaxUnitOps, false, false));
    TEST_ASSERT(!eco::jit::tierEligible(eco::jit::kTierMaxUnitOps + 1, false, false));
    TEST_ASSERT(!eco::jit::tierEligible(1, true, false));
    TEST_ASSERT(!eco::jit::tierEligible(1, false, true));
}

/// Checks which units of `kPinnedProgram` tier.
///
/// The data unit and the pinned unit of `vsum` may not, and are `Ineligible`; `vsum` still is after the run. The
/// units of `twice` and of main, whose public name is `eco_main`, may, and both are `Hot` after a drain. main gives
/// its result before and after.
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

/// Checks that tier work does not enter the counts of ordinary lowering.
///
/// A run without tiering and one in which at least 50 units were published at tier 1 have the same numbers of units and
/// functions lowered, of pauses, and of operations lowered before and after main started.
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

/// Checks the unit log of a run without tiering and of a forced one, and that both have the same tier-0 objects.
///
/// `events.csv` begins with a line that ends with the tier settings. It has one `tier` row for each unit published at
/// tier 1, with its times in order and a thread other than compile thread 0, and, if the run tiers, one `tier-check`
/// row with the totals. In `code.csv` a function with a tier-1 row also has a tier-0 row. `objects.csv` has as many
/// `hot` rows as there are `tier` rows, each for a unit that has a `tier` row. That the `hot` rows are for different
/// units is not checked. The forced run also writes `hot.csv`, of which only the first line is looked at. The hashes of
/// the `unit` rows, which are the tier-0 objects, are the same in both runs.
void testLogRows() {
    inChild([] {
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        std::map<std::string, std::string> unitSha[2];   // by run, from unit to the hash of its tier-0 object
        for (int on = 0; on < 2; ++on) {
            LoadOptions o = forcedOptions();
            if (!on) o.tier = TierPolicy::Off;
            o.tierDrainLimit = 120s;
            // A detector that counts, as the default one does, adds counters to the tier-0 code and fields to the end
            // of the log's first line. Sampling does neither, so the runs can be compared.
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
                // Cut here, because `splitOn` drops an empty last cell.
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
                    CHILD_CHECK(std::stoi(cells[8]) >= 1);        // tier jobs are not lowered on compile thread 0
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

            // A tier-1 row is a second row for its function.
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

            // Tier-1 objects have `hot` rows, and tier-0 objects `unit` rows.
            const std::vector<std::string> objects = splitOn(readFile(pre + ".objects.csv"), '\n');
            size_t hotObjects = 0;
            for (size_t k = 1; k < objects.size(); ++k) {
                const std::vector<std::string> c = splitOn(objects[k], ',');
                CHILD_CHECK(c.size() >= 7);   // the stubs' row has an empty last cell, the hash
                if (c[0] == "hot") {
                    ++hotObjects;
                    CHILD_CHECK(hotUnits.count(c[1]) == 1 && std::stoull(c[3]) > 0);
                } else if (c[0] == "unit") {
                    unitSha[on][c[1]] = c.back();
                }
            }
            CHILD_CHECK(hotObjects == tierRows);
            // Forced mode does not need the sampler, but it runs all the same and leaves its file.
            if (on) {
                const std::string hot = readFile(pre + ".hot.csv");
                CHILD_CHECK(hot.rfind("# eco-run hot samples v1 ", 0) == 0);
                CHILD_CHECK(hot.find(" theta_ms=0 tier1_s=") != std::string::npos);
            }
        }
        CHILD_CHECK(unitSha[0].size() >= 50 && unitSha[0] == unitSha[1]);
        return 0;
    });
}

/// Checks that a `TierSelection` narrows the set of units that tier in forced mode.
///
/// `Half` publishes at least one unit at tier 1 but fewer than without a selection, and `Heads` with `eco_main` only
/// main's unit. A head that is no function of the program fails the load with an error that names it.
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

/// Checks `prepareTier` and `lowerHot`, called directly on an engine that does not tier.
///
/// `prepareTier` gets the whole-program facts that tier-1 lowering needs. With `cancel` already set it fails, and a
/// second call without it succeeds. `lowerHot` then lowers main's unit, and with its own flag already set it reports
/// `Cancelled`. None of these calls publishes anything, which the test does not check.
void testFactsCancel() {
    inChild([] {
        LoadOptions o = forcedOptions();
        o.tier = TierPolicy::Off;
        LOAD_OR_FAIL(p, manyUnits(), o);
        LazyEngine &e = *p->engine;
        std::atomic<bool> cancel{true};
        const eco::SplitFactsParams base = eco::splitFactsParamsForLevel(0);
        const eco::SplitFactsParams tier = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        const bool same = base.imports == tier.imports && base.leafMaxOps == tier.leafMaxOps &&
                          base.soloThreshold == tier.soloThreshold;
        CHILD_CHECK(!same);   // else `prepareTier` would have nothing to build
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

// `JitTests.hpp` declares this function. On Windows it adds nothing.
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
