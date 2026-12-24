// Tests of `UnitScheduler`, which decides which compile thread of the lazy JIT does what, and when.
//
// A mistake in it shows as a hang, as a unit compiled twice, or as work that goes on after the exit, and in a real run
// it needs an order of events that seldom happens. So these tests run the scheduler alone. Fake callbacks stand in for
// the compiler and the linker, and they can be made slow, or made to wait or fail, for a chosen unit, which arranges
// the order.
//
// The terms are those of `EcoUnitScheduler.h`. A unit is a number here. To lower it is to call the fake `Lower`, and to
// publish it is to call the fake `Publish`. A first call is a call of `demand` for a unit that is not published. After
// `markMainStarted`, speculative threads may lower units ahead of their first call. Such a unit is then held, and a
// first call that comes while it is still being lowered joins the job. Tiering lowers a unit a second time. Normally
// the unit is published, a tier thread lowers it, and compile thread 0 links the result. The fallback, in which a
// speculative thread lowers it, and sync mode are described at their tests. A loop entry is a smaller tier job, for one
// loop, which is known by its site number. S is the number of speculative threads and k that of tier threads.
//
// Fixture:
//
// - `makeScheduler` makes a scheduler from one function that lowers a unit. It neither speculates nor tiers.
// - `FakeEngine`, with `specScheduler` or `boundedScheduler`, is for speculation.
// - `TierFake`, with `tierScheduler`, is for tiering, and `EntryFake` adds loop entries to it.
//
// Each scheduler starts real compile threads. A case that parks a thread, or that would end or hang the process if it
// went wrong, may run in a forked child instead of the test process, and is then not registered on Windows. The threads
// are real, so many cases wait with `waitFor` for a state to be reached. Many cases that check that something does not
// happen sleep for a short time and then look once.
//
// What the tests establish:
//
// - First calls: two calls for one unit lower it once; totals of the plan, the units and the pauses, but not the sum of
//   the pauses; `runAll` lowers each unit once and reports a failure; a first call after the exit ends the process with
//   status 125.
// - Threads: the number of calls of the thread hooks, the limits of `effectiveJitThreads`, and that a compile thread
//   can use 4 MiB of stack.
// - Parts before main: each part runs once, on a compile thread, and none runs after main has started.
// - Speculation: a held unit is published without being lowered again; joined, failed and out-of-memory jobs; the
//   limits on held bytes, memory, reach and quiet time; the order of seeds; the two reference graphs; the callback that
//   prepares a speculative thread.
// - The exit: `finishForExit` waits for a first call's unit and for a joined job, cancels other speculative jobs and
//   the build of the reference graph, and returns when a compile thread calls it.
// - Tiering: which units are accepted, and in which order they are lowered; which threads lower and link; forced and
//   sync mode; the build of the split facts, the memory limit and units parked until the module is loaded; failures,
//   a stop and the exit; that tier work leaves the totals of first calls alone.
// - Loop entries: how each ends, on which threads it is lowered and linked, and what a stop and the exit do to it.
//
// Among what is not tested: the real engine's callbacks; data races as such; the destruction of a scheduler that has a
// parked thread; `runAll` after the exit; `setAfterExitHandler`, `noteReferences` and the `refreshAdmission`
// callbacks; `quietPercent` in a running scheduler; the refusal of memory for a tier job once the split facts are
// built; and whether a tier thread that also serves first calls takes them before tier jobs.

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

/// Creates a scheduler that neither speculates nor tiers, for units numbered from 0 to `units` - 1, with `threads`
/// compile threads.
///
/// `work(unit, requester)` lowers a unit and returns whether that succeeded. Publishing always succeeds. `work` runs on
/// compile threads, possibly on several at once, and whatever it refers to must outlive the scheduler.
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

/// The numbers of calls of `onThreadStarted` and `onThreadEnding` since `testThreadHooks` began.
std::atomic<int> gStarted{0}, gEnding{0};
/// Counts a compile thread that has started. It is a `threadStarted` hook.
void onThreadStarted() { ++gStarted; }
/// Counts a compile thread that is ending. It is a `threadEnding` hook.
void onThreadEnding() { ++gEnding; }

/// Checks that calls of `demand` for one unit from two threads lower it once, and that a later call does no work.
///
/// Then checks totals that `setPlanTotals`, `recordUnit`, called once before main and once after, and `recordPause`,
/// called twice after main, lead to. Of the pauses it checks the number and the longest, not the sum.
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
    s.demand(2, 6);   // the unit is published already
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

/// Checks that `runAll` returns true if all its units are published and false if one of them fails, and that two calls
/// with units in common lower each unit once. After the first call it also checks that the unit lowered last had the
/// requester `kNoRequester`.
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

/// Checks that `finishForExit` returns only once the unit being lowered for a first call is published, and that a
/// second call returns too.
///
/// That the first call waited is judged by time: it must take more than 50 ms of the 150 ms that the lowering lasts. No
/// other unit is asked for, so that unit 1 stays `NotStarted` shows only that the exit starts nothing by itself.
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
    s.finishForExit();
    TEST_ASSERT(s.state(1) == UnitState::NotStarted);
    TEST_ASSERT(made == 1);
}

/// Checks that five compile threads make five calls of `threadStarted` and five of `threadEnding` by the time the
/// scheduler is destroyed. The calls are counted together, not by thread.
///
/// It also checks that `effectiveJitThreads` keeps its own choice between 1 and `kDefaultJitThreadsCap`, takes a
/// request of 3 as it is, and reduces one of 1000 to `kMaxJitThreads`.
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

