// Races `UnitScheduler` and `LoadLatch` against fake work, in a program built with ThreadSanitizer.
//
// The scheduler decides which compile thread of the lazy JIT lowers and links which unit, normally one or
// more functions that are compiled together. The latch lets threads wait for a load that runs beside the
// program. A missing lock or a wrong order in either could go unnoticed in a real run, because it does harm
// only when the threads happen to meet in an unlucky way. The target `jit-scheduler-tsan` builds this
// program without LLVM. It does not run it.
//
// Nothing is compiled or linked. A round makes a scheduler, a latch or both, with fake callbacks. The
// callback that lowers sleeps for a short random time in most rounds. The one that publishes a unit
// normally stores the unit's value in its slot, an atomic word, with a release store: the unit's
// number plus 1 at tier 0, and `kUnits` more than that at tier 1. In the demand, exit, speculative and
// tier rounds, a thread calls `demand` for one unit after another, and after each call that returns it
// reads the unit's slot with an acquire load. Such a thread is called a demander. Seeds are fixed, but the
// interleaving of the threads differs from run to run.
//
// A check that does not hold prints "FAIL" and calls `std::exit(1)`. A data race is reported by
// ThreadSanitizer, not by these checks, so "ok" and status 0 do not say that there was no race: its
// warnings must be looked for in the output as well.
//
// What the rounds establish:
//
// - `demandRound`: once `demand` returns, the slot holds the unit's value, and there are as many
//   publications as units. Two demanders overlap on a tenth of the units.
// - `partsRound`: `runPartsBeforeMain` accepts the call, and its caller sees what each part wrote to plain memory.
// - `exitRound`: `finishForExit`, called while another thread demands units, leaves the slot of each
//   published unit filled, and no unit is published in the 5 ms after it.
// - `speculativeRound`: a unit is lowered at most once, or twice if its speculative job failed, not
//   counting cancelled jobs, and is published at most once. The size of the held objects and the number
//   of entries into the speculative role stay within bounds. With a limited reach, only units within that
//   many reference steps of a seed or of a unit in the demander's list are lowered ahead.
// - `tierRound`: a unit is lowered successfully at tier 1 at most once and published there at most once,
//   on the threads that have those roles. The slot of a `Hot` unit holds the tier-1 value, no more
//   speculative and tier jobs run at once than the fake memory allows, the totals add up, and no tier-1
//   lowering or link begins in the 5 ms after `finishForExit`.
// - `entryRound`: the entry of a loop is lowered successfully at most once and linked at most once, with
//   links on thread 0 only, and its state and the totals agree with that.
// - `latchRound`: a wait that succeeds sees what the load wrote, the exit does not return while the
//   load runs, and a load held until exit does not run.
//
// Among what is not tested: a first call or a start-up unit that cannot be lowered, sync mode, the
// `select` set, `stopTiering`, `abandonTier`, a `prepare` that fails, LLVM fatal errors and the parking
// of threads, `LoadLatch::park` and a load that fails. Tier-1 and loop-entry requests stop before
// `finishForExit` is called, so none races with it. At most two threads call `demand` on a scheduler at a
// time, so at most two first calls wait at a time, whatever the number of compile threads.
//
// Nothing checks that a unit was speculated, that a request led to tier-1 work, or that a loop entry was
// armed, so a scheduler that did none of these would pass.

#include "EcoLoadLatch.h"
#include "EcoUnitScheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using eco::jit::LowerOutcome;
using eco::jit::LowerReason;
using eco::jit::LowerResult;
using eco::jit::UnitScheduler;
using eco::jit::UnitState;

namespace {

/// The number of units in a demand, exit or tier round. It is also what a unit's tier-1 value has above its
/// tier-0 value.
constexpr uint32_t kUnits = 10000;

/// Prints `what` and `u` on stderr and calls `std::exit(1)`. `u` is printed as a unit, but some callers pass
/// a loop site, a count or 0. May be called on any thread.
[[noreturn]] void fail(const char *what, uint32_t u) {
    std::fprintf(stderr, "FAIL: %s (unit %u)\n", what, u);
    std::exit(1);
}

/// Demands each unit in a random order, with `threads` compile threads and no speculation, and checks its
/// slot when `demand` returns. A second demander asks for a tenth of the units, starting from the other end
/// of the same order.
///
/// At the end the number of publications must equal the number of units.
void demandRound(unsigned threads, uint32_t seed) {
    std::vector<std::atomic<uint64_t>> slots(kUnits);
    std::atomic<uint32_t> made{0};
    UnitScheduler s(
        kUnits, threads, eco::jit::kCompileThreadStackBytes, {},
        [&](uint32_t u, uint32_t, LowerReason, const std::atomic<bool> *) {
            thread_local std::mt19937 rng(seed + u);
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 51));
            return LowerOutcome{LowerResult::Lowered, 0};
        },
        [&](uint32_t u, uint32_t) {
            slots[u].store(u + 1, std::memory_order_release);
            ++made;
            return true;
        });
    std::vector<uint32_t> order(kUnits);
    for (uint32_t u = 0; u < kUnits; ++u) order[u] = u;
    std::shuffle(order.begin(), order.end(), std::mt19937(seed));
    std::thread second([&] {
        for (uint32_t k = 0; k < kUnits; k += 10) {
            uint32_t u = order[kUnits - 1 - k];
            s.demand(u, u);
            if (slots[u].load(std::memory_order_acquire) != u + 1) fail("stale slot (second)", u);
        }
    });
    for (uint32_t u : order) {
        s.demand(u, u);
        if (slots[u].load(std::memory_order_acquire) != u + 1) fail("stale slot", u);
    }
    second.join();
    if (made != kUnits) fail("a unit was made twice or not at all", made);
}

