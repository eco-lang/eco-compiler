// The lazy JIT's scheduler (plans/eco-run-jit-05-lazy-engine.md, Design 12, step 8). See
// JitTests.hpp.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/jit/EcoUnitScheduler.h"

#include <atomic>
#include <cstdio>
#include <functional>
#include <new>
#include <memory>
#include <mutex>
#include <chrono>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using eco::jit::UnitScheduler;
using eco::jit::UnitState;
using namespace std::chrono_literals;

// A scheduler whose `Lower` runs `work` (Lowered on true, Failed on false) and whose `Publish`
// succeeds: 05's one-callback shape.
std::unique_ptr<UnitScheduler> makeScheduler(uint32_t units, unsigned threads,
                                             const eco::jit::CompileThreadHooks &hooks,
                                             std::function<bool(uint32_t, uint32_t)> work) {
    return std::make_unique<UnitScheduler>(
        units, threads, eco::jit::kCompileThreadStackBytes, hooks,
        [work](uint32_t u, uint32_t r, eco::jit::LowerReason, const std::atomic<bool> *) {
            eco::jit::LowerOutcome o;
            o.result = work(u, r) ? eco::jit::LowerResult::Lowered : eco::jit::LowerResult::Failed;
            return o;
        },
        [](uint32_t, uint32_t) { return true; });
}

std::atomic<int> gStarted{0}, gEnding{0};
void onThreadStarted() { ++gStarted; }
void onThreadEnding() { ++gEnding; }

// A demand of a published unit returns at once; two demands of one unit, from two threads, make
// it once; the totals add up.
void testDemandMakesOnce() {
    std::atomic<int> made{0};
    std::vector<std::atomic<int>> perUnit(4);
    auto sp = makeScheduler(4, 3, {}, [&](uint32_t u, uint32_t) {
        ++made;
        ++perUnit[u];
        std::this_thread::sleep_for(20ms);
        return true;
    });
    UnitScheduler &s = *sp;
    s.setPlanTotals(7, 4, 100);
    std::thread other([&] { s.demand(2, 5); });
    s.demand(2, 6);
    other.join();
    TEST_ASSERT(perUnit[2] == 1);
    TEST_ASSERT(s.state(2) == UnitState::Published);
    s.demand(2, 6);   // already published: no new work
    TEST_ASSERT(made == 1);
    TEST_ASSERT(s.state(0) == UnitState::NotStarted);
    s.recordUnit(2, 30, 5ms);
    s.markMainStarted();
    s.recordUnit(1, 10, 1ms);
    s.recordPause(3ms);
    s.recordPause(1ms);
    eco::jit::LazyTotals t = s.totals();
    TEST_ASSERT(t.functions == 7 && t.units == 4 && t.opsPlanned == 100);
    TEST_ASSERT(t.unitsLowered == 2 && t.functionsLowered == 3);
    TEST_ASSERT(t.opsLoweredBeforeMain == 30 && t.opsLoweredAfterMain == 10);
    TEST_ASSERT(t.unitsLoweredBeforeMain == 1 && t.functionsLoweredBeforeMain == 2);
    TEST_ASSERT(t.pauses == 2 && t.pausesBeforeMain == 0);
    TEST_ASSERT(t.pauseMax == std::chrono::steady_clock::duration(3ms));
    TEST_ASSERT(t.unitTime == std::chrono::steady_clock::duration(6ms));
}

// runAll makes every listed unit once and reports a failure.
void testRunAllReportsFailure() {
    std::vector<std::atomic<int>> perUnit(10);
    std::atomic<uint32_t> requesterSeen{0};
    auto sp = makeScheduler(10, 4, {}, [&](uint32_t u, uint32_t r) {
        ++perUnit[u];
        requesterSeen = r;
        return u != 7;
    });
    UnitScheduler &s = *sp;
    std::vector<uint32_t> first{0, 1, 2, 3};
    TEST_ASSERT(s.runAll(first));
    TEST_ASSERT(requesterSeen == eco::jit::kNoRequester);
    std::vector<uint32_t> all{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    TEST_ASSERT(!s.runAll(all));
    for (int u = 0; u < 10; ++u) TEST_ASSERT(perUnit[u] == 1);
    TEST_ASSERT(s.state(7) == UnitState::Failed);
    TEST_ASSERT(s.state(8) == UnitState::Published);
}

// finishForExit returns only after the unit in flight is published, and afterwards no unit is
// taken.
void testFinishForExitWaitsForInFlight() {
    std::atomic<bool> inside{false}, finished{false};
    std::atomic<int> made{0};
    auto sp = makeScheduler(3, 2, {}, [&](uint32_t, uint32_t) {
        inside = true;
        std::this_thread::sleep_for(150ms);
        ++made;
        return true;
    });
    UnitScheduler &s = *sp;
    std::thread mutator([&] { s.demand(0, 0); });
    while (!inside) std::this_thread::yield();
    auto t0 = std::chrono::steady_clock::now();
    s.finishForExit();
    finished = true;
    TEST_ASSERT(made == 1);
    TEST_ASSERT(s.state(0) == UnitState::Published);
    TEST_ASSERT(std::chrono::steady_clock::now() - t0 > 50ms);
    mutator.join();
    s.finishForExit();   // idempotent
    TEST_ASSERT(s.state(1) == UnitState::NotStarted);
    TEST_ASSERT(made == 1);
}

// Every compile thread calls threadStarted once and threadEnding once.
void testThreadHooks() {
    gStarted = 0;
    gEnding = 0;
    {
        eco::jit::CompileThreadHooks hooks;
        hooks.threadStarted = &onThreadStarted;
        hooks.threadEnding = &onThreadEnding;
        auto sp = makeScheduler(2, 5, hooks, [](uint32_t, uint32_t) { return true; });
        UnitScheduler &s = *sp;
        TEST_ASSERT(s.threads() == 5);
        std::vector<uint32_t> all{0, 1};
        TEST_ASSERT(s.runAll(all));
    }
    TEST_ASSERT(gStarted == 5);
    TEST_ASSERT(gEnding == 5);
    TEST_ASSERT(eco::jit::effectiveJitThreads(0) >= 1);
    TEST_ASSERT(eco::jit::effectiveJitThreads(0) <= eco::jit::kDefaultJitThreadsCap);
    TEST_ASSERT(eco::jit::effectiveJitThreads(3) == 3);
    TEST_ASSERT(eco::jit::effectiveJitThreads(1000) == eco::jit::kMaxJitThreads);
}

// A compile thread has the stack the scheduler asked for: a 4 MiB array on its stack is fine.
void testCompileThreadStack() {
    std::atomic<bool> ok{false};
    auto sp = makeScheduler(1, 1, {}, [&](uint32_t, uint32_t) {
        volatile char big[4 << 20];
        big[0] = 1;
        big[sizeof big - 1] = 2;
        ok = big[0] + big[sizeof big - 1] == 3;
        return true;
    });
    UnitScheduler &s = *sp;
    s.demand(0, 0);
    TEST_ASSERT(ok);
}

using eco::jit::LowerOutcome;
using eco::jit::LowerReason;
using eco::jit::LowerResult;

/**
 * A fake engine for the speculation rows: counts lowerings and publications per unit, by
 * reason, and can make chosen units fail their speculative lowering or block in it.
 */
struct FakeEngine {
    explicit FakeEngine(uint32_t units) : lowered(units), specLowered(units), published(units) {}
    std::vector<std::atomic<int>> lowered, specLowered, published;
    std::atomic<int> specFailUnit{-1};       // this unit's speculative lowering fails
    std::atomic<int> slowUnit{-1};           // this unit's speculative lowering waits for `release`
    std::atomic<int> throwUnit{-1};          // this unit's speculative lowering throws bad_alloc
    std::atomic<int> absorbUnit{-1};         // this unit's speculative lowering hits a fatal error
    std::atomic<int> specSleepMs{0};         // every other speculative lowering takes this long
    std::atomic<bool> ignoreCancel{false};   // the slow unit waits for `release` only
    std::atomic<bool> slowBegun{false}, release{false};
    std::atomic<UnitScheduler *> scheduler{nullptr};   // for absorbUnit
    std::vector<uint32_t> specOrder;         // speculative lowerings in order (guarded by orderMutex)
    std::mutex orderMutex;

    LowerOutcome lower(uint32_t u, LowerReason why, const std::atomic<bool> *cancel) {
        if (why == LowerReason::Speculative) {
            {
                std::lock_guard<std::mutex> lock(orderMutex);
                specOrder.push_back(u);
            }
            if ((int)u == slowUnit) {
                slowBegun = true;
                auto stop = [&] { return !ignoreCancel && cancel && cancel->load(); };
                while (!release && !stop()) std::this_thread::sleep_for(1ms);
                if (stop()) return {LowerResult::Cancelled, 0};
            } else if (specSleepMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(specSleepMs.load()));
            }
            if ((int)u == throwUnit) throw std::bad_alloc();
            if ((int)u == absorbUnit) scheduler.load()->absorbFatalOnThisThread();   // parks
            if ((int)u == specFailUnit) return {LowerResult::Failed, 0};
            ++specLowered[u];
        }
        ++lowered[u];
        return {LowerResult::Lowered, 1};
    }
};

std::unique_ptr<UnitScheduler> specScheduler(FakeEngine &f, uint32_t units, unsigned threads,
                                             uint64_t heldBytes,
                                             std::function<bool(unsigned)> admit = nullptr) {
    eco::jit::SpeculationOptions spec;
    spec.policy = eco::jit::SpeculatePolicy::Plan;
    spec.speculativeThreads = threads - 1;
    spec.heldBytes = heldBytes;
    spec.admit = std::move(admit);
    return std::make_unique<UnitScheduler>(
        units, threads, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
        [&f](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *cancel) {
            return f.lower(u, why, cancel);
        },
        [&f](uint32_t u, uint32_t) {
            ++f.published[u];
            return true;
        },
        std::move(spec));
}

// Waits up to 10 s for `cond`.
bool waitFor(const std::function<bool()> &cond) {
    for (int i = 0; i < 10000 && !cond(); ++i) std::this_thread::sleep_for(1ms);
    return cond();
}