/// Checks that a unit can be lowered with a 4 MiB array on the compile thread's stack, of which the first and the last
/// byte are written.
///
/// The scheduler is asked for twice that, `kCompileThreadStackBytes`. The size it got is not checked.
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

/// A stand-in for the engine in the tests of speculation. It counts what is done to each unit, and can make the
/// speculative lowering of a chosen unit wait or fail.
///
/// The members that choose a unit hold its number, or -1 for none. They act on speculative lowerings only: a lowering
/// for a first call always succeeds at once. The scheduler's callbacks refer to this object, so it must outlive the
/// scheduler.
struct FakeEngine {
    /// Creates a fake for units numbered from 0 to `units` - 1, in which every lowering succeeds.
    explicit FakeEngine(uint32_t units) : lowered(units), specLowered(units), published(units) {}
    /// By unit: the lowerings that succeeded, those of them that were speculative, and the publications.
    std::vector<std::atomic<int>> lowered, specLowered, published;
    std::atomic<int> specFailUnit{-1};       ///< Its lowering returns `Failed`.
    std::atomic<int> slowUnit{-1};           ///< Its lowering waits for `release`, or for its cancel flag.
    std::atomic<int> throwUnit{-1};          ///< Its lowering throws `std::bad_alloc`.
    std::atomic<int> absorbUnit{-1};         ///< Its lowering gives up as after an LLVM fatal error.
    std::atomic<int> specSleepMs{0};         ///< How long the lowering of each unit but `slowUnit` sleeps.
    std::atomic<bool> ignoreCancel{false};   ///< `slowUnit` waits for `release` only.
    std::atomic<bool> slowBegun{false}, release{false};
    /// The scheduler that `absorbUnit` needs, or null if there is no such unit. Not owned.
    std::atomic<UnitScheduler *> scheduler{nullptr};
    std::vector<uint32_t> specOrder;         ///< The speculative lowerings begun, in order. Guarded by `orderMutex`.
    std::mutex orderMutex;

    /// Lowers unit `u` as the members above say, for the reason `why`. A lowered unit counts as one held byte.
    ///
    /// `cancel` tells `slowUnit` to stop waiting. It may be null, and then only `release` ends the wait.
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
            if ((int)u == absorbUnit) scheduler.load()->absorbFatalOnThisThread();   // does not return
            if ((int)u == specFailUnit) return {LowerResult::Failed, 0};
            ++specLowered[u];
        }
        ++lowered[u];
        return {LowerResult::Lowered, 1};
    }
};

/// Creates a scheduler for `f` that speculates under policy `Plan`, on every compile thread but thread 0.
///
/// `heldBytes` is the limit on held bytes, where each held unit counts as one and 0 means no limit. `admit` is
/// `SpeculationOptions::admit`; null admits every job. `f` must outlive the scheduler.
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

/// Waits until `cond` returns true, and returns whether it did. It gives up after 10,000 tries about 1 ms apart, which
/// takes 10 s or more.
bool waitFor(const std::function<bool()> &cond) {
    for (int i = 0; i < 10000 && !cond(); ++i) std::this_thread::sleep_for(1ms);
    return cond();
}

/// Checks that all six units are lowered ahead of any call, and that the first call of a held one publishes it without
/// lowering it again and counts it as used.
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

/// Checks that a first call of a unit that a speculative job is lowering joins the job: the unit is lowered once, and
/// published once.
///
/// The job is released 50 ms after a helper thread has started, and the call is expected to come sooner.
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

/// Checks that a unit whose speculative lowering failed goes back to `NotStarted`, and is lowered and published on its
/// first call.
void testFailedSpeculationLowersOnDemand() {
    FakeEngine f(4);
    f.specFailUnit = 1;
    auto s = specScheduler(f, 4, 2, 0);
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specFailed == 1 && s->totals().specLowered == 3; }));
    TEST_ASSERT(s->state(1) == UnitState::NotStarted);
    s->demand(1, 1);
    TEST_ASSERT(s->state(1) == UnitState::Published);
    TEST_ASSERT(f.lowered[1] == 1 && f.specLowered[1] == 0);   // `f` does not count the lowering that failed
    TEST_ASSERT(s->speculationNote(1) == eco::jit::SpeculationNote::Failed);
}

/// Checks that speculation pauses once the held units reach the limit on held bytes, and that publishing one of them
/// lets it lower one more.
void testHeldBudget() {
    FakeEngine f(10);
    auto s = specScheduler(f, 10, 2, 3);   // room for three units
    s->markMainStarted();
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 3; }));
    std::this_thread::sleep_for(120ms);
    TEST_ASSERT(s->totals().specLowered == 3);
    TEST_ASSERT(s->totals().heldPeakBytes == 3);
    s->demand(0, 0);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 4; }));
}

/// Checks that no unit is lowered ahead in the first 100 ms while `admit` returns false, and that all of them are once
/// it returns true.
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

/// Checks that seeded units are lowered ahead before any other, in the order given, and that the first unit by number
/// comes next.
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

/// The number of calls of `onSpecThreadEnding` since `testExitCancelsSpeculation` began.
std::atomic<int> gSpecEnding{0};
/// Counts a compile thread that is ending. It is a `threadEnding` hook.
void onSpecThreadEnding() { ++gSpecEnding; }

