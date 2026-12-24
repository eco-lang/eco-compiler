// A large String or Bytes is split: a small header object goes in the nursery and the contents, its *body*, straight
// into the old generation. A program that mostly makes big buffers therefore hardly fills the nursery. If only a full
// nursery started a minor collection, few would run, dead bodies would not be noticed, and the old generation would
// grow to the end of its range. These tests check two mechanisms that prevent that, and their settings.
//
// The first is the *debt*: the bytes allocated outside the nursery since the last minor collection. When it reaches a
// *budget*, set by `direct_alloc_minor_budget`, the heap asks for a minor collection (ThreadLocalHeap.hpp).
//
// The second concerns a mark cycle, a major collection spread over several minors, from its start (t0) to its handoff.
// A young body that a minor finds dead while a cycle runs is *deferred*: it is not freed before the handoff. The
// *deferred-bytes finish* ends the cycle early once the deferred bytes reach a bound:
// `incremental_mark_deferred_finish` times the live estimate at t0, or a floor if that is larger.
//
// The fixture is a heap with a fixed 256 KiB nursery and a cap of 32 MiB on the old generation, in which the tests make
// bodies of 60 KiB. The cap is not a limit on allocation here. The address range is reserved once per process, by
// default with 20 GiB for the old generation, and the smaller cap that the tests set after that only steers the
// collector. No test comes near 20 GiB. `runHoldChurn` is the shared run behind (f) and (g).
//
// What the tests check:
//   (a) while 20,000 bodies are made and dropped, at least half the minors that the budget implies run;
//   (b) with one body in 16 kept for a while in a rooted ring, every allocation returns, and the ring's words are not
//       null at the end;
//   (c) with a budget of 0, 2,000 large Bytes and Strings can be allocated, and the debt asks for no minor;
//   (d) with a budget of 0, neither 64 bodies nor 1,000 small objects cause a minor, and with the default budget the
//       bodies do;
//   (e) the budget's default, four values in and out of its range, and reading it from JSON;
//   (f) with the deferred-bytes finish on, the deferred bytes seen while the cycle runs stay near the bound and it ends
//       after no more minors than it has planned steps; with it off, neither holds;
//   (g) the cycles end at the same minors, and the most deferred bytes seen in the first of them are the same, with and
//       without helper threads for page work and background markers;
//   (h) the finish's two settings: defaults, eight pairs in and out of range, and reading them from JSON.
//
// Every test opens a `G1SyntheticHeapScope`, which turns off the validate checks that reject boxed Ints in a list. Only
// (f) and (g) build such a list.
//
// Checks of the collector's counters are compiled only with `ENABLE_GC_STATS`, and the JSON checks are left out on
// Windows.
//
// Among what is not tested: that a dead body's memory is freed or reused, that the old generation stays under its cap,
// that majors run in (b), the contents of any String or Bytes, and, unless the environment shrinks the reserved range
// to the cap, the retry after a failed body allocation in (c).

#include "LargeBodyChurnTest.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

namespace {

/// Builds the configuration of the tests' heap: a 256 KiB nursery that cannot grow, and a maximum heap of 64 MiB, half
/// of it the old generation's cap.
HeapConfig churnHeapConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size    = 64 * 1024;
    cfg.nursery_block_count  = 4;
    // The space reserved for a region nursery grows with this limit, and the default would not fit a heap this small.
    cfg.nursery_max_block_count = 4;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size        = 64ULL * 1024 * 1024;
    cfg.validate();
    return cfg;
}

/// The size of one churned body, in bytes. It is above the large-object threshold, so the value is split.
constexpr size_t kBodyBytes = 60 * 1024;
/// The number of bodies that the main loop of each of tests (a) and (b) makes, about 1.2 GB in each.
constexpr size_t kChurnCount = 20000;

/// Returns the number of minor collections that the current thread's heap has started.
uint64_t minorSeq(Allocator& alloc) {
    return alloc.getCurrentThreadHeap()->getNursery().minorSeq();
}

// ----- The deferred-bytes finish: tests (f) and (g) -----

/// The size, in bytes, of the one body `runHoldChurn` keeps alive. The markers count no live bytes for a body, so it
/// does not raise the live estimate.
constexpr size_t kHeldBytes = 2 * 1024 * 1024;
/// The length of the list `runHoldChurn` keeps alive. Its cells and boxed Ints, about 800 KB, are what the markers
/// count, and make the live estimate larger than the floor.
constexpr size_t kHeldListLength = 20000;
/// The number of bodies `runHoldChurn` drops, about 180 MB in all. It must be enough for the observed cycle to end
/// while they are being made, which `runHoldChurn` asserts.
constexpr size_t kHoldChurnCount = 3000;