// A held unit's first call publishes it without lowering it again.
void testHeldUnitPublishes() {
    FakeEngine f(6);
    auto s = specScheduler(f, 6, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 6; }));
    TEST_ASSERT(s->state(3) == UnitState::Held);
    s->demand(3, 9);
    TEST_ASSERT(s->state(3) == UnitState::Published);
    TEST_ASSERT(f.lowered[3] == 1 && f.published[3] == 1);
    TEST_ASSERT(s->speculationNote(3) == eco::jit::SpeculationNote::Held);
    TEST_ASSERT(s->totals().specUsed == 1);
}

// A first call of a unit a speculative job is lowering waits for that job: the unit is lowered
// once and published by Publish.
void testJoinedDemand() {
    FakeEngine f(4);
    f.slowUnit = 0;
    auto s = specScheduler(f, 4, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
    std::thread releaser([&] {
        std::this_thread::sleep_for(50ms);
        f.release = true;
    });
    s->demand(0, 7);
    releaser.join();
    TEST_ASSERT(s->state(0) == UnitState::Published);
    TEST_ASSERT(f.lowered[0] == 1 && f.published[0] == 1);
    TEST_ASSERT(s->speculationNote(0) == eco::jit::SpeculationNote::Joined);
}

// A unit whose speculative lowering failed is lowered once more on its first call.
void testFailedSpeculationLowersOnDemand() {
    FakeEngine f(4);
    f.specFailUnit = 1;
    auto s = specScheduler(f, 4, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specFailed == 1 && s->totals().specLowered == 3; }));
    TEST_ASSERT(s->state(1) == UnitState::NotStarted);
    s->demand(1, 1);
    TEST_ASSERT(s->state(1) == UnitState::Published);
    TEST_ASSERT(f.lowered[1] == 1 && f.specLowered[1] == 0);   // the failed one counted nothing
    TEST_ASSERT(s->speculationNote(1) == eco::jit::SpeculationNote::Failed);
}

// The held budget stops speculation at the cap; publishing makes room again.
void testHeldBudget() {
    FakeEngine f(10);
    auto s = specScheduler(f, 10, 2, 3);   // each held unit counts one byte
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 3; }));
    std::this_thread::sleep_for(120ms);
    TEST_ASSERT(s->totals().specLowered == 3);
    TEST_ASSERT(s->totals().heldPeakBytes == 3);
    s->demand(0, 0);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 4; }));
}

// While admission says no, no speculative job starts; once it says yes, jobs start.
void testAdmission() {
    FakeEngine f(5);
    std::atomic<bool> allow{false};
    auto s = specScheduler(f, 5, 3, 0, [&](unsigned) { return allow.load(); });
    s->markMainStarted();
    std::this_thread::sleep_for(100ms);
    TEST_ASSERT(s->totals().specLowered == 0);
    allow = true;
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 5; }));
}

// Seeded units come first, in the order given.
void testSeedsFirst() {
    FakeEngine f(10);
    auto s = specScheduler(f, 10, 2, 0);
    std::vector<uint32_t> seeds{7, 3};
    s->seedSpeculation(seeds);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 10; }));
    std::lock_guard<std::mutex> lock(f.orderMutex);
    TEST_ASSERT(f.specOrder.size() >= 3 && f.specOrder[0] == 7 && f.specOrder[1] == 3 &&
                f.specOrder[2] == 0);
}

std::atomic<int> gSpecEnding{0};
void onSpecThreadEnding() { ++gSpecEnding; }

// finishForExit cancels a running speculative job, returns once it stopped, and the compile
// threads stay alive (blocked) until the scheduler is destroyed.
void testExitCancelsSpeculation() {
    FakeEngine f(4);
    f.slowUnit = 0;
    gSpecEnding = 0;
    eco::jit::SpeculationOptions spec;
    spec.policy = eco::jit::SpeculatePolicy::Plan;
    spec.speculativeThreads = 1;
    eco::jit::CompileThreadHooks hooks;
    hooks.threadEnding = &onSpecThreadEnding;
    {
        UnitScheduler s(
            4, 2, eco::jit::kCompileThreadStackBytes, hooks,
            [&f](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *c) {
                return f.lower(u, why, c);
            },
            [&f](uint32_t u, uint32_t) {
                ++f.published[u];
                return true;
            },
            spec);
        s.markMainStarted();
        TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
        eco::jit::ExitWait w = s.finishForExit();
        TEST_ASSERT(w.first && w.jobsWaited == 1);
        TEST_ASSERT(s.totals().specCancelled == 1);
        TEST_ASSERT(s.state(0) == UnitState::NotStarted);
        std::this_thread::sleep_for(20ms);
        TEST_ASSERT(gSpecEnding == 0);
        TEST_ASSERT(!s.finishForExit().first);
    }
    TEST_ASSERT(gSpecEnding == 2);
}

// Runs `scenario` in a forked child with a 20 s alarm and returns the result.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
ForkedChild::ChildResult inChild(const std::function<int()> &scenario) {
    return ForkedChild::runInChild([&] {
        alarm(20);   // a hang fails the case instead of the suite
        return scenario();
    });
}
#endif

// Fails unless the child exited 0.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void expectChildOk(const ForkedChild::ChildResult &r) {
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// A first call that joined a speculative job finishes when finishForExit runs: the job is not
// cancelled, it is published, and finishForExit returns only after it (06 review S12.1).
void testJoinedJobAtExitIsPublished() {
    FakeEngine f(4);
    f.slowUnit = 0;
    auto s = specScheduler(f, 4, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
    std::atomic<bool> called{false}, finished{false};
    std::thread caller([&] {
        s->demand(0, 7);
        called = true;
    });
    TEST_ASSERT(waitFor([&] { return s->speculationNote(0) == eco::jit::SpeculationNote::Joined; }));
    std::thread exiter([&] {
        s->finishForExit();
        finished = true;
    });
    std::this_thread::sleep_for(30ms);
    TEST_ASSERT(!finished.load() && !called.load());   // both wait for the joined job
    f.release = true;
    caller.join();
    exiter.join();
    TEST_ASSERT(s->state(0) == UnitState::Published);
    TEST_ASSERT(f.lowered[0] == 1 && f.published[0] == 1);
    TEST_ASSERT(s->totals().specCancelled == 0);
}

// A joined speculative job that fails is lowered again for the waiting call, once (S12.2).
void testJoinedJobThatFails() {
    FakeEngine f(4);
    f.slowUnit = 0;
    f.specFailUnit = 0;
    auto s = specScheduler(f, 4, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
    std::thread releaser([&] {
        waitFor([&] { return s->speculationNote(0) == eco::jit::SpeculationNote::Joined; });
        f.release = true;
    });
    s->demand(0, 3);
    releaser.join();
    TEST_ASSERT(s->state(0) == UnitState::Published);
    TEST_ASSERT(f.lowered[0] == 1 && f.specLowered[0] == 0 && f.published[0] == 1);
    TEST_ASSERT(s->speculationNote(0) == eco::jit::SpeculationNote::Failed);
}

// A joined speculative job whose thread absorbs a fatal error (and parks) is lowered again for
// the waiting call, once (S12.2).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testJoinedJobAbsorbed() {
    expectChildOk(inChild([] {
        FakeEngine f(4);
        f.slowUnit = 0;
        f.absorbUnit = 0;
        auto s = specScheduler(f, 4, 3, 0);
        f.scheduler = s.get();
        s->markMainStarted();
        CHILD_CHECK(waitFor([&] { return f.slowBegun.load(); }));
        std::thread releaser([&] {
            waitFor([&] { return s->speculationNote(0) == eco::jit::SpeculationNote::Joined; });
            f.release = true;
        });
        s->demand(0, 3);
        releaser.join();
        CHILD_CHECK(s->state(0) == UnitState::Published);
        CHILD_CHECK(f.lowered[0] == 1 && f.published[0] == 1);
        CHILD_CHECK(s->totals().specFatal == 1);
        std::_Exit(0);   // a parked thread stays; do not destroy the scheduler under it
    }));
}
#endif

// Policy Refs: finishForExit waits for (and cancels) the reference graph's build, so no compile
// thread works after it returns (06 review S3).
void testExitWaitsForRefsBuild() {
    FakeEngine f(4);
    std::atomic<bool> buildBegun{false}, buildReturned{false}, sawCancel{false};
    eco::jit::SpeculationOptions spec;
    spec.policy = eco::jit::SpeculatePolicy::Refs;
    spec.speculativeThreads = 1;
    spec.buildRefs = [&](const std::atomic<bool> &cancel) {
        buildBegun = true;
        for (int i = 0; i < 2000 && !cancel.load(); ++i) std::this_thread::sleep_for(1ms);
        sawCancel = cancel.load();
        buildReturned = true;
        return std::vector<std::vector<uint32_t>>(4);
    };
    UnitScheduler s(
        4, 2, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
        [&f](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *c) {
            return f.lower(u, why, c);
        },
        [&f](uint32_t u, uint32_t) {
            ++f.published[u];
            return true;
        },
        spec);
    s.markMainStarted();
    TEST_ASSERT(waitFor([&] { return buildBegun.load(); }));
    s.finishForExit();
    TEST_ASSERT(buildReturned.load());
    TEST_ASSERT(sawCancel.load());
}

// finishForExit called on a compile thread inside its own item (a unit's code exiting through
// the before-exit hook) returns instead of waiting for itself (06 review S4).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testFinishForExitOnCompileThread() {
    expectChildOk(inChild([] {
        std::unique_ptr<UnitScheduler> s;
        std::atomic<bool> returned{false};
        s = std::make_unique<UnitScheduler>(
            2, 2, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
            [](uint32_t, uint32_t, LowerReason, const std::atomic<bool> *) {
                return LowerOutcome{LowerResult::Lowered, 1};
            },
            [&](uint32_t, uint32_t) {
                s->finishForExit();
                returned = true;
                return true;
            });
        s->demand(0, 0);
        CHILD_CHECK(returned.load());
        CHILD_CHECK(s->state(0) == UnitState::Published);
        return 0;
    }));
}
#endif

// A std::bad_alloc thrown by a speculative job is a failed speculative lowering: the unit is
// lowered again on its first call; nothing terminates (06 review S8, HEAP_103).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testSpeculativeBadAllocIsAbsorbed() {
    expectChildOk(inChild([] {
        FakeEngine f(4);
        f.throwUnit = 2;
        auto s = specScheduler(f, 4, 2, 0);
        s->markMainStarted();
        CHILD_CHECK(waitFor([&] { return s->totals().specFailed == 1 && s->totals().specLowered == 3; }));
        s->demand(2, 2);
        CHILD_CHECK(s->state(2) == UnitState::Published);
        CHILD_CHECK(f.lowered[2] == 1);
        return 0;
    }));
}
#endif