/// Has unit 0 run `parts` parts through `runPartsBeforeMain` while it is lowered, and checks that the call is
/// accepted and that the result of each part is there when it returns.
///
/// Each part sleeps 0-30 us and writes a plain, not atomic, value, so ThreadSanitizer would report a call
/// that did not order those writes before its caller's reads. Three more units are then published before main
/// and the others are demanded after it. For the first three only success is checked, and for the others only
/// that `demand` returns.
void partsRound(unsigned threads, uint32_t parts, uint32_t seed) {
    std::vector<uint64_t> results(parts, 0);
    std::atomic<uint32_t> bad{0};
    UnitScheduler *self = nullptr;
    UnitScheduler s(
        64, threads, eco::jit::kCompileThreadStackBytes, {},
        [&](uint32_t u, uint32_t, LowerReason, const std::atomic<bool> *) {
            if (u == 0) {
                if (!self->runPartsBeforeMain(parts, [&](uint32_t k) {
                        thread_local std::mt19937 rng(seed + k);
                        std::this_thread::sleep_for(std::chrono::microseconds(rng() % 31));
                        results[k] = (uint64_t)k * 7 + 1;
                    }))
                    ++bad;
                for (uint32_t k = 0; k < parts; ++k)
                    if (results[k] != (uint64_t)k * 7 + 1)
                        ++bad;
            }
            return LowerOutcome{LowerResult::Lowered, 0};
        },
        [&](uint32_t, uint32_t) { return true; });
    self = &s;
    const uint32_t data[] = {0};
    if (!s.runAll(data)) fail("the parts unit failed", 0);
    const uint32_t startUp[] = {1, 2, 3};
    if (!s.runAll(startUp)) fail("a start-up unit failed", 1);
    if (bad) fail("a part ran wrong or the call was refused", bad);
    s.markMainStarted();
    for (uint32_t u = 4; u < 64; ++u) s.demand(u, u);
}

/// Calls `finishForExit` up to 20 ms after a detached demander has started to ask for the units in order.
///
/// Afterwards the slot of each published unit must hold its value, and the number of publications must not
/// change for 5 ms. A later publication would be missed. `finishForExit` is then called again, which must
/// return.
///
/// The scheduler and what its callbacks use are leaked on purpose: the demander may be inside `demand` for a
/// unit that will not be made. It then blocks for ever, in `demand` or in the handler set here.
void exitRound(unsigned threads, uint32_t seed) {
    auto *slots = new std::vector<std::atomic<uint64_t>>(kUnits);
    auto *made = new std::atomic<uint32_t>(0);
    auto *stop = new std::atomic<bool>(false);
    auto *s = new UnitScheduler(
        kUnits, threads, eco::jit::kCompileThreadStackBytes, {},
        [seed](uint32_t u, uint32_t, LowerReason, const std::atomic<bool> *) {
            thread_local std::mt19937 rng(seed ^ u);
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 51));
            return LowerOutcome{LowerResult::Lowered, 0};
        },
        [slots, made](uint32_t u, uint32_t) {
            (*slots)[u].store(u + 1, std::memory_order_release);
            ++*made;
            return true;
        });
    s->setAfterExitHandler([](const char *) {
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    });
    std::thread demander([s, slots, stop] {
        for (uint32_t u = 0; u < kUnits && !stop->load(); ++u) {
            s->demand(u, u);
            if ((*slots)[u].load(std::memory_order_acquire) != u + 1) fail("stale slot (exit)", u);
        }
    });
    demander.detach();
    std::this_thread::sleep_for(std::chrono::microseconds(std::mt19937(seed)() % 20000));
    stop->store(true);
    s->finishForExit();
    const uint32_t afterExit = made->load();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (made->load() != afterExit) fail("a unit was made after finishForExit", afterExit);
    for (uint32_t u = 0; u < kUnits; ++u)
        if (s->state(u) == UnitState::Published && (*slots)[u].load(std::memory_order_acquire) != u + 1)
            fail("a published unit's slot is stale", u);
    s->finishForExit();
}