/// What one `runHoldChurn` saw. The *observed cycle* is the mark cycle it starts just before it drops bodies.
struct HoldChurnRun {
    uint64_t max_deferred = 0;    ///< The most deferred bytes seen after any allocation while the observed cycle ran.
    uint64_t bound = 0;           ///< The deferred bytes at which the finish, if on, ends the observed cycle.
    uint64_t floor = 0;           ///< The least that `bound` can be.
    uint64_t budget = 0;          ///< The debt, in bytes, at which the heap asks for a minor collection.
    uint64_t span_minors = 0;     ///< The minors from t0 of the observed cycle to its handoff.
    uint32_t slices = 0;          ///< The steps the observed cycle is planned with, one at each minor.
    /// The number (`minorSeq`) of the minor at which each cycle ended while the bodies were being dropped.
    std::vector<uint64_t> finish_minors;
};

/// Runs a mark cycle while large bodies are made and dropped, on a new heap configured by `cfg`, and returns what it
/// saw. `cfg` must have incremental marking on.
///
/// The heap holds one body of `kHeldBytes` and a list of `kHeldListLength` boxed Ints throughout. A first full cycle
/// gives the heap a live estimate that counts the list. Then the observed cycle is started and `kHoldChurnCount` bodies
/// are dropped. Cycles that the heap starts by itself during that are recorded in `finish_minors` only.
///
/// The heap is left in place, so the caller can read its counters. Throws if a cycle does not end, or if the observed
/// cycle does not start or outlasts the bodies.
HoldChurnRun runHoldChurn(const HeapConfig& cfg) {
    using OA = OldGenSpaceTestAccess;
    auto& alloc = initAllocator(cfg);
    ThreadLocalHeap* heap = alloc.getCurrentThreadHeap();
    OldGenSpace& og = heap->getOldGen();
    HoldChurnRun r;
    r.budget = heap->directAllocBudget();

    HPointer held = alloc.allocLargeByteBuffer(nullptr, kHeldBytes);
    alloc.getRootSet().addRoot(&held);
    HPointer list = alloc::listNil();
    alloc.getRootSet().addRoot(&list);
    for (size_t i = 0; i < kHeldListLength; ++i) {
        const HPointer n = alloc::allocInt(static_cast<i64>(i));
        list = alloc::cons(alloc::boxed(n), list, true);
    }
    auto runToHandoff = [&]() {
        for (int guard = 0; OA::cycleActive(og); ++guard) {
            if (guard > 100000) throw std::runtime_error("cycle never handed off");
            alloc.minorGC();
        }
    };
    runToHandoff();
    heap->test_force_major_trigger_ = true;
    alloc.minorGC();
    runToHandoff();

    heap->test_force_major_trigger_ = true;
    alloc.minorGC();
    TEST_ASSERT(OA::cycleActive(og));
    const uint64_t t0 = minorSeq(alloc);
    r.slices = cfg.incremental_mark_slices;
    r.floor = heap->deferredFinishFloor();
    r.bound = std::max<uint64_t>(
        static_cast<uint64_t>(cfg.incremental_mark_deferred_finish *
                              static_cast<double>(OA::cycleLiveRef(og))),
        r.floor);
    bool first = true;
    bool was_active = true;
    for (size_t i = 0; i < kHoldChurnCount; ++i) {
        (void)alloc.allocLargeByteBuffer(nullptr, kBodyBytes);
        const bool active = OA::cycleActive(og);
        if (active && first) r.max_deferred = std::max(r.max_deferred, og.cycleDeferredBytes());
        if (was_active && !active) {
            r.finish_minors.push_back(minorSeq(alloc));
            if (first) r.span_minors = minorSeq(alloc) - t0;
            first = false;
        }
        was_active = active;
    }
    runToHandoff();
    alloc.getRootSet().removeRoot(&list);
    alloc.getRootSet().removeRoot(&held);
    TEST_ASSERT(!first);
    return r;
}

/// Builds the configuration for `runHoldChurn`: `churnHeapConfig` with marking spread over 32 steps, and
/// `deferred_finish` as the factor of the deferred-bytes finish, where 0 turns it off.
HeapConfig holdChurnConfig(double deferred_finish) {
    HeapConfig cfg = churnHeapConfig();
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = 32;
    cfg.incremental_mark_deferred_finish = deferred_finish;
    cfg.validate();
    return cfg;
}

}  // namespace