// A demand of a unit not in flight after finishForExit ends the process with 125 and a line
// (review finding F7), instead of hanging.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testDemandAfterExitEnds() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        auto sp = makeScheduler(3, 1, {}, [](uint32_t, uint32_t) { return true; });
        sp->finishForExit();
        sp->demand(1, 1);
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("a demand after finishForExit did not end with 125: " + std::to_string(r.status));
    if (r.stderrText.find("a function was called after the JIT stopped for exit") == std::string::npos)
        TEST_FAIL("no message: " + r.stderrText);
}
#endif

// A scheduler with the bounds of bounded speculation: `policy`, `threads - 1` speculative
// threads, `reach` and `quiet`, and for Refs the reference graph `graph` and, when `deep` is
// not empty, the graph followed beyond the first step.
std::unique_ptr<UnitScheduler> boundedScheduler(FakeEngine &f, uint32_t units, unsigned threads,
                                                eco::jit::SpeculatePolicy policy, uint32_t reach,
                                                std::chrono::steady_clock::duration quiet,
                                                std::vector<std::vector<uint32_t>> graph = {},
                                                std::vector<std::vector<uint32_t>> deep = {}) {
    eco::jit::SpeculationOptions spec;
    spec.policy = policy;
    spec.speculativeThreads = threads - 1;
    spec.reach = reach;
    spec.quiet = quiet;
    spec.buildRefs = [graph](const std::atomic<bool> &) { return graph; };
    if (!deep.empty())
        spec.buildDeepRefs = [deep](const std::atomic<bool> &) { return deep; };
    return std::make_unique<UnitScheduler>(
        units, threads, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
        [&f](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *cancel) {
            return f.lower(u, why, cancel);
        },
        [&f](uint32_t u, uint32_t) {
            ++f.published[u];
            return true;
        },
        std::move(spec));
}

// The decision functions of bounded speculation: armed until `quiet` has passed since the
// latest first call; a unit is within reach up to `reach` reference steps. The defaults bound
// nothing.
void testBoundDecisions() {
    using D = std::chrono::steady_clock::duration;
    const D q = std::chrono::milliseconds(300);
    TEST_ASSERT(eco::jit::speculationArmed(D::zero(), q));
    TEST_ASSERT(eco::jit::speculationArmed(q - std::chrono::nanoseconds(1), q));
    TEST_ASSERT(!eco::jit::speculationArmed(q, q));
    TEST_ASSERT(!eco::jit::speculationArmed(std::chrono::hours(1), q));
    TEST_ASSERT(!eco::jit::speculationArmed(D::zero(), D::zero()));
    // The window: `quiet`, or the percentage of the time from main to the first call if longer.
    TEST_ASSERT(eco::jit::speculationQuietWindow(D::zero(), q, 10) == q);
    TEST_ASSERT(eco::jit::speculationQuietWindow(std::chrono::seconds(2), q, 10) == q);
    TEST_ASSERT(eco::jit::speculationQuietWindow(std::chrono::seconds(60), q, 10) ==
                D(std::chrono::seconds(6)));
    TEST_ASSERT(eco::jit::speculationQuietWindow(std::chrono::seconds(60), q, 0) == q);
    eco::jit::SpeculationOptions unbounded;
    const D never = eco::jit::speculationQuietWindow(std::chrono::hours(1), unbounded.quiet,
                                                     unbounded.quietPercent);
    TEST_ASSERT(eco::jit::speculationArmed(std::chrono::hours(24 * 365), never));
    TEST_ASSERT(eco::jit::withinSpeculationReach(1, 2));
    TEST_ASSERT(eco::jit::withinSpeculationReach(2, 2));
    TEST_ASSERT(!eco::jit::withinSpeculationReach(3, 2));
    TEST_ASSERT(!eco::jit::withinSpeculationReach(1, 0));
    TEST_ASSERT(eco::jit::withinSpeculationReach(UINT32_MAX - 1, unbounded.reach));
}

// Policy Refs with reach 2 on a chain 0 -> 1 -> ... -> 9: after the first call of unit 0 only
// units 1 and 2 are lowered ahead; the first call of held unit 2 re-arms the reach from it
// (units 3 and 4), and nothing beyond is ever started.
void testReachBound() {
    constexpr uint32_t n = 10;
    std::vector<std::vector<uint32_t>> chain(n);
    for (uint32_t u = 0; u + 1 < n; ++u) chain[u] = {u + 1};
    FakeEngine f(n);
    auto s = boundedScheduler(f, n, 2, eco::jit::SpeculatePolicy::Refs, 2,
                              eco::jit::SpeculationOptions{}.quiet, chain);
    s->markMainStarted();
    s->demand(0, 0);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 2; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 2);
    TEST_ASSERT(s->state(1) == UnitState::Held && s->state(2) == UnitState::Held);
    TEST_ASSERT(s->state(3) == UnitState::NotStarted);
    s->demand(2, 2);   // a held unit's first call
    TEST_ASSERT(s->state(2) == UnitState::Published && f.lowered[2] == 1);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 4; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 4);
    TEST_ASSERT(s->state(3) == UnitState::Held && s->state(4) == UnitState::Held);
    TEST_ASSERT(s->state(5) == UnitState::NotStarted);
    std::lock_guard<std::mutex> lock(f.orderMutex);
    TEST_ASSERT((f.specOrder == std::vector<uint32_t>{1, 2, 3, 4}));
}

// Policy Refs with a deep graph, reach 3: the references of a published unit come from the
// first graph (depth 1), those of a held unit from the deep one (depths 2 and 3). Unit 0's first
// call offers 1 and 2; held 1 offers only 3 (its deep list), not 4; held 3 offers only 5, not 6;
// held 5 (depth 3) offers nothing (7 would be depth 4). The first call of held unit 3 offers its
// first-graph list afresh at depth 1: 6 (5 is held already).
void testDeepRefs() {
    constexpr uint32_t n = 10;
    std::vector<std::vector<uint32_t>> near(n), deep(n);
    near[0] = {1, 2};
    near[1] = {3, 4};
    near[3] = {5, 6};
    near[5] = {7};
    deep[0] = {9};
    deep[1] = {3};
    deep[3] = {5};
    deep[5] = {7};
    FakeEngine f(n);
    auto s = boundedScheduler(f, n, 2, eco::jit::SpeculatePolicy::Refs, 3,
                              eco::jit::SpeculationOptions{}.quiet, near, deep);
    s->markMainStarted();
    s->demand(0, 0);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 4; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 4);
    for (uint32_t u : {1u, 2u, 3u, 5u})
        TEST_ASSERT(s->state(u) == UnitState::Held);
    for (uint32_t u : {4u, 6u, 7u, 8u, 9u})
        TEST_ASSERT(s->state(u) == UnitState::NotStarted);
    s->demand(3, 3);   // a held unit's first call
    TEST_ASSERT(s->state(3) == UnitState::Published && f.lowered[3] == 1);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 5; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 5);
    TEST_ASSERT(s->state(6) == UnitState::Held);
    TEST_ASSERT(s->state(4) == UnitState::NotStarted && s->state(7) == UnitState::NotStarted);
}

// Every policy goes quiet: once `quiet` has passed since the latest first call, no new
// speculative job starts; the job in flight then still ends (Held, not cancelled); a first
// call re-arms speculation; finishForExit drains a quiet scheduler at once.
void testQuietStop() {
    constexpr uint32_t n = 60;
    FakeEngine f(n);
    f.slowUnit = 3;   // units 0-2 are lowered, then unit 3 waits for `release`
    f.ignoreCancel = true;
    f.specSleepMs = 5;
    auto s = boundedScheduler(f, n, 2, eco::jit::SpeculatePolicy::Plan, UINT32_MAX, 150ms);
    s->markMainStarted();
    s->demand(59, 1);   // the first call: the quiet window counts from here
    TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
    std::this_thread::sleep_for(250ms);   // quiet: 150 ms without a first call
    f.release = true;
    TEST_ASSERT(waitFor([&] { return s->state(3) == UnitState::Held; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 4);
    TEST_ASSERT(s->totals().specCancelled == 0);
    TEST_ASSERT(s->state(4) == UnitState::NotStarted);
    s->demand(50, 1);   // a first call re-arms speculation
    TEST_ASSERT(s->state(50) == UnitState::Published);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered > 4; }));
    // Quiet again after another 150 ms: speculation stops well short of the 60 units.
    std::this_thread::sleep_for(400ms);
    const uint32_t stopped = s->totals().specLowered;
    TEST_ASSERT(stopped < n - 2);
    std::this_thread::sleep_for(100ms);
    TEST_ASSERT(s->totals().specLowered == stopped);
    eco::jit::ExitWait w = s->finishForExit();
    TEST_ASSERT(w.first && w.jobsWaited == 0);   // nothing to wait for: speculation had stopped
}

// The speculative-role callback runs once on each speculative thread (1..S), before the
// reference graph build and before that thread's first speculative job, and never on thread 0
// or on a thread above S.
void testSpeculativeRoleFirst() {
    struct Event { int thread; char what; };   // 'r' role, 'b' build, 'l' speculative lowering
    std::mutex m;
    std::vector<Event> events;
    auto note = [&](char what) {
        std::lock_guard<std::mutex> lock(m);
        events.push_back({UnitScheduler::currentThreadNumber(), what});
    };
    constexpr uint32_t n = 40;
    std::vector<std::vector<uint32_t>> graph(n);
    for (uint32_t u = 1; u < n; ++u) graph[0].push_back(u);
    eco::jit::SpeculationOptions spec;
    spec.policy = eco::jit::SpeculatePolicy::Refs;
    spec.speculativeThreads = 2;   // of 4 threads: thread 3 stays idle after main
    spec.enterSpeculativeRole = [&] { note('r'); };
    spec.buildRefs = [&](const std::atomic<bool> &) {
        note('b');
        return graph;
    };
    std::atomic<int> specLowered{0};
    UnitScheduler s(
        n, 4, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
        [&](uint32_t, uint32_t, LowerReason why, const std::atomic<bool> *) {
            if (why == LowerReason::Speculative) {
                note('l');
                ++specLowered;
                std::this_thread::sleep_for(1ms);
            }
            return LowerOutcome{LowerResult::Lowered, 1};
        },
        [](uint32_t, uint32_t) { return true; }, std::move(spec));
    s.markMainStarted();
    s.demand(0, 0);
    TEST_ASSERT(waitFor([&] { return specLowered == (int)n - 1; }));
    s.finishForExit();
    std::lock_guard<std::mutex> lock(m);
    int roles[4] = {0, 0, 0, 0};
    bool entered[4] = {false, false, false, false};
    for (const Event &e : events) {
        TEST_ASSERT(e.thread >= 0 && e.thread < 4);
        if (e.what == 'r') {
            ++roles[e.thread];
            entered[e.thread] = true;
        } else {
            TEST_ASSERT(entered[e.thread]);   // build or job only after the role was entered
        }
    }
    TEST_ASSERT(roles[0] == 0 && roles[3] == 0);
    TEST_ASSERT(roles[1] == 1);
    TEST_ASSERT(roles[2] <= 1);
}

