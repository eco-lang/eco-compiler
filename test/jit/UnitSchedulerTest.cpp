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
ForkedChild::ChildResult inChild(const std::function<int()> &scenario) {
    return ForkedChild::runInChild([&] {
        alarm(20);   // a hang fails the case instead of the suite
        return scenario();
    });
}

// Fails unless the child exited 0.
void expectChildOk(const ForkedChild::ChildResult &r) {
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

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

// A first call, after finishForExit began, of a unit whose speculative job is still running and
// was cancelled (no call joined it) ends with 125 and the line, instead of waiting for a
// publication that never comes (06 review S2).
void testDemandOfCancelledJobAfterExitEnds() {
    ForkedChild::ChildResult r = inChild([] {
        FakeEngine f(4);
        f.slowUnit = 0;
        f.ignoreCancel = true;   // the job is still running when the call comes
        auto s = specScheduler(f, 4, 2, 0);
        s->markMainStarted();
        CHILD_CHECK(waitFor([&] { return f.slowBegun.load(); }));
        std::thread exiter([&] { s->finishForExit(); });
        exiter.detach();
        std::this_thread::sleep_for(100ms);   // finishForExit has begun
        s->demand(0, 1);
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("the call did not end with 125: status " + std::to_string(r.status) + ": " +
                  r.stderrText);
    if (r.stderrText.find("a function was called after the JIT stopped for exit") == std::string::npos)
        TEST_FAIL("no message: " + r.stderrText);
}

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

// A std::bad_alloc thrown by a speculative job is a failed speculative lowering: the unit is
// lowered again on its first call; nothing terminates (06 review S8, HEAP_103).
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

// A demand of a unit not in flight after finishForExit ends the process with 125 and a line
// (review finding F7), instead of hanging.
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
    const auto t0 = std::chrono::steady_clock::now();
    eco::jit::ExitWait w = s->finishForExit();
    TEST_ASSERT(w.first && w.jobsWaited == 0);
    TEST_ASSERT(std::chrono::steady_clock::now() - t0 < 100ms);
}

// Until the first call after main, speculation is armed: with a 30 ms quiet window and 10 ms
// jobs, it keeps lowering for 300 ms without any call.
void testArmedUntilFirstCall() {
    constexpr uint32_t n = 100;
    FakeEngine f(n);
    f.specSleepMs = 10;
    auto s = boundedScheduler(f, n, 2, eco::jit::SpeculatePolicy::Plan, UINT32_MAX, 30ms);
    s->markMainStarted();
    std::this_thread::sleep_for(300ms);
    TEST_ASSERT(s->totals().specLowered >= 10);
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

}  // namespace

void registerUnitSchedulerTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("UnitScheduler: bound decisions (armed, within reach)",
                                testBoundDecisions));
    suite.add(Testing::TestCase("UnitScheduler: refs speculates only within reach of first calls",
                                testReachBound));
    suite.add(Testing::TestCase("UnitScheduler: refs follows the deep graph beyond the first step",
                                testDeepRefs));
    suite.add(Testing::TestCase("UnitScheduler: speculation goes quiet without first calls and re-arms",
                                testQuietStop));
    suite.add(Testing::TestCase("UnitScheduler: speculation is armed until the first call after main",
                                testArmedUntilFirstCall));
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
    suite.add(Testing::TestCase("UnitScheduler: a demand after finishForExit ends with 125",
                                testDemandAfterExitEnds));
    suite.add(Testing::TestCase("UnitScheduler: a joined job at exit is finished and published",
                                testJoinedJobAtExitIsPublished));
    suite.add(Testing::TestCase("UnitScheduler: a joined job that fails is lowered on demand",
                                testJoinedJobThatFails));
    suite.add(Testing::TestCase("UnitScheduler: a joined job whose thread absorbs a fatal is lowered on demand",
                                testJoinedJobAbsorbed));
    suite.add(Testing::TestCase("UnitScheduler: a call of a cancelled job's unit after exit ends with 125",
                                testDemandOfCancelledJobAfterExitEnds));
    suite.add(Testing::TestCase("UnitScheduler: finishForExit waits for the refs graph build",
                                testExitWaitsForRefsBuild));
    suite.add(Testing::TestCase("UnitScheduler: finishForExit on a compile thread returns",
                                testFinishForExitOnCompileThread));
    suite.add(Testing::TestCase("UnitScheduler: bad_alloc in a speculative job is absorbed",
                                testSpeculativeBadAllocIsAbsorbed));
}