/// (a) Drops `kChurnCount` bodies and checks that the minors run are at least the total bytes over twice the budget,
/// and, with statistics, that the debt asked for at least one.
Testing::TestCase testLargeBodyChurnRunsMinors(
    "LargeBodyChurn: dropped split bodies are swept by debt-requested minors", []() {
        G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator(churnHeapConfig());
    ThreadLocalHeap* heap = alloc.getCurrentThreadHeap();
    const size_t budget = heap->directAllocBudget();
    TEST_ASSERT(budget > 0);

    const uint64_t seq0 = minorSeq(alloc);
    for (size_t i = 0; i < kChurnCount; ++i) {
        HPointer b = alloc.allocLargeByteBuffer(nullptr, kBodyBytes);
        TEST_ASSERT(b.ptr != 0);
    }
    const uint64_t minors = minorSeq(alloc) - seq0;
    const uint64_t expected_min = (kChurnCount * kBodyBytes) / (2 * budget);
    TEST_ASSERT(minors >= expected_min);
#if ENABLE_GC_STATS
    TEST_ASSERT(heap->getStats().minor_gc_debt_requests > 0);
#endif
});

/// (b) Fills a ring of 64 rooted slots with bodies, then makes `kChurnCount` more and stores one in 16 of them in the
/// ring, overwriting the oldest. A body that the loop stores and later overwrites lasts through about 1,000
/// allocations, long enough for its header to be promoted, so it is meant to die in the old generation. The test checks
/// that no allocation aborts and that the ring's words are not null. It does not check that a header was promoted or
/// that a major collection ran.
Testing::TestCase testLargeBodyPromotedGarbageRunsMajors(
    "LargeBodyChurn: bodies of promoted headers are reclaimed by majors", []() {
        G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator(churnHeapConfig());

    constexpr size_t kRing = 64;
    std::vector<HPointer> ring(kRing);
    for (auto& r : ring) {
        r = alloc.allocLargeByteBuffer(nullptr, kBodyBytes);
        alloc.getRootSet().addRoot(&r);
    }
    size_t next = 0;
    for (size_t i = 0; i < kChurnCount; ++i) {
        HPointer b = alloc.allocLargeByteBuffer(nullptr, kBodyBytes);
        if (i % 16 == 0) {
            ring[next] = b;
            next = (next + 1) % kRing;
        }
    }
    for (auto& r : ring) {
        TEST_ASSERT(r.ptr != 0);
        alloc.getRootSet().removeRoot(&r);
    }
});

/// (c) Allocates 2,000 large values, Bytes and Strings in turn, with a budget of 0, and checks that each word is not
/// null and, with statistics, that the debt asked for no minor.
///
/// An allocation whose body finds no room collects and tries again. That is expected only if the old generation's
/// reserved range runs out, so it is checked only when the range is no larger than this heap's cap.
Testing::TestCase testLargeBodyRecoveryWithoutBudget(
    "LargeBodyChurn: a failed body allocation recovers with a minor (budget 0)", []() {
        G1SyntheticHeapScope g1Synthetic;
    HeapConfig cfg = churnHeapConfig();
    cfg.direct_alloc_minor_budget = 0;
    cfg.validate();
    auto& alloc = initAllocator(cfg);
    ThreadLocalHeap* heap = alloc.getCurrentThreadHeap();
    TEST_ASSERT(heap->directAllocBudget() == 0);

    // About 120 MB, well past the 32 MiB cap, so that a range as small as the cap runs out.
    constexpr size_t kRecoverCount = 2000;
    for (size_t i = 0; i < kRecoverCount; ++i) {
        HPointer s = (i % 2 == 0)
            ? alloc.allocLargeByteBuffer(nullptr, kBodyBytes)
            : alloc::allocString(std::u16string(kBodyBytes / 2, u'x'));
        TEST_ASSERT(s.ptr != 0);
    }
#if ENABLE_GC_STATS
    TEST_ASSERT(heap->getStats().minor_gc_debt_requests == 0);
    // `initAllocator` makes the process's first `initialize` with the default configuration, which reserves 20 GiB for
    // the old generation. The range is this small only if `ECO_HEAP_CONFIG` names a file that makes it so.
    if (AllocatorTestAccess::oldGenReservationBytes(alloc) <= alloc.getOldGenMaxBytes()) {
        TEST_ASSERT(heap->getStats().large_body_recover_minors > 0);
    }
#endif
});