/// Demands a random third of the units, in a random order, while the other `threads - 1` compile threads
/// lower units ahead under `policy`, three seeds first. Then calls `finishForExit` and checks what was done.
///
/// `budgetUnits` is the limit on held objects, each of which counts as one byte. `reach` and `quiet` are as
/// in `SpeculationOptions`. With `exitEarly` the exit comes up to 30 ms after the demander has started,
/// otherwise after its last demand. About 2 % of the speculative jobs that are not cancelled fail.
///
/// Speculative jobs must be given a cancel flag, and other jobs none. For each unit it checks how often it
/// was lowered, how often its speculative job failed and how often it was published. Without `exitEarly`, the
/// demanded units must be published. Two bounds are looser than what the scheduler promises: held objects may
/// exceed the budget by one unit for each compile thread, and entries into the speculative role are only
/// counted in total. That lowering stops at the exit is checked for 5 ms. The counts of lowerings, this last
/// check included, leave out cancelled jobs.
///
/// With `Refs` and a limited `reach`, each unit that a speculative job took must be within `reach` steps of a
/// seed or of a unit in the demander's list. After an early exit the list includes units that were never
/// demanded, so the check is weaker then. With a finite `quiet`, nothing checks that speculation did stop and
/// start again.
///
/// An early round leaks the scheduler, for the reason given at `exitRound`.
void speculativeRound(unsigned threads, unsigned budgetUnits, bool exitEarly, uint32_t seed,
                      eco::jit::SpeculatePolicy policy = eco::jit::SpeculatePolicy::Plan,
                      uint32_t reach = UINT32_MAX,
                      std::chrono::steady_clock::duration quiet = std::chrono::steady_clock::duration::max()) {
    constexpr uint32_t kSpecUnits = 3000;   // the units of this round, fewer than `kUnits`
    auto *slots = new std::vector<std::atomic<uint64_t>>(kSpecUnits);
    auto *lowered = new std::vector<std::atomic<uint32_t>>(kSpecUnits);
    auto *specFailedUnits = new std::vector<std::atomic<uint32_t>>(kSpecUnits);
    auto *published = new std::vector<std::atomic<uint32_t>>(kSpecUnits);
    auto *speculated = new std::vector<std::atomic<uint32_t>>(kSpecUnits);
    auto *roles = new std::atomic<uint32_t>(0);
    eco::jit::SpeculationOptions spec;
    spec.policy = policy;
    spec.speculativeThreads = threads - 1;
    spec.heldBytes = budgetUnits;
    spec.reach = reach;
    spec.quiet = quiet;
    spec.enterSpeculativeRole = [roles] { ++*roles; };
    // Returns a random reference graph in which each unit refers to at most 6. It depends only on
    // `seed`, so the check of `reach` below can build the same graph again.
    auto graph = [seed, kSpecUnits] {
        std::mt19937 rng(seed * 31 + 7);
        std::vector<std::vector<uint32_t>> g(kSpecUnits);
        for (auto &r : g) {
            for (unsigned k = rng() % 7; k > 0; --k) r.push_back(rng() % kSpecUnits);
            std::sort(r.begin(), r.end());
            r.erase(std::unique(r.begin(), r.end()), r.end());
        }
        return g;
    };
    spec.buildRefs = [graph](const std::atomic<bool> &) { return graph(); };
    auto *s = new UnitScheduler(
        kSpecUnits, threads, eco::jit::kCompileThreadStackBytes, {},
        [=](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *cancel) {
            thread_local std::mt19937 rng(seed * 7919 + u);
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 51));
            if (why == LowerReason::Speculative) {
                ++(*speculated)[u];
                if (!cancel) fail("a speculative job without a cancellation flag", u);
                if (cancel->load(std::memory_order_relaxed))
                    return LowerOutcome{LowerResult::Cancelled, 0};
                if (rng() % 100 < 2) {
                    ++(*specFailedUnits)[u];
                    ++(*lowered)[u];
                    return LowerOutcome{LowerResult::Failed, 0};
                }
            } else if (cancel) {
                fail("a demand job with a cancellation flag", u);
            }
            ++(*lowered)[u];
            return LowerOutcome{LowerResult::Lowered, 1};
        },
        [=](uint32_t u, uint32_t) {
            (*slots)[u].store(u + 1, std::memory_order_release);
            ++(*published)[u];
            return true;
        },
        spec);
    s->setAfterExitHandler([](const char *) {
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    });
    std::vector<uint32_t> seeds{kSpecUnits - 1, 17, kSpecUnits / 2};
    s->seedSpeculation(seeds);
    s->markMainStarted();
    std::vector<uint32_t> order(kSpecUnits);
    for (uint32_t u = 0; u < kSpecUnits; ++u) order[u] = u;
    std::shuffle(order.begin(), order.end(), std::mt19937(seed));
    order.resize(kSpecUnits / 3);
    auto *done = new std::atomic<bool>(false);
    std::thread demander([s, slots, order, done] {
        for (uint32_t u : order) {
            s->demand(u, u);
            if ((*slots)[u].load(std::memory_order_acquire) != u + 1) fail("stale slot (spec)", u);
        }
        done->store(true);
    });
    if (exitEarly) {
        demander.detach();
        std::this_thread::sleep_for(std::chrono::microseconds(std::mt19937(seed)() % 30000));
    } else {
        demander.join();
    }
    s->finishForExit();
    const eco::jit::LazyTotals t = s->totals();
    for (uint32_t u = 0; u < kSpecUnits; ++u) {
        const uint32_t n = (*lowered)[u].load(), f = (*specFailedUnits)[u].load();
        if (n > 1 + f) fail("a unit was lowered twice", u);
        if (f > 1) fail("a unit's speculation failed twice", u);
        if ((*published)[u].load() > 1) fail("a unit was published twice", u);
        if (s->state(u) == UnitState::Published && (*published)[u].load() != 1)
            fail("a published unit was not published by Publish", u);
    }
    if (!exitEarly)
        for (uint32_t u : order)
            if (s->state(u) != UnitState::Published) fail("a demanded unit is not published", u);
    if (t.specUsed > t.specLowered) fail("more speculative units used than lowered", t.specUsed);
    if (t.heldPeakBytes > budgetUnits + threads) fail("the held budget was exceeded", (uint32_t)t.heldPeakBytes);
    if (roles->load() > threads - 1) fail("a thread entered the speculative role twice", roles->load());
    // `dist` is the number of steps from the nearest starting point, up to `reach`.
    if (policy == eco::jit::SpeculatePolicy::Refs && reach != UINT32_MAX) {
        const auto g = graph();
        std::vector<uint32_t> dist(kSpecUnits, UINT32_MAX);
        std::vector<uint32_t> frontier;
        for (uint32_t u : order) dist[u] = 0, frontier.push_back(u);
        for (uint32_t u : seeds) dist[u] = 0, frontier.push_back(u);
        for (uint32_t d = 1; d <= reach && !frontier.empty(); ++d) {
            std::vector<uint32_t> next;
            for (uint32_t x : frontier)
                for (uint32_t y : g[x])
                    if (dist[y] == UINT32_MAX) dist[y] = d, next.push_back(y);
            frontier.swap(next);
        }
        for (uint32_t u = 0; u < kSpecUnits; ++u)
            if ((*speculated)[u].load() && dist[u] == UINT32_MAX) fail("a unit beyond reach was speculated", u);
    }
    uint64_t sum = 0;
    for (uint32_t u = 0; u < kSpecUnits; ++u) sum += (*lowered)[u].load();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    uint64_t sum2 = 0;
    for (uint32_t u = 0; u < kSpecUnits; ++u) sum2 += (*lowered)[u].load();
    if (sum != sum2) fail("a unit was lowered after finishForExit", (uint32_t)sum2);
    s->finishForExit();
    if (!exitEarly) delete s;   // joins the threads
}

