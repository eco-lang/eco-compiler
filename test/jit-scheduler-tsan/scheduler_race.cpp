// The lazy JIT's scheduler under ThreadSanitizer (plans/eco-run-jit-05-lazy-engine.md, step 8.2;
// speculation: plans/eco-run-jit-06-speculative-lowering.md, step 3).
//
// 10,000 units are made by a fake `Lower` that sleeps 0-50 us and a fake `Publish` that writes
// the unit's slot with a release store, as the engine publishes a unit. A demanding thread asks
// for units in a random order and reads each slot with an acquire load after `demand` returns: it
// must hold the unit's body value. Rounds run with 1, 2 and 8 compile threads; exit rounds call
// `finishForExit` from another thread at a random point and check that nothing is made
// afterwards. Speculative rounds (2, 3 and 8 threads, policy plan, a held budget of 1 or 4 units,
// seeds) fail 2 % of speculative lowerings and honour the cancellation flag; they check that a
// unit is lowered at most once, or twice when its speculative lowering failed, that every
// demanded unit is published, and that the held-byte totals stay consistent. Bounded rounds
// (bounded speculation) add a reach of 1 or 2 under refs, checked against the graph, and a
// quiet window of 100-200 us, so speculation goes quiet and is re-armed by first calls many
// times; every round checks that a thread enters the speculative role at most once.
//
// Tier rounds (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106): threads in {2, 4, 8},
// speculative threads in {0, 1, 3} where they fit, k from `tierThreadCount`. A fake tier `lower`
// sleeps 0-200 us and fails 2 %; the fake tier `publish` writes a second value into the slot with
// a release store. A monitor thread calls `requestTierUp` on random units, or forced mode is on.
// Each round checks that no unit is tier-lowered or tier-published twice, that tier jobs run only
// on tier-role threads (or the speculative thread under the fallback) and tier links only on
// thread 0, that a Hot unit's slot holds the tier value, that the two admissions never admit
// more background jobs than the fake memory allows, that `waitTierIdle` ends with nothing queued,
// and that nothing tier-related runs after `finishForExit`. Entry rounds (HEAP_108): see
// `entryRound`. Parts rounds (plans/eco-run-tiering-12-lazy-cached-startup.md, B1): see
// `partsRound`. Latch rounds (tiering 12, A5): see `latchRound`. Prints "ok".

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

constexpr uint32_t kUnits = 10000;

[[noreturn]] void fail(const char *what, uint32_t u) {
    std::fprintf(stderr, "FAIL: %s (unit %u)\n", what, u);
    std::exit(1);
}

// One round: every unit demanded once (in a random order), with `threads` compile threads.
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
    // A second demander overlaps the first on a tenth of the units.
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

// A parts round (tiering 12, B1): unit 0 (the data unit) runs `parts` parts before main through
// runPartsBeforeMain; each part writes its own plain (non-atomic) result, which the caller reads
// once the call returned, as the data unit assembles its slices; then the start-up units run and
// the rest are demanded after main.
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

// An exit round: units demanded until another thread calls finishForExit at a random point.
// After it returns, nothing is in flight and nothing more is made. The scheduler is leaked on
// purpose: a demand that raced with the exit blocks for ever, as in a process that is exiting.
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
    // A demand that races with the exit blocks for ever, as in a process that is exiting.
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
    s->finishForExit();   // idempotent
}

// A speculative round: `threads` compile threads, policy plan, a held budget of `budgetUnits`
// units (each held unit counts one byte), the units of `seeds` first. A demander asks for a
// random third of the units in a random order while speculation runs; then `finishForExit` is
// called from another thread at a random point (some rounds: after every demand).
void speculativeRound(unsigned threads, unsigned budgetUnits, bool exitEarly, uint32_t seed,
                      eco::jit::SpeculatePolicy policy = eco::jit::SpeculatePolicy::Plan,
                      uint32_t reach = UINT32_MAX,
                      std::chrono::steady_clock::duration quiet = std::chrono::steady_clock::duration::max()) {
    constexpr uint32_t kSpecUnits = 3000;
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
    // Refs: a seeded random graph, each unit referring to up to 6 others.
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
    // Bounded reach: every unit lowered ahead (seeds apart) is within `reach` reference steps of
    // a demanded unit or a seed.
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
    // After the exit nothing more is lowered.
    uint64_t sum = 0;
    for (uint32_t u = 0; u < kSpecUnits; ++u) sum += (*lowered)[u].load();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    uint64_t sum2 = 0;
    for (uint32_t u = 0; u < kSpecUnits; ++u) sum2 += (*lowered)[u].load();
    if (sum != sum2) fail("a unit was lowered after finishForExit", (uint32_t)sum2);
    s->finishForExit();   // idempotent
    if (!exitEarly) delete s;   // joins the threads (an early-exit round leaks it: its demander may block)
}

