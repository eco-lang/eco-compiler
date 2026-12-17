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
// times; every round checks that a thread enters the speculative role at most once. Prints "ok".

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

}  // namespace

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
    std::printf("ok\n");
    std::fflush(stdout);
    std::_Exit(0);   // detached demanders of the exit rounds may still be blocked
}