// ---------------------------------------------------------------------------------------------
// Tier-up (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106)

using eco::jit::TierLowerResult;
using eco::jit::TierOptions;
using eco::jit::TierPolicy;
using eco::jit::TierState;

/**
 * A fake engine for the tier rows: counts tier lowerings and publications per unit, records the
 * compile thread each ran on and the order of the lowerings, and can hold, fail or throw.
 */
struct TierFake {
    explicit TierFake(uint32_t units)
        : tierLowered(units), tierPublished(units), demandLowered(units), units(units) {}
    std::vector<std::atomic<int>> tierLowered, tierPublished, demandLowered;
    uint32_t units;
    std::mutex m;
    std::vector<uint32_t> order;              // tier lowerings in order
    std::vector<int> lowerThreads, publishThreads, roleThreads;
    std::atomic<int> prepares{0}, dropped{0};
    std::atomic<bool> prepareBeforeLower{true};
    std::atomic<int> lowerSleepMs{0};
    std::atomic<int> holdUnit{-1};            // this unit's tier lowering waits for `release` or its cancel
    std::atomic<bool> holdBegun{false}, release{false};
    std::atomic<int> failUnit{-1}, throwUnit{-1}, absorbUnit{-1}, publishFailUnit{-1};
    std::atomic<int> publishHoldUnit{-1};     // this unit's publish waits for `publishRelease`
    std::atomic<bool> publishBegun{false}, publishRelease{false};
    std::atomic<int> running{0}, maxRunning{0};
    std::atomic<UnitScheduler *> scheduler{nullptr};
    std::atomic<bool> afterExit{false}, ranAfterExit{false};

    TierLowerResult lower(uint32_t u, const std::atomic<bool> *cancel) {
        if (afterExit) ranAfterExit = true;
        if (prepares == 0) prepareBeforeLower = false;
        {
            std::lock_guard<std::mutex> lock(m);
            order.push_back(u);
            lowerThreads.push_back(UnitScheduler::currentThreadNumber());
        }
        const int now = ++running;
        int seen = maxRunning.load();
        while (now > seen && !maxRunning.compare_exchange_weak(seen, now)) {}
        struct Leave { std::atomic<int> &r; ~Leave() { --r; } } leave{running};
        if ((int)u == holdUnit) {
            holdBegun = true;
            auto stop = [&] { return cancel && cancel->load(); };
            while (!release && !stop()) std::this_thread::sleep_for(1ms);
            if (stop()) return TierLowerResult::Cancelled;
        } else if (lowerSleepMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(lowerSleepMs.load()));
        }
        if ((int)u == throwUnit) throw std::bad_alloc();
        if ((int)u == absorbUnit) scheduler.load()->absorbFatalOnThisThread();   // parks
        if ((int)u == failUnit) return TierLowerResult::Abandoned;
        ++tierLowered[u];
        return TierLowerResult::Lowered;
    }
    bool publish(uint32_t u) {
        if (afterExit) ranAfterExit = true;
        {
            std::lock_guard<std::mutex> lock(m);
            publishThreads.push_back(UnitScheduler::currentThreadNumber());
        }
        if ((int)u == publishHoldUnit) {
            publishBegun = true;
            while (!publishRelease) std::this_thread::sleep_for(1ms);
        }
        if ((int)u == publishFailUnit) return false;
        ++tierPublished[u];
        return true;
    }
    TierOptions options(unsigned k, bool fallback = false) {
        TierOptions t;
        t.policy = TierPolicy::On;
        t.threads = k;
        t.fallback = fallback;
        t.eligible.assign(units, 1);
        t.enterTierRole = [this] {
            std::lock_guard<std::mutex> lock(m);
            roleThreads.push_back(UnitScheduler::currentThreadNumber());
        };
        t.prepare = [this](const std::atomic<bool> &) {
            ++prepares;
            return true;
        };
        t.lower = [this](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *c) {
            return lower(u, c);
        };
        t.publish = [this](uint32_t u) { return publish(u); };
        t.dropped = [this](uint32_t, TierState) { ++dropped; };
        return t;
    }
};

// A scheduler with `threads` compile threads, S speculative ones (policy Plan when S > 0) and the
// tier options given. Demand lowerings count in `f.demandLowered`.
std::unique_ptr<UnitScheduler> tierScheduler(TierFake &f, unsigned threads, unsigned S, TierOptions tier,
                                             std::function<bool(unsigned)> specAdmit = nullptr,
                                             std::atomic<int> *specLowered = nullptr) {
    eco::jit::SpeculationOptions spec;
    spec.policy = S ? eco::jit::SpeculatePolicy::Plan : eco::jit::SpeculatePolicy::Off;
    spec.speculativeThreads = S;
    spec.admit = std::move(specAdmit);
    auto s = std::make_unique<UnitScheduler>(
        f.units, threads, eco::jit::kCompileThreadStackBytes, eco::jit::CompileThreadHooks{},
        [&f, specLowered](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *) {
            if (why == LowerReason::Speculative && specLowered) ++*specLowered;
            ++f.demandLowered[u];
            return LowerOutcome{LowerResult::Lowered, 1};
        },
        [](uint32_t, uint32_t) { return true; }, std::move(spec), std::move(tier));
    f.scheduler = s.get();
    return s;
}

// Publishes units [0, n) by demand.
void publishAll(UnitScheduler &s, uint32_t n) {
    for (uint32_t u = 0; u < n; ++u) s.demand(u, u);
}

// JitRunProfile (plans/jit-runtime-opt-02-cached-profiles.md Design 7): class A (full-bar
// verdicts) before class B (low-bar verdicts), each FIFO; the drain waits for both; totals count
// class B apart.
void testTierClassesAThenB() {
    constexpr uint32_t n = 12;
    TierFake f(n);
    f.holdUnit = 0;   // the first job holds the one tier thread while the queues fill
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, n);
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    for (uint32_t u : {1u, 2u, 3u}) TEST_ASSERT(s->requestTierUp(u, /*lowBar=*/true));
    for (uint32_t u : {4u, 5u}) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(s->requestTierUp(6, true));
    TEST_ASSERT(s->requestTierUp(7));
    TEST_ASSERT(!s->requestTierUp(1, false));   // queued once, in its class
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    TEST_ASSERT((f.order == std::vector<uint32_t>{0, 4, 5, 7, 1, 2, 3, 6}));
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierQueued == 8 && t.tierLowBarQueued == 4 && t.tierPublished == 8);
}

// JitRunProfile's early facts: after `profileJoined(true)` a tier thread builds the facts with
// nothing queued; without it, not.
void testTierPrepareEarly() {
    {
        TierFake f(4);
        auto s = tierScheduler(f, 3, 0, f.options(1));
        s->markMainStarted();
        std::this_thread::sleep_for(50ms);
        TEST_ASSERT(f.prepares == 0);
        s->profileJoined(/*prepareEarly=*/true);
        TEST_ASSERT(waitFor([&] { return f.prepares.load() == 1; }));
        publishAll(*s, 4);
        TEST_ASSERT(s->requestTierUp(2, true));
        TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Hot; }));
        TEST_ASSERT(f.prepares == 1);
    }
    {
        TierFake f(4);
        auto s = tierScheduler(f, 3, 0, f.options(1));
        s->markMainStarted();
        s->profileJoined(/*prepareEarly=*/false);
        std::this_thread::sleep_for(100ms);
        TEST_ASSERT(f.prepares == 0);
    }
}

// Without TierOptions nothing tiers.
void testTierOffByDefault() {
    auto s = makeScheduler(4, 3, {}, [](uint32_t, uint32_t) { return true; });
    s->markMainStarted();
    s->demand(1, 1);
    TEST_ASSERT(!s->requestTierUp(1));
    TEST_ASSERT(!s->tieringRunning());
    TEST_ASSERT(s->tierState(1) == TierState::Ineligible);
    TEST_ASSERT(s->waitTierIdle(120s));   // at once
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPolicy == 0 && t.tierQueued == 0 && t.tierThreads == 0);
}

// Only a published cold unit is queued, once; no unit is tiered twice.
void testTierRequestOnlyPublishedCold() {
    TierFake f(6);
    TierOptions o = f.options(1);
    o.eligible[5] = 0;
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->demand(5, 5);
    s->demand(1, 1);
    TEST_ASSERT(!s->requestTierUp(1));   // before main
    s->markMainStarted();
    TEST_ASSERT(s->tierState(5) == TierState::Ineligible && s->tierState(0) == TierState::Cold);
    TEST_ASSERT(!s->requestTierUp(0));   // NotStarted
    TEST_ASSERT(!s->requestTierUp(5));   // Ineligible
    TEST_ASSERT(!s->requestTierUp(99));  // no such unit
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(!s->requestTierUp(1));   // queued or beyond
    TEST_ASSERT(waitFor([&] { return s->tierState(1) == TierState::Hot; }));
    TEST_ASSERT(!s->requestTierUp(1));   // Hot
    f.failUnit = 2;
    s->demand(2, 2);
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Abandoned; }));
    TEST_ASSERT(!s->requestTierUp(2));   // Abandoned
    s->demand(3, 3);
    TEST_ASSERT(s->abandonTier(3) && !s->abandonTier(3));
    TEST_ASSERT(!s->requestTierUp(3));
    TEST_ASSERT(f.tierLowered[1] == 1 && f.tierPublished[1] == 1 && f.tierPublished[2] == 0);
    TEST_ASSERT(f.prepares == 1 && f.prepareBeforeLower);
}