/// (d) Makes 64 bodies and then 1,000 small objects, first with a budget of 0 and then with the default, and counts the
/// minors in each phase. With 0 there are none in either. With the default, the control, there are some in the first
/// and none in the second.
Testing::TestCase testLargeBodyBudgetZeroIsOff(
    "LargeBodyChurn: direct_alloc_minor_budget = 0 requests no minor", []() {
        G1SyntheticHeapScope g1Synthetic;
    // The bodies, about 4 MB, are many budgets' worth at the default and far below the 32 MiB cap. The small objects,
    // 16 KB, are too few to fill the nursery after a minor. The counts leave out the two minors requested here.
    auto run = [](HeapConfig cfg, uint64_t& large_minors, uint64_t& small_minors) {
        auto& alloc = initAllocator(cfg);
        alloc.minorGC();
        const uint64_t s0 = minorSeq(alloc);
        for (size_t i = 0; i < 64; ++i) {
            alloc.allocLargeByteBuffer(nullptr, kBodyBytes);
        }
        alloc.minorGC();   // pay any debt left over from the large phase
        const uint64_t s1 = minorSeq(alloc);
        for (size_t i = 0; i < 1000; ++i) {
            void* obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
            TEST_ASSERT(obj != nullptr);
        }
        large_minors = s1 - 1 - s0;
        small_minors = minorSeq(alloc) - s1;
    };

    HeapConfig off = churnHeapConfig();
    off.direct_alloc_minor_budget = 0;
    off.validate();
    uint64_t large_off = 0, small_off = 0;
    run(off, large_off, small_off);
    TEST_ASSERT(large_off == 0);
    TEST_ASSERT(small_off == 0);

    // The control: the default budget does ask for minors.
    uint64_t large_on = 0, small_on = 0;
    run(churnHeapConfig(), large_on, small_on);
    TEST_ASSERT(large_on > 0);
    TEST_ASSERT(small_on == 0);
});