/// Checks that `finishForExit` cancels a running speculative job, whose unit goes back to `NotStarted`, and that only
/// the first call of it reports `first`. Neither compile thread has begun to end 20 ms later, and both have ended once
/// the scheduler is destroyed.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs `scenario` in a forked child, whose exit status is the scenario's result, and returns how the child ended and
/// what it wrote to stderr. An alarm ends the child after 20 s.
ForkedChild::ChildResult inChild(const std::function<int()> &scenario) {
    return ForkedChild::runInChild([&] {
        alarm(20);   // so that a hang fails this case and does not stop the suite
        return scenario();
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Fails the test unless the child exited with status 0. The message holds what the child wrote to stderr.
void expectChildOk(const ForkedChild::ChildResult &r) {
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

/// Checks `cond` in a scenario that `inChild` runs. If it is false, prints it with its line number on stderr and
/// returns 1 from the enclosing function, which must return `int`. It is a macro so that it can return, and
/// can print the text of `cond`.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

/// Checks that `finishForExit` does not cancel a speculative job that a first call has joined. Both calls are still
/// waiting 30 ms later. Once the job is released both return, and the unit has been lowered once and published once.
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
    TEST_ASSERT(!finished.load() && !called.load());
    f.release = true;
    caller.join();
    exiter.join();
    TEST_ASSERT(s->state(0) == UnitState::Published);
    TEST_ASSERT(f.lowered[0] == 1 && f.published[0] == 1);
    TEST_ASSERT(s->totals().specCancelled == 0);
}

/// Checks that when a joined speculative job fails, the unit is lowered again for the waiting call, once, and published
/// once.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that when the thread of a joined speculative job is parked after a fatal error, the unit is lowered again for
/// the waiting call, once, and published once.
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
        std::_Exit(0);   // leaves without destroying the scheduler, which has a parked thread
    }));
}
#endif

/// Checks that under policy `Refs` `finishForExit` cancels the build of the reference graph and waits for it to return.
/// Otherwise a compile thread could still be at work after the exit.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `finishForExit` returns when the compile thread that is publishing a unit calls it, instead of waiting
/// for that thread's own work, and that the unit is then published. Code that runs while a unit is linked can end the
/// process in this way.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a `std::bad_alloc` thrown by a speculative job does not end the process. It counts as a failed job, and
/// the unit is lowered again on its first call.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a first call after `finishForExit` ends the process with status 125 and a message, for a unit on which
/// no work has begun. If the call waited for ever instead, this test would hang, because its child has no alarm.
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

/// Creates a scheduler for `f` that speculates under `policy`, on every compile thread but thread 0, with limits on how
/// far and for how long.
///
/// `reach` and `quiet` are the members of `SpeculationOptions` with those names. `graph` is the reference graph, which
/// only policy `Refs` uses: for each unit, the units it refers to. `deep` is the graph for the steps after the first;
/// if it is empty, every step uses `graph`. `f` must outlive the scheduler.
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

/// Checks the functions that decide whether speculation may go on, at and around their limits: `speculationArmed`,
/// `speculationQuietWindow` and `withinSpeculationReach`. It also checks that with the defaults of `SpeculationOptions`
/// the quiet window is still open after a year and a depth of `UINT32_MAX` - 1 is within reach.
void testBoundDecisions() {
    using D = std::chrono::steady_clock::duration;
    const D q = std::chrono::milliseconds(300);
    TEST_ASSERT(eco::jit::speculationArmed(D::zero(), q));
    TEST_ASSERT(eco::jit::speculationArmed(q - std::chrono::nanoseconds(1), q));
    TEST_ASSERT(!eco::jit::speculationArmed(q, q));
    TEST_ASSERT(!eco::jit::speculationArmed(std::chrono::hours(1), q));
    TEST_ASSERT(!eco::jit::speculationArmed(D::zero(), D::zero()));
    // The percentage of the time from main to the first call is longer than `q` only in the third case.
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

/// Checks a reach of 2 under policy `Refs`, on a chain in which each unit refers to the next. The first call of unit 0
/// has units 1 and 2 lowered ahead. The first call of unit 2, which is held, is a new starting point and has units 3
/// and 4 lowered. Each time, no further unit has been lowered 150 ms later.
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
    s->demand(2, 2);
    TEST_ASSERT(s->state(2) == UnitState::Published && f.lowered[2] == 1);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 4; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 4);
    TEST_ASSERT(s->state(3) == UnitState::Held && s->state(4) == UnitState::Held);
    TEST_ASSERT(s->state(5) == UnitState::NotStarted);
    std::lock_guard<std::mutex> lock(f.orderMutex);
    TEST_ASSERT((f.specOrder == std::vector<uint32_t>{1, 2, 3, 4}));
}

/// Checks policy `Refs` with two graphs and a reach of 3: what a published unit refers to is read from the first graph,
/// and what a held unit refers to from the deep one.
///
/// - The first call of unit 0 has 1 and 2 lowered, from the first graph, and not 9, which only the deep graph gives.
/// - Held unit 1 then leads to 3, and not to 4, which only the first graph gives. Held unit 3 leads to 5 in the same
///   way, and not to 6.
/// - Held unit 5 is at depth 3, so it leads to nothing: 7 would be at depth 4.
/// - The first call of unit 3 then has 6 lowered, from the first graph. Unit 5, also there, is held already.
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
    s->demand(3, 3);
    TEST_ASSERT(s->state(3) == UnitState::Published && f.lowered[3] == 1);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered == 5; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 5);
    TEST_ASSERT(s->state(6) == UnitState::Held);
    TEST_ASSERT(s->state(4) == UnitState::NotStarted && s->state(7) == UnitState::NotStarted);
}