// T = 8, S = 3, k = 2: tier jobs are lowered on threads 4 and 5 only, which enter the tier role
// once each first; every tier object is linked on thread 0.
void testTierThreadsAreTheIdleOnes() {
    constexpr uint32_t n = 60;
    TierFake f(n);
    f.lowerSleepMs = 1;
    // speculation is admitted nothing, so every unit is published by its demand
    auto s = tierScheduler(f, 8, 3, f.options(2), [](unsigned) { return false; });
    s->markMainStarted();
    publishAll(*s, n);
    for (uint32_t u = 0; u < n; ++u) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    TEST_ASSERT(f.lowerThreads.size() == n && f.publishThreads.size() == n);
    for (int t : f.lowerThreads) TEST_ASSERT(t == 4 || t == 5);
    for (int t : f.publishThreads) TEST_ASSERT(t == 0);
    TEST_ASSERT(!f.roleThreads.empty() && f.roleThreads.size() <= 2);
    for (int t : f.roleThreads) TEST_ASSERT(t == 4 || t == 5);
    TEST_ASSERT(f.roleThreads.size() < 2 || f.roleThreads[0] != f.roleThreads[1]);
    TEST_ASSERT(f.maxRunning <= 2);
    for (uint32_t u = 0; u < n; ++u) TEST_ASSERT(s->tierState(u) == TierState::Hot);
    TEST_ASSERT(s->totals().tierThreads == 2);
}

// With no speculative thread (S = 0) the tier threads also serve first calls and never lower
// their priority; under the fallback (T = 2, S = 1, k = 0) the speculative thread lowers tier
// jobs one at a time. Either way only thread 0 links.
void testTierLinkOnlyOnThreadZero() {
    {
        TierFake f(30);
        auto s = tierScheduler(f, 4, 0, f.options(2));
        s->markMainStarted();
        publishAll(*s, 30);
        for (uint32_t u = 0; u < 30; ++u) TEST_ASSERT(s->requestTierUp(u));
        TEST_ASSERT(s->waitTierIdle(60s));
        std::lock_guard<std::mutex> lock(f.m);
        TEST_ASSERT(f.roleThreads.empty());   // these threads serve first calls: never niced
        for (int t : f.lowerThreads) TEST_ASSERT(t == 1 || t == 2);
        for (int t : f.publishThreads) TEST_ASSERT(t == 0);
        TEST_ASSERT(f.publishThreads.size() == 30);
    }
    {
        TierFake f(30);
        f.lowerSleepMs = 1;
        auto s = tierScheduler(f, 2, 1, f.options(0, /*fallback=*/true), [](unsigned) { return false; });
        TEST_ASSERT(s->totals().tierThreads == 1);
        s->markMainStarted();
        publishAll(*s, 30);
        for (uint32_t u = 0; u < 30; ++u) TEST_ASSERT(s->requestTierUp(u));
        TEST_ASSERT(s->waitTierIdle(60s));
        std::lock_guard<std::mutex> lock(f.m);
        TEST_ASSERT(f.roleThreads.empty());   // it entered the speculative role, not the tier one
        for (int t : f.lowerThreads) TEST_ASSERT(t == 1);
        for (int t : f.publishThreads) TEST_ASSERT(t == 0);
        TEST_ASSERT(f.lowerThreads.size() == 30 && f.publishThreads.size() == 30);
        TEST_ASSERT(f.maxRunning == 1);
    }
}

// Under the fallback no tier job starts while speculation has a job to take.
void testTierFallbackAfterSpeculation() {
    constexpr uint32_t n = 40;
    TierFake f(n);
    std::atomic<int> specLowered{0};
    std::atomic<int> specAtTier{-1};
    TierOptions o = f.options(0, /*fallback=*/true);
    o.lower = [&](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *c) {
        int none = -1;
        specAtTier.compare_exchange_strong(none, specLowered.load());
        return f.lower(u, c);
    };
    auto s = tierScheduler(f, 2, 1, std::move(o), nullptr, &specLowered);
    s->demand(0, 0);
    s->markMainStarted();
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return s->tierState(0) == TierState::Hot; }));
    // Every other unit was lowered ahead before the tier job started.
    TEST_ASSERT(specAtTier == (int)n - 1 && specLowered == (int)n - 1);
    TEST_ASSERT(f.maxRunning == 1);
    // Speculation held back by a budget does not hold the fallback back: a run whose held
    // budget is full for good still tiers.
    TierFake g(n);
    auto s2 = tierScheduler(g, 2, 1, g.options(0, /*fallback=*/true), [](unsigned) { return false; });
    s2->markMainStarted();
    s2->demand(0, 0);
    TEST_ASSERT(s2->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return s2->tierState(0) == TierState::Hot; }));
}

// Sync mode: the thread that serves a first call lowers and links the unit's tier-1 object
// before the unit is Published, and markMainStarted waits for the units published before main.
void testTierSync() {
    TierFake f(8);
    TierOptions o = f.options(1);
    o.forced = true;
    o.sync = true;
    o.eligible[6] = 0;
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->demand(0, 0);
    s->demand(1, 1);
    TEST_ASSERT(s->tierState(0) == TierState::Cold);
    s->markMainStarted();
    // returned only once both were terminal
    TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(1) == TierState::Hot);
    for (uint32_t u = 2; u < 8; ++u) {
        s->demand(u, u);
        // the demand returned: the unit is already at its final tier
        TEST_ASSERT(s->tierState(u) == (u == 6 ? TierState::Ineligible : TierState::Hot));
        TEST_ASSERT(f.tierPublished[u] == (u == 6 ? 0 : 1));
    }
    TEST_ASSERT(!s->requestTierUp(6) && !s->requestTierUp(3));
    f.failUnit = 7;   // already published: nothing more happens
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPublished == 7 && t.tierQueued == 7 && t.tierAbandoned == 0);
    TEST_ASSERT(f.prepares == 1 && f.prepareBeforeLower);
    TEST_ASSERT(s->waitTierIdle(1s));
}

// stopTiering abandons what is queued and what is lowered but not linked; later requests are
// refused; waitTierIdle returns at once; first calls still work.
void testTierStopAbandonsQueued() {
    TierFake f(10);
    f.holdUnit = 0;
    f.publishHoldUnit = 1;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 8);
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(waitFor([&] { return f.publishBegun.load(); }));   // thread 0 is linking unit 1
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Linking; }));   // lowered, waits for thread 0
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    for (uint32_t u = 3; u < 6; ++u) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(!s->waitTierIdle(20ms));
    s->stopTiering();
    TEST_ASSERT(!s->tieringRunning());
    TEST_ASSERT(s->tierState(2) == TierState::Abandoned && f.dropped == 1);
    for (uint32_t u = 3; u < 6; ++u) TEST_ASSERT(s->tierState(u) == TierState::Abandoned);
    TEST_ASSERT(!s->requestTierUp(6));
    f.release = true;          // the job in flight finishes: lowered, but nobody links it
    f.publishRelease = true;   // thread 0's link finishes
    TEST_ASSERT(s->waitTierIdle(120s));
    TEST_ASSERT(s->tierState(0) == TierState::Abandoned && s->tierState(1) == TierState::Hot);
    TEST_ASSERT(f.dropped == 2);
    s->demand(9, 9);
    TEST_ASSERT(s->state(9) == UnitState::Published && s->tierState(9) == TierState::Cold);
    s->stopTiering();   // idempotent
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPublished == 1 && t.tierAbandoned == 5 && t.tierCancelled == 0);
}

// Memory admission: a refusing admit keeps units Queued (the facts build first, then the jobs);
// both admissions count the other's running jobs.
void testTierAdmission() {
    TierFake f(8);   // units 6 and 7 stay unpublished: speculation always has a candidate
    std::atomic<uint64_t> allowBytes{0};
    std::atomic<unsigned> tierSawRunning{0}, specSawRunning{0};
    std::atomic<uint64_t> maxBytesAsked{0};
    TierOptions o = f.options(2);
    o.admit = [&](unsigned running, uint64_t bytes) {
        if (running > tierSawRunning) tierSawRunning = running;
        if (bytes > maxBytesAsked) maxBytesAsked = bytes;
        return bytes <= allowBytes.load();
    };
    f.holdUnit = 0;
    auto s = tierScheduler(f, 4, 1, std::move(o), [&](unsigned running) {
        if (running > specSawRunning) specSawRunning = running;
        return false;
    });
    s->markMainStarted();
    publishAll(*s, 6);
    TEST_ASSERT(s->requestTierUp(0) && s->requestTierUp(1));
    std::this_thread::sleep_for(120ms);
    TEST_ASSERT(f.prepares == 0 && s->tierState(0) == TierState::Queued);
    TEST_ASSERT(maxBytesAsked == eco::jit::kTierFactsBytes);
    allowBytes = eco::jit::kTierFactsBytes;   // the 50 ms retry finds it
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    TEST_ASSERT(waitFor([&] { return s->tierState(1) == TierState::Hot; }));
    // while unit 0's job runs, speculation's admission is asked with one background job running
    TEST_ASSERT(waitFor([&] { return specSawRunning >= 1; }));
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    TEST_ASSERT(f.prepares == 1 && s->tierState(0) == TierState::Hot);
}

// `prepare` runs once, after the first request and before any job; when it fails (false, or
// bad_alloc) tiering stops for the run and first calls go on.
void testTierPrepare() {
    for (int mode = 0; mode < 3; ++mode) {
        TierFake f(6);
        std::atomic<int> prepares{0};
        TierOptions o = f.options(1);
        o.prepare = [&, mode](const std::atomic<bool> &) {
            ++prepares;
            ++f.prepares;
            if (mode == 2) throw std::bad_alloc();
            return mode == 0;
        };
        auto s = tierScheduler(f, 3, 0, std::move(o));
        s->markMainStarted();
        publishAll(*s, 4);
        std::this_thread::sleep_for(30ms);
        TEST_ASSERT(prepares == 0);   // nothing queued yet
        TEST_ASSERT(s->requestTierUp(0) && s->requestTierUp(1));
        TEST_ASSERT(s->waitTierIdle(60s));
        TEST_ASSERT(prepares == 1);
        if (mode == 0) {
            TEST_ASSERT(s->requestTierUp(2));
            TEST_ASSERT(s->waitTierIdle(60s));
            TEST_ASSERT(prepares == 1 && f.prepareBeforeLower);
            TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(2) == TierState::Hot);
        } else {
            TEST_ASSERT(!s->tieringRunning());
            TEST_ASSERT(s->tierState(0) == TierState::Abandoned && s->tierState(1) == TierState::Abandoned);
            TEST_ASSERT(!s->requestTierUp(2));
            TEST_ASSERT(f.order.empty());
            s->demand(5, 5);
            TEST_ASSERT(s->state(5) == UnitState::Published);
            TEST_ASSERT(s->totals().tierAbandoned == 2);
        }
    }
}