// One tier round (HEAP_106).
// `profiled` (plans/jit-runtime-opt-02-cached-profiles.md, JitRunProfile): a joiner thread calls
// `profileJoined(true)` (the run profile's join, early facts) at a random time while the monitor asks
// for half its units at the low bar (the second queue class).
// `parked` (U21, the warm-run tier stall): the module loads on a LoadLatch at a random time;
// `moduleReady` asks the latch, `prepare` must find it ended (and waits on it), and until the facts
// are prepared jobs run `lookup`, which finds half its units (an object, as `lower`'s) and defers the
// others, which are parked and lowered once the facts are prepared.
void tierRound(unsigned threads, unsigned S, bool forced, bool exitEarly, uint32_t seed, bool profiled = false,
               bool parked = false) {
    using eco::jit::TierLowerResult;
    using eco::jit::TierState;
    constexpr uint32_t n = kUnits;
    const unsigned k = eco::jit::tierThreadCount(threads, S, threads + 2);
    const bool fallback = k == 0 && S >= 1;
    if (k == 0 && !fallback) return;   // nothing to tier with
    auto *slots = new std::vector<std::atomic<uint64_t>>(n);
    auto *tierLowered = new std::vector<std::atomic<uint32_t>>(n);
    auto *tierPublished = new std::vector<std::atomic<uint32_t>>(n);
    auto *background = new std::atomic<int>(0);     // speculative and tier jobs running
    auto *afterExit = new std::atomic<bool>(false);
    auto *prepares = new std::atomic<uint32_t>(0);
    auto *roles = new std::atomic<uint32_t>(0);
    constexpr int kMemoryJobs = 3;                  // the fake memory: at most this many at once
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
    // A few units are published before main: forced mode queues them at markMainStarted.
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
    // The monitor: random units, published or not; most requests are refused.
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
        // the monitor may have queued more after the wait: drain once more, with no requester left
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
    std::this_thread::sleep_for(std::chrono::milliseconds(5));   // anything running now fails above
    s->finishForExit();   // idempotent
    if (latch)
        latch->stopForExit();
    if (!exitEarly) {
        delete s;
        delete latch;   // joins its thread
    }
}

// Entry rounds (plans/eco-run-tiering-11-lazy-loop-entries.md, HEAP_108): as a tier round, with
// entry jobs beside the unit jobs. A requester thread asks for random entry sites (as the monitor
// forwards seen requests) while a monitor asks for random units. The fake `lowerEntry` sleeps
// 0-200 us, fails 2 % and honours the cancellation flag; the fake `publishEntry` (thread 0 only)
// arms or refuses. Each round checks that no site is lowered or linked twice, links only on
// thread 0 and only after its lowering, that `droppedEntry` is told of each site at most once,
// that the entry totals add up to what was queued after a drain, and that nothing runs after
// `finishForExit`.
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

// One latch round (A5, the background module load): a load that sleeps 0-200 us writes a plain
// value (the "module") and opens the latch; `waiters` threads wait at random points and read the
// value after a successful wait (TSan: the latch orders the write before the reads). Holds: none,
// until main (opened at a random point), until exit (never runs). With `exitEarly` the exit
// (`stopForExit`) comes at a random point: a load not started never runs, a load in progress
// ends before the exit returns, and every wait ends.
void latchRound(unsigned waiters, eco::jit::ModuleLoadHold hold, bool exitEarly, uint32_t seed) {
    std::mt19937 rng(seed);
    auto us = [&](unsigned hi) { return std::chrono::microseconds(rng() % (hi + 1)); };
    int module = 0;                         // written by the load only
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
    latch.reset();   // joins
}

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
    // Bounded speculation: refs within reach 1 and 2, and every policy with a quiet window short
    // enough to go quiet and re-arm many times during a round.
    using namespace std::chrono_literals;
    for (unsigned threads : {2u, 3u, 8u})
        for (bool early : {false, true}) {
            speculativeRound(threads, 4, early, seed++, eco::jit::SpeculatePolicy::Refs, 1 + threads % 2, 200us);
            speculativeRound(threads, 4, early, seed++, eco::jit::SpeculatePolicy::Plan, UINT32_MAX, 100us);
        }
    // Tier rounds: sampled (the monitor requests) and forced, drained and with an early exit.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u, 3u}) {
            if (S >= threads) continue;
            for (bool forced : {false, true})
                for (bool early : {false, true})
                    tierRound(threads, S, forced, early, seed++);
        }
    // Run-profile tier rounds (jit-runtime-opt 02): the join and low-bar requests beside them.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u}) {
            if (S >= threads) continue;
            for (bool early : {false, true})
                tierRound(threads, S, false, early, seed++, true);
        }
    // Parked tier rounds (U21): the module loads in the background; lookups before the facts.
    for (unsigned threads : {2u, 4u, 8u})
        for (unsigned S : {0u, 1u}) {
            if (S >= threads) continue;
            for (bool forced : {false, true})
                for (bool early : {false, true})
                    for (int k = 0; k < 2; ++k)
                        tierRound(threads, S, forced, early, seed++, false, true);
        }
    // Parts rounds (tiering 12): the data unit's slices in parallel before main.
    for (unsigned threads : {1u, 2u, 8u})
        for (uint32_t parts : {1u, 30u, 200u})
            partsRound(threads, parts, seed++);
    // Entry rounds: entry jobs beside unit jobs, drained and with an early exit.
    for (unsigned threads : {2u, 4u, 8u})
        for (bool early : {false, true})
            entryRound(threads, early, seed++);
    // Latch rounds (tiering 12, A5).
    for (unsigned waiters : {1u, 4u, 8u})
        for (auto hold : {eco::jit::ModuleLoadHold::None, eco::jit::ModuleLoadHold::UntilMain,
                          eco::jit::ModuleLoadHold::UntilExit})
            for (bool early : {false, true})
                for (int k = 0; k < 4; ++k)
                    latchRound(waiters, hold, early, seed++);
    std::printf("ok\n");
    std::fflush(stdout);
    std::_Exit(0);   // detached demanders of the exit rounds may still be blocked
}