/// Checks the quiet window, of 150 ms, under policy `Plan`. Once it has passed since the latest first call, no new
/// speculative job starts, but the one in progress still ends with its unit held. Another first call starts speculation
/// again, which stops once more before every unit is lowered. `finishForExit` then finds no work in flight.
///
/// The case depends on time: units 0 to 2 must be lowered, and unit 3 begun, within the first window.
void testQuietStop() {
    constexpr uint32_t n = 60;
    FakeEngine f(n);
    f.slowUnit = 3;   // units 0 to 2 are lowered first
    f.ignoreCancel = true;
    f.specSleepMs = 5;
    auto s = boundedScheduler(f, n, 2, eco::jit::SpeculatePolicy::Plan, UINT32_MAX, 150ms);
    s->markMainStarted();
    s->demand(59, 1);   // the window opens with the first call, not with main
    TEST_ASSERT(waitFor([&] { return f.slowBegun.load(); }));
    std::this_thread::sleep_for(250ms);   // longer than the window
    f.release = true;
    TEST_ASSERT(waitFor([&] { return s->state(3) == UnitState::Held; }));
    std::this_thread::sleep_for(150ms);
    TEST_ASSERT(s->totals().specLowered == 4);
    TEST_ASSERT(s->totals().specCancelled == 0);
    TEST_ASSERT(s->state(4) == UnitState::NotStarted);
    s->demand(50, 1);
    TEST_ASSERT(s->state(50) == UnitState::Published);
    TEST_ASSERT(waitFor([&] { return s->totals().specLowered > 4; }));
    // Long enough for all the other units to be lowered ahead, at 5 ms each, if the window did not close.
    std::this_thread::sleep_for(400ms);
    const uint32_t stopped = s->totals().specLowered;
    TEST_ASSERT(stopped < n - 2);
    std::this_thread::sleep_for(100ms);
    TEST_ASSERT(s->totals().specLowered == stopped);
    eco::jit::ExitWait w = s->finishForExit();
    TEST_ASSERT(w.first && w.jobsWaited == 0);
}

/// Checks where `SpeculationOptions::enterSpeculativeRole` is called, with S = 2 and four compile threads: once on
/// thread 1, at most once on thread 2, and never on threads 0 and 3. On each thread it comes before any speculative
/// lowering and before the build of the reference graph.
///
/// It is not required on thread 2, because thread 1 may do all the work before thread 2 wakes.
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
    spec.speculativeThreads = 2;   // thread 3 then does nothing after main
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
            TEST_ASSERT(entered[e.thread]);
        }
    }
    TEST_ASSERT(roles[0] == 0 && roles[3] == 0);
    TEST_ASSERT(roles[1] == 1);
    TEST_ASSERT(roles[2] <= 1);
}

// ---------------------------------------------------------------------------------------------
// Tiering

using eco::jit::TierLowerResult;
using eco::jit::TierOptions;
using eco::jit::TierPolicy;
using eco::jit::TierState;

/// A stand-in for the engine in the tests of tiering. It counts, by unit, the tier-1 lowerings and links that succeed.
/// It also records the order in which lowerings begin, and the numbers of the compile threads that lower, link or enter
/// the tier role. It can make the work on a chosen unit wait or fail.
///
/// The members that choose a unit hold its number, or -1 for none. The scheduler's callbacks refer to this object, so
/// it must outlive the scheduler. "Lowering" and "publishing" mean the tier-1 work here, except in `demandLowered`.
struct TierFake {
    /// Creates a fake for units numbered from 0 to `units` - 1, in which all work succeeds.
    explicit TierFake(uint32_t units)
        : tierLowered(units), tierPublished(units), demandLowered(units), units(units) {}
    /// By unit: the lowerings and publications that succeeded, and the calls of the scheduler's `Lower`, which makes
    /// the tier-0 object for a first call or ahead of one.
    std::vector<std::atomic<int>> tierLowered, tierPublished, demandLowered;
    uint32_t units;
    std::mutex m;                             ///< Guards the four vectors below.
    std::vector<uint32_t> order;              ///< The units whose lowering began, in order.
    /// The numbers of the compile threads that called `lower`, `publish` and `TierOptions::enterTierRole`, one entry
    /// for each call.
    std::vector<int> lowerThreads, publishThreads, roleThreads;
    std::atomic<int> prepares{0}, dropped{0};     ///< The calls of `prepare` and `dropped` of `TierOptions`.
    std::atomic<bool> prepareBeforeLower{true};   ///< No unit was lowered before the first call of `prepare`.
    std::atomic<int> lowerSleepMs{0};         ///< How long the lowering of each unit but `holdUnit` sleeps.
    std::atomic<int> holdUnit{-1};            ///< Its lowering waits for `release`, or for its cancel flag.
    std::atomic<bool> holdBegun{false}, release{false};
    /// The units whose lowering returns `Abandoned`, throws `std::bad_alloc`, and gives up as after an LLVM fatal
    /// error, and the unit whose publication fails.
    std::atomic<int> failUnit{-1}, throwUnit{-1}, absorbUnit{-1}, publishFailUnit{-1};
    std::atomic<int> publishHoldUnit{-1};     ///< Its publication waits for `publishRelease`, and for nothing else.
    std::atomic<bool> publishBegun{false}, publishRelease{false};
    std::atomic<int> running{0}, maxRunning{0};   ///< The lowerings running now, and the most there were at once.
    /// The scheduler that `absorbUnit` needs. `tierScheduler` sets it; it is null before that. Not owned.
    std::atomic<UnitScheduler *> scheduler{nullptr};
    /// A test sets `afterExit` once `finishForExit` has returned. `ranAfterExit` then becomes true if `lower` or
    /// `publish` is called.
    std::atomic<bool> afterExit{false}, ranAfterExit{false};