// finishForExit cancels a `prepare` in flight and waits for it; tiering is not "stopped" by it.
void testTierPrepareCancelled() {
    TierFake f(4);
    std::atomic<bool> begun{false}, returned{false};
    TierOptions o = f.options(1);
    o.prepare = [&](const std::atomic<bool> &cancel) {
        begun = true;
        while (!cancel.load()) std::this_thread::sleep_for(1ms);
        returned = true;
        return false;
    };
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->markMainStarted();
    publishAll(*s, 2);
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return begun.load(); }));
    TEST_ASSERT(UnitScheduler::tierWorkInFlightForTest() >= 1);
    const eco::jit::ExitWait w = s->finishForExit();
    TEST_ASSERT(w.first && returned);
    TEST_ASSERT(UnitScheduler::tierWorkInFlightForTest() == 0);
    TEST_ASSERT(s->tierState(0) == TierState::Queued);   // dropped with the queue, not abandoned
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierExitWaitNs > 0 && t.tierAbandoned == 0 && t.tierFactsNs > 0);
    TEST_ASSERT(f.order.empty());
}

// The queue is FIFO by the time a unit became hot.
void testTierFifo() {
    TierFake f(12);
    f.holdUnit = 7;
    auto s = tierScheduler(f, 2, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 12);
    TEST_ASSERT(s->requestTierUp(7));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    const std::vector<uint32_t> want{7, 3, 11, 0, 5, 9, 1};
    for (size_t k = 1; k < want.size(); ++k) TEST_ASSERT(s->requestTierUp(want[k]));
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    TEST_ASSERT(f.order == want);
}

// Forced mode: every eligible unit is queued at its publication after main, and at
// markMainStarted for those published before; with a selection only the selected ones, and
// requests are refused.
void testTierForcedAndSelect() {
    {
        TierFake f(8);
        TierOptions o = f.options(1);
        o.forced = true;
        o.eligible[2] = 0;
        auto s = tierScheduler(f, 3, 0, std::move(o));
        s->demand(0, 0);
        s->demand(2, 2);
        std::this_thread::sleep_for(20ms);
        TEST_ASSERT(s->tierState(0) == TierState::Cold && f.order.empty());   // nothing before main
        s->markMainStarted();
        s->demand(4, 4);
        TEST_ASSERT(s->waitTierIdle(60s));
        TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(4) == TierState::Hot);
        TEST_ASSERT(s->tierState(2) == TierState::Ineligible && s->tierState(1) == TierState::Cold);
        TEST_ASSERT(s->totals().tierQueued == 2 && s->totals().tierPublished == 2);
    }
    {
        TierFake f(8);
        TierOptions o = f.options(1);
        o.forced = true;
        o.select.assign(8, 0);
        o.select[1] = o.select[4] = 1;
        auto s = tierScheduler(f, 3, 0, std::move(o));
        s->demand(1, 1);
        s->markMainStarted();
        for (uint32_t u = 2; u < 6; ++u) s->demand(u, u);
        TEST_ASSERT(s->waitTierIdle(60s));
        TEST_ASSERT(s->tierState(1) == TierState::Hot && s->tierState(4) == TierState::Hot);
        TEST_ASSERT(s->tierState(2) == TierState::Cold && s->tierState(5) == TierState::Cold);
        TEST_ASSERT(!s->requestTierUp(2));
        TEST_ASSERT(s->totals().tierQueued == 2);
    }
}

// finishForExit: queued units stay Queued, a lowering job is cancelled, a lowered object thread 0
// has not taken is Cancelled, thread 0's link in progress finishes, and nothing runs afterwards.
void testTierExit() {
    TierFake f(10);
    f.publishHoldUnit = 1;
    f.holdUnit = 3;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 8);
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(waitFor([&] { return f.publishBegun.load(); }));          // thread 0 links unit 1
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Linking; }));   // untaken link
    TEST_ASSERT(s->requestTierUp(3));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));             // a job in flight
    TEST_ASSERT(s->requestTierUp(4) && s->requestTierUp(5));               // queued
    std::atomic<bool> exited{false};
    eco::jit::ExitWait w;
    std::thread exiter([&] {
        w = s->finishForExit();
        exited = true;
    });
    // the held job is cancelled, but the exit waits for thread 0's link
    TEST_ASSERT(waitFor([&] { return s->tierState(3) == TierState::Cancelled; }));
    std::this_thread::sleep_for(30ms);
    TEST_ASSERT(!exited);
    f.publishRelease = true;
    exiter.join();
    f.afterExit = true;
    TEST_ASSERT(w.first && w.tierJobsWaited >= 1);
    TEST_ASSERT(s->tierState(1) == TierState::Hot);
    TEST_ASSERT(s->tierState(2) == TierState::Cancelled && f.dropped == 1);
    TEST_ASSERT(s->tierState(4) == TierState::Queued && s->tierState(5) == TierState::Queued);
    TEST_ASSERT(!s->requestTierUp(6));
    TEST_ASSERT(UnitScheduler::tierWorkInFlightForTest() == 0);
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPublished == 1 && t.tierCancelled == 2 && t.tierAbandoned == 0);
    TEST_ASSERT(t.tierExitWaitNs > 0);
    std::this_thread::sleep_for(100ms);
    TEST_ASSERT(!f.ranAfterExit);
    TEST_ASSERT(s->totals().tierPublished == 1 && s->totals().tierCancelled == 2);
    TEST_ASSERT(s->waitTierIdle(1s));
}

// ---------------------------------------------------------------------------------------------
// Lazy loop entries (plans/eco-run-tiering-11-lazy-loop-entries.md, HEAP_108)

using eco::jit::EntryState;

/** The entry callbacks of a TierFake: lowerings on tier threads, publications on thread 0. */
struct EntryFake {
    std::mutex m;
    std::vector<int> lowerThreads, linkThreads;
    std::vector<std::pair<uint32_t, EntryState>> dropped;
    std::atomic<int> holdSite{-1}, failSite{-1}, refuseSite{-1};
    std::atomic<bool> holdBegun{false}, release{false};
    void attach(TierOptions &t, uint32_t sites) {
        t.entrySites = sites;
        t.lowerEntry = [this](uint32_t, uint32_t site, std::chrono::steady_clock::time_point,
                              const std::atomic<bool> *cancel) {
            {
                std::lock_guard<std::mutex> lock(m);
                lowerThreads.push_back(UnitScheduler::currentThreadNumber());
            }
            if ((int)site == holdSite) {
                holdBegun = true;
                auto stop = [&] { return cancel && cancel->load(); };
                while (!release && !stop()) std::this_thread::sleep_for(1ms);
                if (stop()) return TierLowerResult::Cancelled;
            }
            return (int)site == failSite ? TierLowerResult::Abandoned : TierLowerResult::Lowered;
        };
        t.publishEntry = [this](uint32_t, uint32_t site) {
            std::lock_guard<std::mutex> lock(m);
            linkThreads.push_back(UnitScheduler::currentThreadNumber());
            return (int)site == refuseSite ? EntryState::Refused : EntryState::Armed;
        };
        t.droppedEntry = [this](uint32_t, uint32_t site, EntryState state) {
            std::lock_guard<std::mutex> lock(m);
            dropped.push_back({site, state});
        };
    }
};

// Entry jobs: queued once per site, only after main started and within the sites; lowered on a
// tier thread, linked on thread 0; Armed, Refused or Failed as the callbacks say; the unit's own
// tier state is not touched.
void testEntryJobs() {
    TierFake f(6);
    EntryFake e;
    TierOptions o = f.options(1);
    e.attach(o, 8);
    e.failSite = 4;
    e.refuseSite = 5;
    auto s = tierScheduler(f, 3, 0, std::move(o));
    TEST_ASSERT(!s->requestLoopEntry(1, 3));   // before main
    s->markMainStarted();
    publishAll(*s, 6);
    TEST_ASSERT(s->requestLoopEntry(1, 3));
    TEST_ASSERT(!s->requestLoopEntry(1, 3));   // once
    TEST_ASSERT(s->requestLoopEntry(2, 4) && s->requestLoopEntry(2, 5));
    TEST_ASSERT(!s->requestLoopEntry(2, 8));   // no such site
    TEST_ASSERT(s->waitTierIdle(60s));
    TEST_ASSERT(s->entryState(3) == EntryState::Armed && s->entryState(4) == EntryState::Failed &&
                s->entryState(5) == EntryState::Refused && s->entryState(0) == EntryState::None);
    TEST_ASSERT(s->tierState(1) == TierState::Cold && s->tierState(2) == TierState::Cold);
    {
        std::lock_guard<std::mutex> lock(e.m);
        TEST_ASSERT(e.lowerThreads.size() == 3 && e.linkThreads.size() == 2 && e.dropped.empty());
        for (int t : e.lowerThreads) TEST_ASSERT(t == 1 || t == 2);
        for (int t : e.linkThreads) TEST_ASSERT(t == 0);
    }
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierLoopQueued == 3 && t.tierLoopLowered == 2 && t.tierLoopArmed == 1 &&
                t.tierLoopRefused == 1 && t.tierLoopFailed == 1 && t.tierLoopCancelled == 0);
    TEST_ASSERT(f.prepares == 1);   // the split facts, once, before the first entry
    s->finishForExit();
}

// finishForExit cancels the entry in flight and the queued ones (each told to droppedEntry);
// a request seen after it ends Cancelled at once.
void testEntryExit() {
    TierFake f(6);
    EntryFake e;
    TierOptions o = f.options(1);
    e.attach(o, 8);
    e.holdSite = 2;
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->markMainStarted();
    publishAll(*s, 6);
    TEST_ASSERT(s->requestLoopEntry(1, 2));
    TEST_ASSERT(waitFor([&] { return e.holdBegun.load(); }));
    TEST_ASSERT(s->requestLoopEntry(1, 6));   // queued behind the one tier thread
    TEST_ASSERT(s->entryState(6) == EntryState::Queued);
    s->finishForExit();
    TEST_ASSERT(s->entryState(2) == EntryState::Cancelled && s->entryState(6) == EntryState::Cancelled);
    TEST_ASSERT(!s->requestLoopEntry(1, 7) && s->entryState(7) == EntryState::Cancelled);
    TEST_ASSERT(UnitScheduler::tierWorkInFlightForTest() == 0);
    {
        std::lock_guard<std::mutex> lock(e.m);
        TEST_ASSERT(e.linkThreads.empty());
        TEST_ASSERT((e.dropped == std::vector<std::pair<uint32_t, EntryState>>{{6, EntryState::Cancelled},
                                                                                {7, EntryState::Cancelled}}));
    }
    TEST_ASSERT(s->totals().tierLoopCancelled == 3);
}