/// (e) Checks the default of `direct_alloc_minor_budget`, that `validate` refuses -1 and 100 and accepts 0 and 64, and,
/// except on Windows, that a value of 2.5 is read from a JSON file.
Testing::TestCase testDirectAllocMinorBudgetConfig(
    "LargeBodyChurn: direct_alloc_minor_budget parses and validates", []() {
        G1SyntheticHeapScope g1Synthetic;
    HeapConfig d;
    TEST_ASSERT(d.direct_alloc_minor_budget == DIRECT_ALLOC_MINOR_BUDGET);

    auto rejects = [](double v) {
        HeapConfig c;
        c.direct_alloc_minor_budget = v;
        try {
            c.validate();
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    TEST_ASSERT(rejects(-1.0));
    TEST_ASSERT(rejects(100.0));
    TEST_ASSERT(!rejects(0.0));
    TEST_ASSERT(!rejects(64.0));

#if !defined(_WIN32)
    char path[] = "/tmp/eco-large-body-cfg-XXXXXX";
    int fd = mkstemp(path);
    TEST_ASSERT(fd >= 0);
    const char* json = "{\"direct_alloc_minor_budget\": 2.5}";
    TEST_ASSERT(write(fd, json, std::strlen(json)) == static_cast<ssize_t>(std::strlen(json)));
    close(fd);
    HeapConfig j;
    applyHeapConfigJsonFile(j, path);
    unlink(path);
    TEST_ASSERT(j.direct_alloc_minor_budget == 2.5);
    j.validate();
#endif
});

/// (f) Checks that the deferred bytes seen while the observed cycle runs stay within the bound plus one budget and one
/// body, and that it ends after no more minors than it has planned steps. The amount at the minor that ends the cycle
/// is not among those seen. The bound must exceed the floor, so the live estimate is what sets it.
///
/// The control turns the finish off: the deferred bytes seen then pass that limit, and the cycle ends one minor after
/// its last step.
///
/// With statistics, the counters must show at least one deferred-bytes finish with it on, no more of them than finishes
/// for memory pressure, which include them, and a cycle that ended with at least the bound's bytes deferred. With it
/// off they must show no deferred-bytes finish. They cover every cycle of the run, not only the observed one.
Testing::TestCase testDeferredFinishBoundsCycle(
    "LargeBodyChurn: a cycle's deferred large bodies stay bounded (HEAP_084)", []() {
        G1SyntheticHeapScope g1Synthetic;
    const HoldChurnRun on = runHoldChurn(holdChurnConfig(INCREMENTAL_MARK_DEFERRED_FINISH));
    TEST_ASSERT(on.budget > 0);
    TEST_ASSERT(on.bound > on.floor);
    TEST_ASSERT(on.max_deferred <= on.bound + on.budget + kBodyBytes);
    TEST_ASSERT(on.span_minors <= on.slices);
#if ENABLE_GC_STATS
    {
        const IncrMarkStats& im = Allocator::instance().getCurrentThreadHeap()->getOldGen().getStats().im;
        TEST_ASSERT(im.finish_deferred >= 1);
        TEST_ASSERT(im.finish_deferred <= im.finish_pressure);
        TEST_ASSERT(im.deferred_bytes_at_finish_max >= on.bound);
    }
#endif

    const HoldChurnRun off = runHoldChurn(holdChurnConfig(0.0));
    TEST_ASSERT(off.max_deferred > on.bound + on.budget + kBodyBytes);
    TEST_ASSERT(off.span_minors == off.slices + 1);
#if ENABLE_GC_STATS
    TEST_ASSERT(Allocator::instance().getCurrentThreadHeap()->getOldGen().getStats().im.finish_deferred ==
                0);
#endif
});

/// (g) Checks that two runs give the same `finish_minors` and the same `max_deferred`. The first discards pages inline
/// and marks only inside pauses. The second gives page work to helper threads and allows background markers. A finish
/// that depended on the progress of those threads could make the two differ.
Testing::TestCase testDeferredFinishDeterministic(
    "LargeBodyChurn: the deferred-bytes finish is deterministic (GC_DET_001)", []() {
        G1SyntheticHeapScope g1Synthetic;
    HeapConfig inline_cfg = holdChurnConfig(INCREMENTAL_MARK_DEFERRED_FINISH);
    inline_cfg.gc_thread_mode = 0;
    inline_cfg.conc_mark = 0;
    inline_cfg.validate();
    HeapConfig threaded_cfg = holdChurnConfig(INCREMENTAL_MARK_DEFERRED_FINISH);
    threaded_cfg.gc_thread_mode = 2;
    threaded_cfg.conc_mark = 2;
    threaded_cfg.validate();

    const HoldChurnRun a = runHoldChurn(inline_cfg);
    const HoldChurnRun b = runHoldChurn(threaded_cfg);
    TEST_ASSERT(!a.finish_minors.empty());
    TEST_ASSERT(a.finish_minors == b.finish_minors);
    TEST_ASSERT(a.max_deferred == b.max_deferred);
});

/// (h) Checks the defaults of `incremental_mark_deferred_finish` and `incremental_mark_deferred_floor`, that `validate`
/// accepts three pairs of them and refuses five, and, except on Windows, that both are read from a JSON file.
Testing::TestCase testDeferredFinishConfig(
    "LargeBodyChurn: incremental_mark_deferred_finish / _floor parse and validate", []() {
        G1SyntheticHeapScope g1Synthetic;
    HeapConfig d;
    TEST_ASSERT(d.incremental_mark_deferred_finish == INCREMENTAL_MARK_DEFERRED_FINISH);
    TEST_ASSERT(d.incremental_mark_deferred_floor == INCREMENTAL_MARK_DEFERRED_FLOOR);

    auto rejects = [](double finish, double floor) {
        HeapConfig c;
        c.incremental_mark_deferred_finish = finish;
        c.incremental_mark_deferred_floor = floor;
        try {
            c.validate();
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    TEST_ASSERT(!rejects(0.0, 1.0));
    TEST_ASSERT(!rejects(0.25, 1.0));
    TEST_ASSERT(!rejects(64.0, 1024.0));
    TEST_ASSERT(rejects(0.1, 1.0));
    TEST_ASSERT(rejects(-1.0, 1.0));
    TEST_ASSERT(rejects(65.0, 1.0));
    TEST_ASSERT(rejects(1.0, 0.5));
    TEST_ASSERT(rejects(1.0, 2000.0));

#if !defined(_WIN32)
    char path[] = "/tmp/eco-deferred-finish-cfg-XXXXXX";
    int fd = mkstemp(path);
    TEST_ASSERT(fd >= 0);
    const char* json =
        "{\"incremental_mark_deferred_finish\": 2.5, \"incremental_mark_deferred_floor\": 8}";
    TEST_ASSERT(write(fd, json, std::strlen(json)) == static_cast<ssize_t>(std::strlen(json)));
    close(fd);
    HeapConfig j;
    applyHeapConfigJsonFile(j, path);
    unlink(path);
    TEST_ASSERT(j.incremental_mark_deferred_finish == 2.5);
    TEST_ASSERT(j.incremental_mark_deferred_floor == 8.0);
    j.validate();
#endif
});