    /// Lowers unit `u` as the members above say.
    ///
    /// `cancel` tells `holdUnit` to stop waiting. It may be null, and then only `release` ends the wait.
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
        if ((int)u == absorbUnit) scheduler.load()->absorbFatalOnThisThread();   // does not return
        if ((int)u == failUnit) return TierLowerResult::Abandoned;
        ++tierLowered[u];
        return TierLowerResult::Lowered;
    }
    /// Publishes unit `u` as the members above say. Returns false for `publishFailUnit`.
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
    /// Returns options that turn tiering on with `k` tier threads, make every unit eligible, and call this object,
    /// which must outlive the scheduler that gets them.
    ///
    /// `fallback` is copied to `TierOptions::fallback`. The scheduler works that member out for itself, so the argument
    /// has no effect.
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

/// Creates a scheduler for the units of `f` with `threads` compile threads, `S` of them speculative, and the tier
/// options `tier`, and stores its address in `f.scheduler`.
///
/// If `S` is not 0, it speculates under policy `Plan`, and `specAdmit` is `SpeculationOptions::admit`, where null
/// admits every job. Making tier-0 objects and publishing them always succeeds. `specLowered`, if not null, counts the
/// speculative lowerings begun. It and `f` must outlive the scheduler.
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

/// Makes the first call of each unit below `n`, in order, so that all of them are published.
void publishAll(UnitScheduler &s, uint32_t n) {
    for (uint32_t u = 0; u < n; ++u) s.demand(u, u);
}

/// Checks that units queued with `lowBar`, called class B, are lowered after all the others, called class A, and that
/// each class is lowered in the order of the requests.
///
/// A unit already queued in class B is refused for class A. `waitTierIdle` returns once all eight units are published,
/// and the totals count those of class B separately as well.
void testTierClassesAThenB() {
    constexpr uint32_t n = 12;
    TierFake f(n);
    f.holdUnit = 0;   // occupies the one tier thread while the queues fill
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, n);
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    for (uint32_t u : {1u, 2u, 3u}) TEST_ASSERT(s->requestTierUp(u, /*lowBar=*/true));
    for (uint32_t u : {4u, 5u}) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(s->requestTierUp(6, true));
    TEST_ASSERT(s->requestTierUp(7));
    TEST_ASSERT(!s->requestTierUp(1, false));
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    TEST_ASSERT((f.order == std::vector<uint32_t>{0, 4, 5, 7, 1, 2, 3, 6}));
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierQueued == 8 && t.tierLowBarQueued == 4 && t.tierPublished == 8);
}

/// Checks that `profileJoined(true)` has the split facts built although no unit is queued, and that they are not built
/// again for the first unit. Without that call, or after `profileJoined(false)`, they have not been built 50 or 100 ms
/// after main started.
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

/// Checks that a scheduler made without `TierOptions` refuses a published unit, which is `Ineligible`, reports 0 for
/// the tier policy, threads and queued units, and has nothing for `waitTierIdle` to wait for.
void testTierOffByDefault() {
    auto s = makeScheduler(4, 3, {}, [](uint32_t, uint32_t) { return true; });
    s->markMainStarted();
    s->demand(1, 1);
    TEST_ASSERT(!s->requestTierUp(1));
    TEST_ASSERT(!s->tieringRunning());
    TEST_ASSERT(s->tierState(1) == TierState::Ineligible);
    TEST_ASSERT(s->waitTierIdle(120s));
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPolicy == 0 && t.tierQueued == 0 && t.tierThreads == 0);
}

/// Checks that `requestTierUp` accepts only a unit that is published and `Cold`, and only after main has started. The
/// comment beside a refusal gives its reason. Unit 3 is refused at the end because it is `Abandoned`.
///
/// It also checks that a unit accepted once is lowered and published once, that `abandonTier` succeeds only the first
/// time, and that the split facts are built once, before any unit is lowered.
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
    TEST_ASSERT(!s->requestTierUp(0));   // not published
    TEST_ASSERT(!s->requestTierUp(5));   // not eligible
    TEST_ASSERT(!s->requestTierUp(99));  // no such unit
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(!s->requestTierUp(1));   // queued, or further on
    TEST_ASSERT(waitFor([&] { return s->tierState(1) == TierState::Hot; }));
    TEST_ASSERT(!s->requestTierUp(1));   // `Hot`
    f.failUnit = 2;
    s->demand(2, 2);
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Abandoned; }));
    TEST_ASSERT(!s->requestTierUp(2));   // `Abandoned`
    s->demand(3, 3);
    TEST_ASSERT(s->abandonTier(3) && !s->abandonTier(3));
    TEST_ASSERT(!s->requestTierUp(3));
    TEST_ASSERT(f.tierLowered[1] == 1 && f.tierPublished[1] == 1 && f.tierPublished[2] == 0);
    TEST_ASSERT(f.prepares == 1 && f.prepareBeforeLower);
}