// stopTiering abandons the queued entries and the one lowered after it; later requests too.
void testEntryStopAbandons() {
    TierFake f(6);
    EntryFake e;
    TierOptions o = f.options(1);
    e.attach(o, 8);
    e.holdSite = 2;
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->markMainStarted();
    publishAll(*s, 6);
    TEST_ASSERT(s->requestLoopEntry(1, 2));
    TEST_ASSERT(waitFor([&] { return e.holdBegun.load(); }));
    TEST_ASSERT(s->requestLoopEntry(1, 5));
    s->stopTiering();
    TEST_ASSERT(s->entryState(5) == EntryState::Abandoned);
    e.release = true;
    TEST_ASSERT(waitFor([&] { return s->entryState(2) == EntryState::Abandoned; }));
    TEST_ASSERT(!s->requestLoopEntry(1, 6) && s->entryState(6) == EntryState::Abandoned);
    TEST_ASSERT(s->waitTierIdle(60s));
    {
        std::lock_guard<std::mutex> lock(e.m);
        TEST_ASSERT(e.linkThreads.empty() && e.dropped.size() == 3);
    }
    TEST_ASSERT(s->totals().tierLoopAbandoned == 3 && s->totals().tierLoopLowered == 1);
    s->finishForExit();
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
// A tier job whose thread absorbs a fatal error: the unit is Abandoned, the thread parks, the
// next idle thread takes the tier role and later units still tier.
void testTierAbsorbedFatal() {
    expectChildOk(inChild([] {
        TierFake f(6);
        f.absorbUnit = 1;
        auto s = tierScheduler(f, 4, 0, f.options(1));
        s->markMainStarted();
        publishAll(*s, 6);
        CHILD_CHECK(s->requestTierUp(1));
        CHILD_CHECK(waitFor([&] { return s->tierState(1) == TierState::Abandoned; }));
        CHILD_CHECK(s->requestTierUp(2) && s->requestTierUp(3));
        CHILD_CHECK(s->waitTierIdle(60s));
        CHILD_CHECK(s->tierState(2) == TierState::Hot && s->tierState(3) == TierState::Hot);
        CHILD_CHECK(s->totals().tierAbandoned == 1 && s->totals().tierPublished == 2);
        {
            std::lock_guard<std::mutex> lock(f.m);
            CHILD_CHECK(f.lowerThreads.size() == 3 && f.lowerThreads[0] == 1);
            CHILD_CHECK(f.lowerThreads[1] == 2 && f.lowerThreads[2] == 2);   // thread 1 is parked
        }
        s->demand(5, 5);   // first calls still work
        std::_Exit(0);     // a parked thread stays; do not destroy the scheduler under it
    }));
}

// absorbFatalOnThisThread from inside a tier link (thread 0) does not park: a fatal error there
// ends the run instead.
void testTierAbsorbNotWhileLinking() {
    expectChildOk(inChild([] {
        TierFake f(4);
        std::atomic<bool> returned{false};
        TierOptions o = f.options(1);
        o.publish = [&](uint32_t) {
            f.scheduler.load()->absorbFatalOnThisThread();
            returned = true;
            return true;
        };
        auto s = tierScheduler(f, 3, 0, std::move(o));
        s->markMainStarted();
        publishAll(*s, 2);
        CHILD_CHECK(s->requestTierUp(0));
        CHILD_CHECK(s->waitTierIdle(60s));
        CHILD_CHECK(returned && s->tierState(0) == TierState::Hot);
        s->demand(3, 3);   // thread 0 still serves
        CHILD_CHECK(s->state(3) == UnitState::Published);
        return 0;
    }));
}
#endif

// A bad_alloc thrown by a tier lowering, and a publish that refuses: the unit is Abandoned and
// stays at tier 0; nothing terminates.
void testTierBadAlloc() {
    TierFake f(6);
    f.throwUnit = 1;
    f.publishFailUnit = 2;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 6);
    for (uint32_t u = 0; u < 4; ++u) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(s->waitTierIdle(60s));
    TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(3) == TierState::Hot);
    TEST_ASSERT(s->tierState(1) == TierState::Abandoned && s->tierState(2) == TierState::Abandoned);
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierQueued == 4 && t.tierLowered == 3 && t.tierPublished == 2 && t.tierAbandoned == 2);
    TEST_ASSERT(t.tierPolicy == 1 && t.tierNs > 0);
}

// U21 (warm-run tier stall): while the program's module is not there (it loads in the background
// on a warm start), a tier job only looks its unit up. A hit publishes at once; a miss is parked,
// holding no thread, so one waiting miss on the one tier thread blocks no hit behind it. The facts
// are not built (`prepare` would wait for the module). Once the module is there the facts are
// built once and the parked units are lowered in the order they became hot.
void testTierParkedUntilModule() {
    constexpr uint32_t n = 6;
    TierFake f(n);
    std::atomic<bool> module{false};
    std::atomic<int> lookups{0};
    TierOptions o = f.options(1);   // one tier thread
    o.moduleReady = [&] { return module.load(); };
    // As the engine's prepareTier: it waits for the module.
    o.prepare = [&](const std::atomic<bool> &cancel) {
        ++f.prepares;
        while (!module && !cancel) std::this_thread::sleep_for(1ms);
        return module.load();
    };
    // Odd units miss without the module; even ones hit.
    o.lookup = [&](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *) {
        ++lookups;
        return u % 2 ? TierLowerResult::Deferred : TierLowerResult::Lowered;
    };
    auto s = tierScheduler(f, 3, 0, std::move(o));
    s->markMainStarted();
    publishAll(*s, n);
    for (uint32_t u : {1u, 0u, 3u, 2u, 5u, 4u}) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(waitFor([&] {
        return s->tierState(0) == TierState::Hot && s->tierState(2) == TierState::Hot &&
               s->tierState(4) == TierState::Hot;
    }));
    TEST_ASSERT(waitFor([&] { return s->totals().tierParked == 3; }));
    for (uint32_t u : {1u, 3u, 5u}) TEST_ASSERT(s->tierState(u) == TierState::Queued);
    TEST_ASSERT(f.prepares == 0 && lookups == 6);
    for (uint32_t u = 0; u < n; ++u) TEST_ASSERT(f.tierLowered[u] == 0);
    TEST_ASSERT(!s->waitTierIdle(20ms));   // parked units are queued work
    module = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    for (uint32_t u = 0; u < n; ++u) TEST_ASSERT(s->tierState(u) == TierState::Hot);
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierLookups == 6 && t.tierLookupHits == 3 && t.tierParked == 3 && t.tierPublished == 6);
    TEST_ASSERT(t.tierParkedNs >= t.tierParkedMaxNs && t.tierParkedMaxNs > 0);
    std::lock_guard<std::mutex> lock(f.m);
    TEST_ASSERT(f.prepares == 1);
    TEST_ASSERT((f.order == std::vector<uint32_t>{1, 3, 5}));
}

// U21: parked units at the exit stay Queued and never run (nothing is in flight for them, so the
// exit does not wait for the module); after a stop they are Abandoned.
void testTierParkedExitAndStop() {
    for (bool stop : {false, true}) {
        TierFake f(4);
        std::atomic<bool> module{false};
        TierOptions o = f.options(2);
        o.moduleReady = [&] { return module.load(); };
        o.lookup = [](uint32_t, std::chrono::steady_clock::time_point, const std::atomic<bool> *) {
            return TierLowerResult::Deferred;
        };
        auto s = tierScheduler(f, 4, 0, std::move(o));
        s->markMainStarted();
        publishAll(*s, 4);
        for (uint32_t u = 0; u < 4; ++u) TEST_ASSERT(s->requestTierUp(u));
        TEST_ASSERT(waitFor([&] { return s->totals().tierParked == 4; }));
        if (stop) {
            s->stopTiering();
            for (uint32_t u = 0; u < 4; ++u) TEST_ASSERT(s->tierState(u) == TierState::Abandoned);
            TEST_ASSERT(s->totals().tierAbandoned == 4);
            TEST_ASSERT(s->waitTierIdle(60s));
        } else {
            eco::jit::ExitWait w = s->finishForExit();
            TEST_ASSERT(w.first && w.tierJobsWaited == 0);
            for (uint32_t u = 0; u < 4; ++u) TEST_ASSERT(s->tierState(u) == TierState::Queued);
        }
        module = true;
        std::this_thread::sleep_for(50ms);
        TEST_ASSERT(f.prepares == 0);
        for (uint32_t u = 0; u < 4; ++u) TEST_ASSERT(f.tierLowered[u] == 0 && f.tierPublished[u] == 0);
        TEST_ASSERT(s->totals().tierParkedMaxNs > 0);
    }
}

// waitTierIdle: false on its limit while a job runs, true once nothing is queued or running.
void testTierWaitIdle() {
    TierFake f(4);
    f.holdUnit = 0;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    TEST_ASSERT(s->waitTierIdle(1ms));   // nothing queued
    s->markMainStarted();
    publishAll(*s, 2);
    TEST_ASSERT(s->requestTierUp(0) && s->requestTierUp(1));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    TEST_ASSERT(!s->waitTierIdle(30ms));
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(1) == TierState::Hot);
}