/// Demands a random third of the units while hot units are lowered again at tier 1, then calls
/// `finishForExit` and checks what tiering did.
///
/// `threads` is the number of compile threads and `S` how many of them speculate, under the `Plan` policy.
/// `tierThreadCount` gives the number of tier threads, k, and if that is 0 a speculative thread does the tier
/// work, which is the fallback. A round with neither returns at once.
///
/// A monitor thread asks for random units to be tiered, most of them not published or already chosen. With
/// `forced`, an eligible unit is also queued when it is published, unless the exit has begun. One published
/// before main is queued at the start of main instead. One unit in 97 is not eligible. A tier-1 lowering
/// sleeps 0-200 us and gives up on 2 % of the units. Speculative and tier jobs are both admitted against one
/// fake memory, and each job checks that no more run at once than it allows.
///
/// With `exitEarly` the exit comes up to 30 ms after the threads have started. Otherwise it comes after the
/// last demand and after `waitTierIdle` has found no tier work left, and then each queued unit must have been
/// published or abandoned. The monitor is stopped before the exit in both cases. An early round leaks the
/// scheduler, for the reason given at `exitRound`.
///
/// `profiled` adds what a run profile does: at a random time a thread calls `profileJoined(true)`, which
/// allows the split facts to be built before any unit is hot, and the monitor makes about half its requests
/// with `lowBar`, which go to a second queue. The split facts are what `prepare` builds and `lower` needs.
/// Here nothing is built, and they count as ready when `prepare` has returned.
///
/// `parked` makes the program's module load on a `LoadLatch` that takes up to 4 ms. `prepare` must not be
/// called before that load has ended. Until the split facts are ready, jobs call `lookup`, which finds about
/// half its units and defers the others. Before the exit, a deferred unit is parked. It is queued again when
/// the facts are ready, unless the exit comes first. Nothing checks that a unit was parked during the round.
void tierRound(unsigned threads, unsigned S, bool forced, bool exitEarly, uint32_t seed, bool profiled = false,
               bool parked = false) {
    using eco::jit::TierLowerResult;
    using eco::jit::TierState;
    constexpr uint32_t n = kUnits;
    const unsigned k = eco::jit::tierThreadCount(threads, S, threads + 2);
    const bool fallback = k == 0 && S >= 1;
    if (k == 0 && !fallback) return;
    auto *slots = new std::vector<std::atomic<uint64_t>>(n);
    auto *tierLowered = new std::vector<std::atomic<uint32_t>>(n);
    auto *tierPublished = new std::vector<std::atomic<uint32_t>>(n);
    auto *background = new std::atomic<int>(0);     // speculative and tier jobs asleep in a callback
    auto *afterExit = new std::atomic<bool>(false);
    auto *prepares = new std::atomic<uint32_t>(0);
    auto *roles = new std::atomic<uint32_t>(0);
    constexpr int kMemoryJobs = 3;                  // the background jobs that fit in the fake memory
    eco::jit::SpeculationOptions spec;
    spec.policy = S ? eco::jit::SpeculatePolicy::Plan : eco::jit::SpeculatePolicy::Off;
    spec.speculativeThreads = S;
    spec.heldBytes = 64;
    spec.admit = [=](unsigned running) { return (int)running < kMemoryJobs; };
    eco::jit::TierOptions tier;
    tier.policy = eco::jit::TierPolicy::On;
    tier.threads = k;
    tier.fallback = fallback;
    tier.eligible.assign(n, 1);
    for (uint32_t u = 0; u < n; u += 97) tier.eligible[u] = 0;
    tier.forced = forced;
    tier.admit = [=](unsigned running, uint64_t) { return (int)running < kMemoryJobs; };
    tier.enterTierRole = [=] { ++*roles; };
    tier.prepare = [=](const std::atomic<bool> &) {
        ++*prepares;
        std::this_thread::sleep_for(std::chrono::microseconds(300));
        return true;
    };
    eco::jit::LoadLatch *latch = nullptr;
    if (parked) {
        latch = new eco::jit::LoadLatch();
        eco::jit::LoadLatch::Work work;
        const auto loadSleep = std::chrono::microseconds(std::mt19937(seed * 13)() % 4000);
        work.run = [loadSleep] {
            std::this_thread::sleep_for(loadSleep);
            return std::string();
        };
        latch->start(std::move(work));
        tier.moduleReady = [latch] { return latch->done(); };
        tier.prepare = [=](const std::atomic<bool> &) {
            ++*prepares;
            if (!latch->done()) fail("prepare before the module was there", 0);
            std::string why;
            if (!latch->wait(why)) fail("the module load failed", 0);
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            return true;
        };
        tier.lookup = [=](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *cancel) {
            if (afterExit->load()) fail("a tier lookup ran after finishForExit", u);
            const int t = UnitScheduler::currentThreadNumber();
            if (fallback ? (t < 1 || t > (int)S) : (t < (int)S + 1 || t > (int)(S + k)))
                fail("a tier lookup ran on a thread without the tier role", u);
            if (background->fetch_add(1) + 1 > kMemoryJobs) fail("memory admission was overcommitted (lookup)", u);
            thread_local std::mt19937 rng(seed * 31337 + u);
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 51));
            background->fetch_sub(1);
            if (cancel && cancel->load(std::memory_order_relaxed)) return TierLowerResult::Cancelled;
            if (rng() % 2) return TierLowerResult::Deferred;
            if (++(*tierLowered)[u] != 1) fail("a unit was tier-lowered twice (lookup)", u);
            return TierLowerResult::Lowered;
        };
    }
    tier.lower = [=](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *cancel) {
        if (afterExit->load()) fail("a tier job ran after finishForExit", u);
        const int t = UnitScheduler::currentThreadNumber();
        if (fallback ? (t < 1 || t > (int)S) : (t < (int)S + 1 || t > (int)(S + k)))
            fail("a tier job ran on a thread without the tier role", u);
        if (prepares->load() != 1) fail("a tier job ran before prepare", u);
        if (background->fetch_add(1) + 1 > kMemoryJobs) fail("memory admission was overcommitted", u);
        thread_local std::mt19937 rng(seed * 104729 + u);
        std::this_thread::sleep_for(std::chrono::microseconds(rng() % 201));
        background->fetch_sub(1);
        if (cancel && cancel->load(std::memory_order_relaxed)) return TierLowerResult::Cancelled;
        if (rng() % 100 < 2) return TierLowerResult::Abandoned;
        if (++(*tierLowered)[u] != 1) fail("a unit was tier-lowered twice", u);
        return TierLowerResult::Lowered;
    };
    tier.publish = [=](uint32_t u) {
        if (afterExit->load()) fail("a tier link ran after finishForExit", u);
        if (UnitScheduler::currentThreadNumber() != 0) fail("a tier link ran off thread 0", u);
        if ((*tierLowered)[u].load() != 1) fail("a tier link without a lowered object", u);
        if (++(*tierPublished)[u] != 1) fail("a unit was tier-published twice", u);
        if ((*slots)[u].load(std::memory_order_acquire) != u + 1) fail("a tier link before tier 0", u);
        (*slots)[u].store(u + 1 + kUnits, std::memory_order_release);
        return true;
    };
    auto *s = new UnitScheduler(
        n, threads, eco::jit::kCompileThreadStackBytes, {},
        [=](uint32_t u, uint32_t, LowerReason why, const std::atomic<bool> *cancel) {
            thread_local std::mt19937 rng(seed * 7919 + u);
            const bool speculative = why == LowerReason::Speculative;
            if (speculative && background->fetch_add(1) + 1 > kMemoryJobs)
                fail("memory admission was overcommitted (speculation)", u);
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 51));
            if (speculative) background->fetch_sub(1);
            if (speculative && cancel && cancel->load(std::memory_order_relaxed))
                return LowerOutcome{LowerResult::Cancelled, 0};
            return LowerOutcome{LowerResult::Lowered, 1};
        },
        [=](uint32_t u, uint32_t) {
            (*slots)[u].store(u + 1, std::memory_order_release);
            return true;
        },
        spec, tier);
    s->setAfterExitHandler([](const char *) {
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    });
    // Units published before main, which forced mode queues at `markMainStarted`.
    for (uint32_t u = 1; u < 20; ++u) s->demand(u, u);
    s->markMainStarted();
    std::vector<uint32_t> order(n);
    for (uint32_t u = 0; u < n; ++u) order[u] = u;
    std::shuffle(order.begin(), order.end(), std::mt19937(seed));
    order.resize(n / 3);
    auto *stop = new std::atomic<bool>(false);
    std::thread demander([s, slots, order] {
        for (uint32_t u : order) {
            s->demand(u, u);
            const uint64_t v = (*slots)[u].load(std::memory_order_acquire);
            if (v != u + 1 && v != u + 1 + kUnits) fail("stale slot (tier)", u);
        }
    });
    std::thread joiner([s, seed, profiled] {
        if (!profiled) return;
        std::this_thread::sleep_for(std::chrono::microseconds(std::mt19937(seed * 31)() % 5000));
        s->profileJoined(true);
    });
    std::thread monitor([s, stop, seed, forced, profiled] {
        std::mt19937 rng(seed ^ 0x9e3779b9u);
        while (!stop->load()) {
            for (int i = 0; i < 64; ++i) {
                const uint32_t u = rng() % n;
                const bool queued = s->requestTierUp(u, profiled && (rng() & 1));
                if (queued && forced && s->state(u) != UnitState::Published)
                    fail("a request queued an unpublished unit", u);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
    if (exitEarly) {
        demander.detach();
        std::this_thread::sleep_for(std::chrono::microseconds(std::mt19937(seed)() % 30000));
    } else {
        demander.join();
        if (!s->waitTierIdle(std::chrono::seconds(120))) fail("waitTierIdle reached its limit", 0);
    }
    stop->store(true);
    monitor.join();
    joiner.join();
    if (!exitEarly) {
        // The monitor may have queued more after the first wait. Now nothing makes requests.
        if (!s->waitTierIdle(std::chrono::seconds(120))) fail("waitTierIdle reached its limit", 1);
        for (uint32_t u = 0; u < n; ++u) {
            const TierState st = s->tierState(u);
            if (st == TierState::Queued || st == TierState::Lowering || st == TierState::Linking)
                fail("tier work left after waitTierIdle", u);
        }
    }
    s->finishForExit();
    afterExit->store(true);
    if (UnitScheduler::tierWorkInFlightForTest() != 0) fail("tier work in flight after finishForExit", 0);
    const eco::jit::LazyTotals t = s->totals();
    uint32_t hot = 0;
    for (uint32_t u = 0; u < n; ++u) {
        const TierState st = s->tierState(u);
        if (st == TierState::Lowering || st == TierState::Linking) fail("a tier job outlived the exit", u);
        if (!tier.eligible[u] && st != TierState::Ineligible) fail("an ineligible unit changed state", u);
        if (st == TierState::Hot) {
            ++hot;
            if ((*slots)[u].load(std::memory_order_acquire) != u + 1 + kUnits)
                fail("a hot unit's slot does not hold the tier value", u);
            if ((*tierPublished)[u].load() != 1) fail("a hot unit was not published once", u);
        } else if ((*tierPublished)[u].load() != 0) {
            fail("a unit that is not hot was tier-published", u);
        }
        if (st != TierState::Cold && st != TierState::Ineligible && s->state(u) != UnitState::Published)
            fail("a unit left Cold without being published", u);
    }
    if (hot != t.tierPublished) fail("tierPublished disagrees with the Hot units", t.tierPublished);
    if (t.tierPublished + t.tierAbandoned + t.tierCancelled > t.tierQueued)
        fail("more tier outcomes than queued units", t.tierQueued);
    if (!exitEarly && t.tierPublished + t.tierAbandoned != t.tierQueued)
        fail("a drained round left a queued unit without an outcome", t.tierQueued);
    if (!exitEarly && forced && t.tierQueued == 0) fail("forced mode queued nothing", 0);
    if (prepares->load() > 1) fail("prepare ran twice", prepares->load());
    if (roles->load() > k) fail("more threads entered the tier role than k", roles->load());
    if (S == 0 && roles->load() != 0) fail("a tier thread entered the role without speculation", roles->load());
    if (parked && !exitEarly && t.tierParked > 0 && t.tierParkedMaxNs == 0) fail("parked time not counted", 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));   // a tier job that begins now calls `fail`
    s->finishForExit();
    if (latch)
        latch->stopForExit();
    if (!exitEarly) {
        delete s;
        delete latch;
    }
}

/// Requests the entries of random loops, and tier 1 for random units, for up to 30 ms, then calls
/// `finishForExit` and checks what became of each loop.
///
/// Each unit has four loops, each with a number, its site. There is no speculation. Lowering an entry sleeps
/// 0-200 us, fails for 2 % and may be cancelled. Linking arms the entry, or refuses it at every fifth site.
/// Units are lowered at no cost at both tiers. Only 200 are published, and entries are requested for the
/// others too, because the scheduler does not test the unit's state.
///
/// The callbacks check that a site is lowered successfully at most once and linked at most once, after its
/// lowering and on thread 0, that `droppedEntry` is told of it at most once, and that no tier-1 lowering or
/// link of a unit or entry begins in the 5 ms after `finishForExit`. At the end a site must be `Armed` or
/// `Refused` exactly if it was linked, and the totals of those two states must match. Which thread lowers an
/// entry is not checked.
///
/// Unless `exitEarly` is set, `waitTierIdle` comes before the exit, and then each queued site must be armed,
/// refused or failed. The requesting threads end before the exit in both cases. An early round leaks the
/// scheduler, though no call of `demand` is blocked in it.
void entryRound(unsigned threads, bool exitEarly, uint32_t seed) {
    using eco::jit::EntryState;
    using eco::jit::TierLowerResult;
    constexpr uint32_t n = 2000, sites = 4 * n;
    const unsigned k = eco::jit::tierThreadCount(threads, 0, threads + 2);
    if (k == 0) return;
    auto *lowered = new std::vector<std::atomic<uint32_t>>(sites);
    auto *linked = new std::vector<std::atomic<uint32_t>>(sites);
    auto *dropped = new std::vector<std::atomic<uint32_t>>(sites);
    auto *afterExit = new std::atomic<bool>(false);
    eco::jit::TierOptions tier;
    tier.policy = eco::jit::TierPolicy::On;
    tier.threads = k;
    tier.eligible.assign(n, 1);
    tier.prepare = [](const std::atomic<bool> &) { return true; };
    tier.lower = [=](uint32_t u, std::chrono::steady_clock::time_point, const std::atomic<bool> *) {
        if (afterExit->load()) fail("a tier job ran after finishForExit", u);
        return TierLowerResult::Lowered;
    };
    tier.publish = [=](uint32_t u) {
        if (afterExit->load()) fail("a tier link ran after finishForExit", u);
        return true;
    };
    tier.entrySites = sites;
    tier.lowerEntry = [=](uint32_t, uint32_t site, std::chrono::steady_clock::time_point,
                          const std::atomic<bool> *cancel) {
        if (afterExit->load()) fail("an entry job ran after finishForExit", site);
        thread_local std::mt19937 rng(seed * 31337 + site);
        std::this_thread::sleep_for(std::chrono::microseconds(rng() % 201));
        if (cancel && cancel->load(std::memory_order_relaxed)) return TierLowerResult::Cancelled;
        if (rng() % 100 < 2) return TierLowerResult::Abandoned;
        if (++(*lowered)[site] != 1) fail("an entry was lowered twice", site);
        return TierLowerResult::Lowered;
    };
    tier.publishEntry = [=](uint32_t, uint32_t site) {
        if (afterExit->load()) fail("an entry link ran after finishForExit", site);
        if (UnitScheduler::currentThreadNumber() != 0) fail("an entry link ran off thread 0", site);
        if ((*lowered)[site].load() != 1) fail("an entry link without a lowered object", site);
        if (++(*linked)[site] != 1) fail("an entry was linked twice", site);
        return site % 5 == 0 ? EntryState::Refused : EntryState::Armed;
    };
    tier.droppedEntry = [=](uint32_t, uint32_t site, EntryState) {
        if (++(*dropped)[site] != 1) fail("an entry was dropped twice", site);
    };
    auto *s = new UnitScheduler(
        n, threads, eco::jit::kCompileThreadStackBytes, {},
        [](uint32_t, uint32_t, LowerReason, const std::atomic<bool> *) { return LowerOutcome{LowerResult::Lowered, 1}; },
        [](uint32_t, uint32_t) { return true; }, {}, tier);
    s->setAfterExitHandler([](const char *) {
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    });
    for (uint32_t u = 0; u < 200; ++u) s->demand(u, u);
    s->markMainStarted();
    auto *stop = new std::atomic<bool>(false);
    std::thread requester([s, stop, seed] {
        std::mt19937 rng(seed ^ 0x51ed27u);
        while (!stop->load()) {
            for (int i = 0; i < 64; ++i) {
                const uint32_t site = rng() % sites;
                s->requestLoopEntry(site / 4, site);
            }
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
    std::thread monitor([s, stop, seed] {
        std::mt19937 rng(seed ^ 0x9e3779b9u);
        while (!stop->load()) {
            for (int i = 0; i < 16; ++i) s->requestTierUp(rng() % 200);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });
    std::this_thread::sleep_for(std::chrono::microseconds(std::mt19937(seed)() % 30000));
    stop->store(true);
    requester.join();
    monitor.join();
    if (!exitEarly && !s->waitTierIdle(std::chrono::seconds(120))) fail("waitTierIdle reached its limit", 2);
    s->finishForExit();
    afterExit->store(true);
    if (UnitScheduler::tierWorkInFlightForTest() != 0) fail("entry work in flight after finishForExit", 0);
    const eco::jit::LazyTotals t = s->totals();
    uint32_t armed = 0, refused = 0;
    for (uint32_t site = 0; site < sites; ++site) {
        const EntryState st = s->entryState(site);
        if (st == EntryState::Lowering || st == EntryState::Linking) fail("an entry job outlived the exit", site);
        if (!exitEarly && st == EntryState::Queued) fail("an entry left queued after waitTierIdle", site);
        armed += st == EntryState::Armed;
        refused += st == EntryState::Refused;
        if ((st == EntryState::Armed || st == EntryState::Refused) != ((*linked)[site].load() == 1))
            fail("an entry's state disagrees with its link", site);
    }
    if (armed != t.tierLoopArmed || refused != t.tierLoopRefused) fail("the entry totals disagree", armed);
    if (!exitEarly && t.tierLoopArmed + t.tierLoopRefused + t.tierLoopFailed != t.tierLoopQueued)
        fail("a drained round left a queued entry without an outcome", t.tierLoopQueued);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!exitEarly) delete s;
}

}  // namespace

/// Starts a load that sleeps 0-200 us and writes a plain value, and lets `waiters` threads wait for it, each
/// from a random moment on. A wait that succeeds must see the value, and because it is not atomic,
/// ThreadSanitizer would report a latch that did not order the write before the read.
///
/// `hold` says what the load waits for. `mainStarted` is called in each round, before any exit, so an exit
/// before `mainStarted` is not tested. With `exitEarly`, or if the load is held until exit, `stopForExit` is
/// called after a further sleep of up to 400 us, and must not return while the load runs. Otherwise it is
/// called after the last wait.
///
/// At the end the load must have run at most once, and not at all if it was held until exit. If it ran, all
/// waits must have succeeded, and if not, none. A wait that never ended would hang the round.
void latchRound(unsigned waiters, eco::jit::ModuleLoadHold hold, bool exitEarly, uint32_t seed) {
    std::mt19937 rng(seed);
    auto us = [&](unsigned hi) { return std::chrono::microseconds(rng() % (hi + 1)); };
    int module = 0;                         // written by the load, without a lock
    std::atomic<int> runs{0}, ended{0};
    const auto loadSleep = us(200);
    auto latch = std::make_unique<eco::jit::LoadLatch>();
    eco::jit::LoadLatch::Work work;
    work.hold = hold;
    work.run = [&] {
        runs.fetch_add(1);
        std::this_thread::sleep_for(loadSleep);
        module = 42;
        ended.fetch_add(1);
        return std::string();
    };
    latch->start(std::move(work));
    std::atomic<int> ok{0}, refused{0};
    std::vector<std::thread> ts;
    for (unsigned i = 0; i < waiters; ++i) {
        const auto before = us(300);
        ts.emplace_back([&, before] {
            std::this_thread::sleep_for(before);
            std::string why;
            if (latch->wait(why)) {
                if (module != 42)
                    fail("a wait returned before the load's write", 0);
                ok.fetch_add(1);
            } else {
                refused.fetch_add(1);
            }
        });
    }
    const auto mainAt = us(300), exitAt = us(400);
    std::this_thread::sleep_for(mainAt);
    latch->mainStarted();
    if (exitEarly || hold == eco::jit::ModuleLoadHold::UntilExit) {
        std::this_thread::sleep_for(exitAt);
        latch->stopForExit();
        if (runs.load() != ended.load())
            fail("the exit returned while the load ran", 0);
    }
    for (auto &t : ts)
        t.join();
    latch->stopForExit();
    if (runs.load() > 1)
        fail("the load ran twice", 0);
    if (hold == eco::jit::ModuleLoadHold::UntilExit && runs.load() != 0)
        fail("a load held until exit ran", 0);
    if ((unsigned)(ok.load() + refused.load()) != waiters)
        fail("a wait did not end", 0);
    if (runs.load() == 1 ? refused.load() != 0 : ok.load() != 0)
        fail("waits disagree with the load", 0);
    latch.reset();
}

/// Runs the rounds one after another, each with a seed of its own, prints "ok" and ends with status 0. The
/// arguments are not read. A check that fails ends the process earlier, in `fail`.
int main() {
    uint32_t seed = 1;
    for (unsigned threads : {1u, 2u, 8u}) {
        demandRound(threads, seed++);
        for (int k = 0; k < 3; ++k) exitRound(threads, seed++);
    }
    for (unsigned threads : {2u, 3u, 8u})
        for (unsigned budget : {1u, 4u})
            for (bool early : {false, true})
                speculativeRound(threads, budget, early, seed++);
    for (unsigned threads : {2u, 3u, 8u})
        for (bool early : {false, true})
            speculativeRound(threads, 4, early, seed++, eco::jit::SpeculatePolicy::Refs);
    // Bounded speculation: `Refs` with a reach of 1 or 2, and `Plan`, both with a quiet window short
    // enough that speculation can stop between two first calls.
    using namespace std::chrono_literals;
    for (unsigned threads : {2u, 3u, 8u})
        for (bool early : {false, true}) {
            speculativeRound(threads, 4, early, seed++, eco::jit::SpeculatePolicy::Refs, 1 + threads % 2, 200us);
            speculativeRound(threads, 4, early, seed++, eco::jit::SpeculatePolicy::Plan, UINT32_MAX, 100us);
        }
    // Tier rounds in which only the monitor queues units, and forced ones.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u, 3u}) {
            if (S >= threads) continue;
            for (bool forced : {false, true})
                for (bool early : {false, true})
                    tierRound(threads, S, forced, early, seed++);
        }
    // Tier rounds with a run profile.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u}) {
            if (S >= threads) continue;
            for (bool early : {false, true})
                tierRound(threads, S, false, early, seed++, true);
        }
    // Tier rounds in which the module loads in the background.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u}) {
            if (S >= threads) continue;
            for (bool forced : {false, true})
                for (bool early : {false, true})
                    for (int k = 0; k < 2; ++k)
                        tierRound(threads, S, forced, early, seed++, false, true);
        }
    for (unsigned threads : {1u, 2u, 8u})
        for (uint32_t parts : {1u, 30u, 200u})
            partsRound(threads, parts, seed++);
    for (unsigned threads : {2u, 4u, 8u})
        for (bool early : {false, true})
            entryRound(threads, early, seed++);
    for (unsigned waiters : {1u, 4u, 8u})
        for (auto hold : {eco::jit::ModuleLoadHold::None, eco::jit::ModuleLoadHold::UntilMain,
                          eco::jit::ModuleLoadHold::UntilExit})
            for (bool early : {false, true})
                for (int k = 0; k < 4; ++k)
                    latchRound(waiters, hold, early, seed++);
    std::printf("ok\n");
    std::fflush(stdout);
    std::_Exit(0);   // no cleanup: threads of the early-exit rounds may still be alive
}