/// Checks which threads do the tier work with eight compile threads, S = 3 and k = 2. Units are lowered only on threads
/// 4 and 5, which are the first two above the speculative ones, at most two at once, and are linked only on thread 0.
///
/// `enterTierRole` is called only on threads 4 and 5, and at most once on each. That it comes before a thread's first
/// job is not checked.
void testTierThreadsAreTheIdleOnes() {
    constexpr uint32_t n = 60;
    TierFake f(n);
    f.lowerSleepMs = 1;
    // Speculation is refused, so that every unit is lowered by its first call.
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

/// Checks that only thread 0 links tier objects in two arrangements in which tier work shares a thread with other work.
///
/// - With four compile threads, S = 0 and k = 2, units are lowered on threads 1 and 2. `enterTierRole`, where the
///   engine lowers a thread's priority, is not called, because these threads serve first calls too.
/// - With two compile threads, S = 1 and k = 0, which is the fallback, the speculative thread lowers all the units, one
///   at a time. `enterTierRole` is not called there either.
void testTierLinkOnlyOnThreadZero() {
    {
        TierFake f(30);
        auto s = tierScheduler(f, 4, 0, f.options(2));
        s->markMainStarted();
        publishAll(*s, 30);
        for (uint32_t u = 0; u < 30; ++u) TEST_ASSERT(s->requestTierUp(u));
        TEST_ASSERT(s->waitTierIdle(60s));
        std::lock_guard<std::mutex> lock(f.m);
        TEST_ASSERT(f.roleThreads.empty());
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
        TEST_ASSERT(f.roleThreads.empty());
        for (int t : f.lowerThreads) TEST_ASSERT(t == 1);
        for (int t : f.publishThreads) TEST_ASSERT(t == 0);
        TEST_ASSERT(f.lowerThreads.size() == 30 && f.publishThreads.size() == 30);
        TEST_ASSERT(f.maxRunning == 1);
    }
}

/// Checks the order of work under the fallback, where one thread both speculates and lowers tier jobs: when the tier
/// job starts, every other unit has been lowered ahead.
///
/// The order is put to the test only if the tier job is requested before speculation has run out of units, which the
/// test does not make sure of. A second scheduler shows that a tier job does run if speculation has units left but
/// is refused memory for them.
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
    TEST_ASSERT(specAtTier == (int)n - 1 && specLowered == (int)n - 1);
    TEST_ASSERT(f.maxRunning == 1);
    // Speculation that is refused memory for good must not keep tier jobs waiting as well.
    TierFake g(n);
    auto s2 = tierScheduler(g, 2, 1, g.options(0, /*fallback=*/true), [](unsigned) { return false; });
    s2->markMainStarted();
    s2->demand(0, 0);
    TEST_ASSERT(s2->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return s2->tierState(0) == TierState::Hot; }));
}

/// Checks sync mode: when `demand` returns after main has started, an eligible unit is already `Hot`, and when
/// `markMainStarted` returns, so are the two units published before main. A unit that is not eligible stays so.
///
/// On which thread the work is done is not checked. Nor is the refusal of requests by sync mode as such, because the
/// two units that are requested would be refused in any mode.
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
    TEST_ASSERT(s->tierState(0) == TierState::Hot && s->tierState(1) == TierState::Hot);
    for (uint32_t u = 2; u < 8; ++u) {
        s->demand(u, u);
        TEST_ASSERT(s->tierState(u) == (u == 6 ? TierState::Ineligible : TierState::Hot));
        TEST_ASSERT(f.tierPublished[u] == (u == 6 ? 0 : 1));
    }
    TEST_ASSERT(!s->requestTierUp(6) && !s->requestTierUp(3));
    f.failUnit = 7;   // without effect, because unit 7 is `Hot` already
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPublished == 7 && t.tierQueued == 7 && t.tierAbandoned == 0);
    TEST_ASSERT(f.prepares == 1 && f.prepareBeforeLower);
    TEST_ASSERT(s->waitTierIdle(1s));
}

/// Checks what `stopTiering` does to units at each stage.
///
/// - Queued units, and one that is lowered and waits for its link, are `Abandoned` when the call returns.
/// - The unit being lowered goes on to its end and is then `Abandoned`.
/// - The unit being linked becomes `Hot`.
///
/// `TierOptions::dropped` is called twice. For which units is not checked. Later requests are refused, a first call
/// still publishes its unit, at tier 0, and a second stop leaves the totals right.
void testTierStopAbandonsQueued() {
    TierFake f(10);
    f.holdUnit = 0;
    f.publishHoldUnit = 1;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 8);
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(waitFor([&] { return f.publishBegun.load(); }));   // occupies thread 0
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Linking; }));   // waits for thread 0
    TEST_ASSERT(s->requestTierUp(0));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    for (uint32_t u = 3; u < 6; ++u) TEST_ASSERT(s->requestTierUp(u));
    TEST_ASSERT(!s->waitTierIdle(20ms));
    s->stopTiering();
    TEST_ASSERT(!s->tieringRunning());
    TEST_ASSERT(s->tierState(2) == TierState::Abandoned && f.dropped == 1);
    for (uint32_t u = 3; u < 6; ++u) TEST_ASSERT(s->tierState(u) == TierState::Abandoned);
    TEST_ASSERT(!s->requestTierUp(6));
    f.release = true;
    f.publishRelease = true;
    TEST_ASSERT(s->waitTierIdle(120s));
    TEST_ASSERT(s->tierState(0) == TierState::Abandoned && s->tierState(1) == TierState::Hot);
    TEST_ASSERT(f.dropped == 2);
    s->demand(9, 9);
    TEST_ASSERT(s->state(9) == UnitState::Published && s->tierState(9) == TierState::Cold);
    s->stopTiering();
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierPublished == 1 && t.tierAbandoned == 5 && t.tierCancelled == 0);
}