// A tier publication is not a first call: it changes no pause, no count of units lowered and no
// speculation total.
void testTierIndependentOfDemandTotals() {
    TierFake f(10);
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 10);
    s->recordPause(2ms);
    s->recordUnit(3, 40, 1ms);
    const eco::jit::LazyTotals before = s->totals();
    for (uint32_t u = 0; u < 10; ++u) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(s->waitTierIdle(60s));
    const eco::jit::LazyTotals after = s->totals();
    TEST_ASSERT(after.tierPublished == 10 && after.tierQueued == 10 && after.tierLowered == 10);
    TEST_ASSERT(after.pauses == before.pauses && after.pauseTotal == before.pauseTotal);
    TEST_ASSERT(after.pauseMax == before.pauseMax);
    TEST_ASSERT(after.unitsLowered == before.unitsLowered);
    TEST_ASSERT(after.functionsLowered == before.functionsLowered);
    TEST_ASSERT(after.opsLoweredAfterMain == before.opsLoweredAfterMain);
    TEST_ASSERT(after.specLowered == before.specLowered && after.specUsed == before.specUsed);
    for (uint32_t u = 0; u < 10; ++u) TEST_ASSERT(f.demandLowered[u] == 1 && f.tierLowered[u] == 1);
    TEST_ASSERT(after.tierCancelled == 0 && after.tierAbandoned == 0 && after.tierExitWaitNs == 0);
}

// With no speculative thread, a tier thread takes a queued first call before a tier job.
void testTierDemandFirst() {
    TierFake f(40);
    f.lowerSleepMs = 5;
    auto s = tierScheduler(f, 2, 0, f.options(1));   // thread 1 is the tier thread and serves demand too
    s->markMainStarted();
    publishAll(*s, 20);
    for (uint32_t u = 0; u < 20; ++u) TEST_ASSERT(s->requestTierUp(u));
    // First calls of the other 20 units are served while 20 tier jobs are queued: each demand
    // waits for at most the work in flight, never for the tier queue.
    for (uint32_t u = 20; u < 40; ++u) s->demand(u, u);
    TEST_ASSERT(s->totals().tierPublished < 20);   // the queue had not drained
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    for (int t : f.lowerThreads) TEST_ASSERT(t == 1);   // thread 0 never lowers a tier job
    for (int t : f.publishThreads) TEST_ASSERT(t == 0);
}

}  // namespace

// runPartsBeforeMain (tiering 12, B1), called from inside a unit's lowering as the data unit
// calls it: every part runs exactly once, on a compile thread, whatever the number of threads
// (with one, the caller runs them all); nothing is asserted on which thread ran which part.
void partsRunOnce(unsigned threads) {
    constexpr uint32_t kParts = 50;
    std::vector<std::atomic<int>> ran(kParts);
    std::atomic<int> offThread{0};
    std::atomic<bool> accepted{false};
    UnitScheduler *self = nullptr;
    auto sp = makeScheduler(2, threads, {}, [&](uint32_t u, uint32_t) {
        if (u == 0)
            accepted = self->runPartsBeforeMain(kParts, [&](uint32_t k) {
                ++ran[k];
                if (UnitScheduler::currentThreadNumber() < 0)
                    ++offThread;
            });
        return true;
    });
    self = sp.get();
    const uint32_t start[] = {0};
    TEST_ASSERT(sp->runAll(start));
    TEST_ASSERT(accepted.load());
    for (uint32_t k = 0; k < kParts; ++k)
        TEST_ASSERT(ran[k] == 1);
    TEST_ASSERT(offThread == 0);
}

void testPartsRunOnce() { partsRunOnce(4); }
void testPartsOneThread() { partsRunOnce(1); }

// After markMainStarted the call is refused and runs nothing.
void testPartsRefusedAfterMain() {
    std::atomic<int> ran{0};
    std::atomic<bool> accepted{true};
    UnitScheduler *self = nullptr;
    auto sp = makeScheduler(2, 2, {}, [&](uint32_t, uint32_t) {
        accepted = self->runPartsBeforeMain(3, [&](uint32_t) { ++ran; });
        return true;
    });
    self = sp.get();
    sp->markMainStarted();
    sp->demand(1, 0);
    TEST_ASSERT(!accepted.load());
    TEST_ASSERT(ran == 0);
}

void registerUnitSchedulerTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("UnitScheduler: parts before main run once each, on compile threads",
                                testPartsRunOnce));
    suite.add(Testing::TestCase("UnitScheduler: parts before main with one compile thread",
                                testPartsOneThread));
    suite.add(Testing::TestCase("UnitScheduler: parts are refused after main", testPartsRefusedAfterMain));
    suite.add(Testing::TestCase("UnitScheduler: bound decisions (armed, within reach)",
                                testBoundDecisions));
    suite.add(Testing::TestCase("UnitScheduler: refs speculates only within reach of first calls",
                                testReachBound));
    suite.add(Testing::TestCase("UnitScheduler: refs follows the deep graph beyond the first step",
                                testDeepRefs));
    suite.add(Testing::TestCase("UnitScheduler: speculation goes quiet without first calls and re-arms",
                                testQuietStop));
    suite.add(Testing::TestCase("UnitScheduler: the speculative role is entered before any speculative work",
                                testSpeculativeRoleFirst));
    suite.add(Testing::TestCase("UnitScheduler: demands make a unit once; totals add up",
                                testDemandMakesOnce));
    suite.add(Testing::TestCase("UnitScheduler: runAll returns false when a unit fails", testRunAllReportsFailure));
    suite.add(Testing::TestCase("UnitScheduler: finishForExit waits for the unit in flight",
                                testFinishForExitWaitsForInFlight));
    suite.add(Testing::TestCase("UnitScheduler: thread hooks run once per thread", testThreadHooks));
    suite.add(Testing::TestCase("UnitScheduler: compile threads have 8 MiB stacks",
                                testCompileThreadStack));
    suite.add(Testing::TestCase("UnitScheduler: a held unit's demand publishes without lowering",
                                testHeldUnitPublishes));
    suite.add(Testing::TestCase("UnitScheduler: a joined demand waits; the unit is lowered once",
                                testJoinedDemand));
    suite.add(Testing::TestCase("UnitScheduler: a failed speculative unit is lowered on demand",
                                testFailedSpeculationLowersOnDemand));
    suite.add(Testing::TestCase("UnitScheduler: the held budget stops speculation", testHeldBudget));
    suite.add(Testing::TestCase("UnitScheduler: admission false stops speculation", testAdmission));
    suite.add(Testing::TestCase("UnitScheduler: seeds come first", testSeedsFirst));
    suite.add(Testing::TestCase("UnitScheduler: finishForExit cancels; threads stay until destroyed",
                                testExitCancelsSpeculation));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("UnitScheduler: a demand after finishForExit ends with 125",
                                testDemandAfterExitEnds));
#endif
    suite.add(Testing::TestCase("UnitScheduler: a joined job at exit is finished and published",
                                testJoinedJobAtExitIsPublished));
    suite.add(Testing::TestCase("UnitScheduler: a joined job that fails is lowered on demand",
                                testJoinedJobThatFails));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("UnitScheduler: a joined job whose thread absorbs a fatal is lowered on demand",
                                testJoinedJobAbsorbed));
#endif
    suite.add(Testing::TestCase("UnitScheduler: finishForExit waits for the refs graph build",
                                testExitWaitsForRefsBuild));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("UnitScheduler: finishForExit on a compile thread returns",
                                testFinishForExitOnCompileThread));
    suite.add(Testing::TestCase("UnitScheduler: bad_alloc in a speculative job is absorbed",
                                testSpeculativeBadAllocIsAbsorbed));
#endif
    suite.add(Testing::TestCase("UnitScheduler: tier: off by default", testTierOffByDefault));
    suite.add(Testing::TestCase("UnitScheduler: tier: class A before class B (run profile)",
                                testTierClassesAThenB));
    suite.add(Testing::TestCase("UnitScheduler: tier: early facts after the run profile's join",
                                testTierPrepareEarly));
    suite.add(Testing::TestCase("UnitScheduler: tier: only a published cold unit is queued, once",
                                testTierRequestOnlyPublishedCold));
    suite.add(Testing::TestCase("UnitScheduler: tier: jobs lower on the idle threads, links on thread 0",
                                testTierThreadsAreTheIdleOnes));
    suite.add(Testing::TestCase("UnitScheduler: tier: only thread 0 links (no speculation, fallback)",
                                testTierLinkOnlyOnThreadZero));
    suite.add(Testing::TestCase("UnitScheduler: tier: the fallback runs after speculation's jobs",
                                testTierFallbackAfterSpeculation));
    suite.add(Testing::TestCase("UnitScheduler: tier: sync mode tiers before Published", testTierSync));
    suite.add(Testing::TestCase("UnitScheduler: tier: stopTiering abandons queued and unlinked units",
                                testTierStopAbandonsQueued));
    suite.add(Testing::TestCase("UnitScheduler: tier: memory admission, shared with speculation",
                                testTierAdmission));
    suite.add(Testing::TestCase("UnitScheduler: tier: prepare runs once; its failure stops tiering",
                                testTierPrepare));
    suite.add(Testing::TestCase("UnitScheduler: tier: finishForExit cancels prepare",
                                testTierPrepareCancelled));
    suite.add(Testing::TestCase("UnitScheduler: tier: the queue is FIFO", testTierFifo));
    suite.add(Testing::TestCase("UnitScheduler: tier: forced mode and a selection",
                                testTierForcedAndSelect));
    suite.add(Testing::TestCase("UnitScheduler: tier: finishForExit cancels, waits for the link, then nothing runs",
                                testTierExit));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("UnitScheduler: tier: an absorbed fatal abandons the unit; another thread tiers",
                                testTierAbsorbedFatal));
    suite.add(Testing::TestCase("UnitScheduler: tier: no absorption while linking",
                                testTierAbsorbNotWhileLinking));
#endif
    suite.add(Testing::TestCase("UnitScheduler: tier: bad_alloc and a refused link abandon the unit",
                                testTierBadAlloc));
    suite.add(Testing::TestCase("UnitScheduler: tier: waitTierIdle", testTierWaitIdle));
    suite.add(Testing::TestCase("UnitScheduler: tier: a miss waits for the module parked; hits publish (U21)",
                                testTierParkedUntilModule));
    suite.add(Testing::TestCase("UnitScheduler: tier: parked units at the exit and after a stop (U21)",
                                testTierParkedExitAndStop));
    suite.add(Testing::TestCase("UnitScheduler: tier: a tier publication changes no demand total",
                                testTierIndependentOfDemandTotals));
    suite.add(Testing::TestCase("UnitScheduler: tier: first calls come before tier jobs",
                                testTierDemandFirst));
    suite.add(Testing::TestCase("UnitScheduler: entry: queued once, lowered, linked on thread 0",
                                testEntryJobs));
    suite.add(Testing::TestCase("UnitScheduler: entry: finishForExit cancels", testEntryExit));
    suite.add(Testing::TestCase("UnitScheduler: entry: stopTiering abandons", testEntryStopAbandons));
}