/// Checks memory admission. After 120 ms in which `TierOptions::admit` refuses the memory for the split facts, they
/// have not been built and unit 0 is still `Queued`. Once it allows that much, which is enough for a job too, the units
/// are lowered without another request.
///
/// It also checks that speculation's `admit` is told of at least one running background job, which can only be tier
/// work, because speculation itself is always refused. The number of running jobs that `TierOptions::admit` is given is
/// recorded and not checked.
void testTierAdmission() {
    TierFake f(8);   // units 6 and 7 are never called, so that speculation always has a unit to ask for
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
    allowBytes = eco::jit::kTierFactsBytes;   // nothing notifies the scheduler, which asks again by itself
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));
    TEST_ASSERT(waitFor([&] { return s->tierState(1) == TierState::Hot; }));
    TEST_ASSERT(waitFor([&] { return specSawRunning >= 1; }));
    f.release = true;
    TEST_ASSERT(s->waitTierIdle(60s));
    TEST_ASSERT(f.prepares == 1 && s->tierState(0) == TierState::Hot);
}

/// Checks when the split facts are built and what a failure does, in three runs in which `prepare` returns true,
/// returns false, and throws `std::bad_alloc`.
///
/// In each run `prepare` has not been called 30 ms after main started, with nothing queued, and is called once in all.
/// If it succeeds, units are lowered after it. If it fails, tiering stops: the queued units are `Abandoned`, none is
/// lowered, later requests are refused, and a first call still publishes its unit.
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
        TEST_ASSERT(prepares == 0);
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

/// Checks that `finishForExit` cancels a build of the split facts and waits for it to return. Although the build then
/// reports failure, tiering is not stopped by it: the waiting unit stays `Queued` and nothing is `Abandoned`.
///
/// The check that no tier work is left in flight is for the whole process.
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
    TEST_ASSERT(s->tierState(0) == TierState::Queued);
    const eco::jit::LazyTotals t = s->totals();
    TEST_ASSERT(t.tierExitWaitNs > 0 && t.tierAbandoned == 0 && t.tierFactsNs > 0);
    TEST_ASSERT(f.order.empty());
}

/// Checks that units are lowered in the order in which they were requested. The first unit occupies the one tier thread
/// until all of them have been requested.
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

/// Checks forced mode, in which units are tiered without a request.
///
/// - Without a selection, a unit published before main is still `Cold` 20 ms later and becomes `Hot` after
///   `markMainStarted`. One published after main becomes `Hot` too. One that is not eligible, and one that is not
///   published, are left alone.
/// - With a selection, only the two selected units become `Hot`, and a request for another is refused.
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
        TEST_ASSERT(s->tierState(0) == TierState::Cold && f.order.empty());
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

/// Checks what `finishForExit` does to units at each stage.
///
/// - Queued units stay `Queued`.
/// - The unit being lowered is told to cancel, and is `Cancelled`.
/// - The unit that is lowered and waits for its link is `Cancelled`. `TierOptions::dropped` is called once; for which
///   unit is not checked.
/// - The unit being linked becomes `Hot`. The exit has not returned 30 ms after the other job was cancelled, while the
///   link is held up, and returns once it ends.
///
/// Afterwards a request is refused, and in the next 100 ms no unit is lowered or linked.
void testTierExit() {
    TierFake f(10);
    f.publishHoldUnit = 1;
    f.holdUnit = 3;
    auto s = tierScheduler(f, 3, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 8);
    TEST_ASSERT(s->requestTierUp(1));
    TEST_ASSERT(waitFor([&] { return f.publishBegun.load(); }));          // occupies thread 0
    TEST_ASSERT(s->requestTierUp(2));
    TEST_ASSERT(waitFor([&] { return s->tierState(2) == TierState::Linking; }));   // waits for thread 0
    TEST_ASSERT(s->requestTierUp(3));
    TEST_ASSERT(waitFor([&] { return f.holdBegun.load(); }));             // occupies the tier thread
    TEST_ASSERT(s->requestTierUp(4) && s->requestTierUp(5));
    std::atomic<bool> exited{false};
    eco::jit::ExitWait w;
    std::thread exiter([&] {
        w = s->finishForExit();
        exited = true;
    });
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
// Loop entries

using eco::jit::EntryState;

/// A stand-in for the part of the engine that makes loop entries, used beside a `TierFake`. It records the compile
/// threads on which entries are lowered and linked, and can make the work on a chosen site wait, fail or be refused.
///
/// The members that choose a site hold its number, or -1 for none. The scheduler's callbacks refer to this object, so
/// it must outlive the scheduler.
struct EntryFake {
    std::mutex m;   ///< Guards the three vectors below.
    std::vector<int> lowerThreads, linkThreads;   ///< One entry for each lowering begun, and for each link.
    std::vector<std::pair<uint32_t, EntryState>> dropped;   ///< What `TierOptions::droppedEntry` was told, in order.
    /// The site whose lowering waits for `release` or for its cancel flag, the one whose lowering returns `Abandoned`,
    /// and the one whose link returns `Refused`.
    std::atomic<int> holdSite{-1}, failSite{-1}, refuseSite{-1};
    std::atomic<bool> holdBegun{false}, release{false};
    /// Gives `t` this object's callbacks for loop entries, and `sites` sites.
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

/// Checks the life of loop entries. A request is refused before main, for a site that has been requested already, and
/// for a site number that is too large.
///
/// Of the three sites accepted, one ends `Armed`, one `Failed` because its lowering fails, and one `Refused` because
/// its link is refused. `droppedEntry` is told of none of them. Entries are not lowered on thread 0, and are linked
/// only there. The units stay `Cold`, and the split facts are built once.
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
    TEST_ASSERT(!s->requestLoopEntry(1, 3));   // requested already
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
    TEST_ASSERT(f.prepares == 1);
    s->finishForExit();
}

/// Checks that `finishForExit` cancels the loop entry being lowered and the queued one, and that a site requested after
/// it is refused and `Cancelled`.
///
/// `droppedEntry` is told of the queued site and the late one. It is not told of the one being lowered, because the
/// lowering itself returns `Cancelled`.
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
    TEST_ASSERT(s->requestLoopEntry(1, 6));   // waits, because the one tier thread is occupied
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

/// Checks that `stopTiering` makes the queued loop entry `Abandoned`, and the one being lowered as well once it has
/// been lowered, and that a site requested later is refused and `Abandoned`. None is linked, and `droppedEntry` is
/// called three times.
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
/// Checks a tier job that is given up after a fatal error. Its unit is `Abandoned`, its thread, number 1, is parked,
/// and thread 2 lowers the units requested afterwards, which become `Hot`.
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
            CHILD_CHECK(f.lowerThreads[1] == 2 && f.lowerThreads[2] == 2);
        }
        s->demand(5, 5);   // unit 5 is published already, so this returns at once
        std::_Exit(0);     // leaves without destroying the scheduler, which has a parked thread
    }));
}

/// Checks that `absorbFatalOnThisThread` returns, instead of parking the thread, when it is called while a tier object
/// is being linked. The link then succeeds, and a later first call is served.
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
        s->demand(3, 3);   // any of the three threads may serve it
        CHILD_CHECK(s->state(3) == UnitState::Published);
        return 0;
    }));
}
#endif

/// Checks that a unit whose lowering throws `std::bad_alloc`, and one whose link fails, are `Abandoned`, and that the
/// other two units requested become `Hot`. An exception that was not caught would end the test process.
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

/// Checks tier jobs that are taken while the program's module is still being loaded, which can happen when the program
/// comes from the cache. Such a job can only look its unit up.
///
/// The units found become `Hot`. Each unit not found is parked: it stays `Queued` and holds no thread, so with only one
/// tier thread the units behind it still get their turn. Until the module is there the split facts are not built,
/// because that would wait for the module and occupy the thread, and nothing is lowered.
///
/// Once the module is there, the facts are built once and the parked units are lowered in the order of their requests.
void testTierParkedUntilModule() {
    constexpr uint32_t n = 6;
    TierFake f(n);
    std::atomic<bool> module{false};
    std::atomic<int> lookups{0};
    TierOptions o = f.options(1);   // one tier thread
    o.moduleReady = [&] { return module.load(); };
    // It waits for the module, so if it were called too early it would occupy the one tier thread.
    o.prepare = [&](const std::atomic<bool> &cancel) {
        ++f.prepares;
        while (!module && !cancel) std::this_thread::sleep_for(1ms);
        return module.load();
    };
    // Units with an even number are found.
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
    TEST_ASSERT(!s->waitTierIdle(20ms));   // parked units count as waiting work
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

/// Checks what becomes of parked units when the run ends or tiering stops. At the exit they stay `Queued`, and
/// `finishForExit` finds no tier work to wait for, so it does not wait for the module. After `stopTiering` they are
/// `Abandoned`. In both cases the module then arrives, and 50 ms later the split facts have not been built and nothing
/// has been lowered or published.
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

/// Checks that `waitTierIdle` returns true if nothing has been queued, false if a job is still running when its limit
/// is reached, and true once both units are `Hot`.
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

/// Checks that tier work leaves alone the totals of pauses, of units, functions and operations lowered, and of
/// speculation, which is off here. Each of the ten units is lowered once for its first call and once at tier 1.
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

/// Checks that first calls do not wait for the queue of tier jobs: 20 of them have returned before the 20 tier jobs
/// requested earlier are all published. Each tier job takes at least 5 ms.
///
/// There are two compile threads and no speculation, so both threads serve first calls. Thread 0, which lowers no tier
/// job, could serve them all, so this does not show that the tier thread takes a first call before a tier job. The test
/// also checks that units are lowered only on thread 1 and linked only on thread 0.
void testTierDemandFirst() {
    TierFake f(40);
    f.lowerSleepMs = 5;
    auto s = tierScheduler(f, 2, 0, f.options(1));
    s->markMainStarted();
    publishAll(*s, 20);
    for (uint32_t u = 0; u < 20; ++u) TEST_ASSERT(s->requestTierUp(u));
    for (uint32_t u = 20; u < 40; ++u) s->demand(u, u);
    TEST_ASSERT(s->totals().tierPublished < 20);
    TEST_ASSERT(s->waitTierIdle(60s));
    std::lock_guard<std::mutex> lock(f.m);
    for (int t : f.lowerThreads) TEST_ASSERT(t == 1);
    for (int t : f.publishThreads) TEST_ASSERT(t == 0);
}

}  // namespace

/// Checks that `runPartsBeforeMain`, called while a unit is lowered, runs each of 50 parts once and on a compile
/// thread, with `threads` compile threads. Which thread runs which part is not checked.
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

/// Runs `partsRunOnce` with four compile threads, so that others may help the caller.
void testPartsRunOnce() { partsRunOnce(4); }
/// Runs `partsRunOnce` with one compile thread, which must run all the parts itself.
void testPartsOneThread() { partsRunOnce(1); }

/// Checks that `runPartsBeforeMain` returns false and runs no part once main has started.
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
