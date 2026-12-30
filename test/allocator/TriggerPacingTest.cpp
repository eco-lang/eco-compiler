// A mark cycle that starts too late may meet the memory cap before it ends, and one that starts too early wastes work.
// The old generation therefore starts some cycles ahead of need, from an estimate of how many bytes it allocates per
// minor collection. If the estimate or the triggers that use it were wrong, programs would still run, with badly timed
// collections. If they depended on how far a background marker had got, runs would stop being repeatable. These tests
// check the estimate and those triggers.
//
// The triggers are those of `OldGenSpace::MajorGCTriggerReason`. Three matter here. `Headroom` fires when the bytes in
// use, plus a margin times the growth expected over one cycle, reach a line below the cap. `LiveBudget` fires when the
// bytes allocated since the last major reach a multiple of the live bytes, and when *paced* it counts the expected
// growth too. `GarbageFraction` fires when the bytes allocated since the last major reach a fraction of the old
// generation's committed bytes, and the *backstop* is a setting that raises this fraction while the live budget is on.
// The expected growth is the estimate times the *horizon*, the number of minors a cycle is expected to span.
//
// Each test replaces the heap with `initAllocator`, giving it a configuration made from `pacingConfig`, which turns
// these triggers off. Several tests then set the estimate or the live bytes directly through `OldGenSpaceTestAccess`,
// so that a trigger can be tried on both sides of its line. Five tests build lists of boxed Ints, which builds with
// `ECO_HEAP_VALIDATE` reject outside a `G1SyntheticHeapScope`. Every test opens one, though the other two build no
// list.
//
// Each Int is allocated in a statement of its own, before the list's root is read. In `cons(boxed(allocInt(i)), r.h,
// true)` the order in which the arguments are evaluated is unspecified, so `r.h` could be copied first, and the copy
// would be stale if `allocInt` then collected and moved the list.
//
// What the tests establish:
//
// - The estimate moves by an eighth of the difference to each new sample, in integer arithmetic, for nine samples.
// - The total of bytes ever allocated in the old generation is no lower after each of six rounds than before it. A
//   round promotes from a list and then runs a forced cycle, and in at least one round the bytes allocated now are
//   fewer after that cycle than before it.
// - `Headroom` fires at an estimate just above the computed line and not at one just below it, and not with margin 0.
// - With `Headroom` on, a run has no more pressure finishes than with it off. Only builds with `ENABLE_GC_STATS` count
//   them.
// - The paced live budget fires about 1,000 bytes early when 1,800 are expected, and not when 450 are. Unpaced, it
//   fires in neither case.
// - A backstop of 0.99 stops `GarbageFraction` from firing where a fraction of 0.01 alone makes it fire.
// - The steps that end with a cycle running when the step before did not are the same with a background marker as with
//   marking inside pauses, and the estimate and the allocation total end equal.
//
// Among what is not tested: whether `Headroom` starts any cycle in the longer runs, the exact effect of
// `live_growth_bound`, external bytes in the triggers, and the effect of delays in the helper threads.

#include "TriggerPacingTest.hpp"

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCStats.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

using OA = OldGenSpaceTestAccess;
using TR = OldGenSpace::MajorGCTriggerReason;
/// The number of bytes in a kibibyte.
constexpr size_t KiB = 1024;
/// The number of bytes in a mebibyte.
constexpr size_t MiB = 1024 * 1024;

/// Builds the configuration the tests start from: a small nursery, a 256 MiB heap and mark cycles of 8 slices.
///
/// The headroom, garbage-fraction and live-budget triggers are off, and the occupancy and global-pressure triggers need
/// 99% and 85%, so that a test can turn on the one trigger it is about.
HeapConfig pacingConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * KiB;
    cfg.nursery_block_count        = 8;
    cfg.nursery_max_block_count    = 8;
    cfg.initial_old_gen_size       = 256 * KiB;
    cfg.max_heap_size              = 256ULL * MiB;
    cfg.large_object_threshold     = 8 * KiB;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode             = 0;
    cfg.incremental_mark           = true;
    cfg.incremental_mark_slices    = 8;
    cfg.major_gc_initiating_occupancy = 0.99f;
    cfg.major_gc_global_pressure_fraction = 0.85f;
    cfg.major_gc_garbage_fraction  = 0.0f;
    cfg.major_gc_live_budget       = 0.0;
    cfg.major_gc_headroom_margin   = 0.0;   // on by default
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap, or null if it has none. After `initAllocator` it has one, which lasts until the
/// next `initAllocator`.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the old generation of the calling thread's heap, which lasts until the next `initAllocator`. The thread must
/// have a heap.
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

/// A heap word that the collector treats as a root, from construction to destruction.
///
/// The root is the member `h` itself, which a collection updates when it moves the object. A `Root` is therefore not
/// copyable, and must be destroyed before the heap is replaced.
struct Root {
    Allocator& a;  ///< The allocator whose root set holds `h`. It must outlive this object.
    HPointer h;
    /// Registers a root that starts as `v`.
    Root(Allocator& alloc, HPointer v) : a(alloc), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
};

}  // namespace

/// Checks the estimate after each of nine samples, from 0 to 123,456 bytes, against the same integer recurrence. The
/// samples are added to the allocation total directly, so nothing is allocated or collected.
Testing::TestCase testPromoRateEwmaDeterministic(
    "threaded-gc-05c: P_hat is the exact integer EWMA of old-gen bytes per minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(pacingConfig());
        OldGenSpace& o = og(a);
        o.notePacingMinorEnd();                    // so that the first sample starts from the current total
        OA::setPromoRate(o, 0);
        int64_t expect = 0;
        for (int64_t sample : {800, 800, 0, 1600, 8, 123456, 0, 0, 7}) {
            OA::addOldAlloc(o, static_cast<uint64_t>(sample));
            o.notePacingMinorEnd();
            expect += (sample - expect) / 8;
            TEST_ASSERT(o.promoRateEstimate() == expect);
        }
    });

/// Checks that the old generation's allocation total is no lower after each of six rounds than before it.
///
/// Each round promotes from a list of 20,000 Ints, drops it, forces a mark cycle and runs it to its end. The total is
/// not read just before the cycle, so a fall during the cycle passes if the rest of the round added at least as much.
/// The test also checks that in at least one round the bytes allocated now were fewer after the cycle than before it,
/// so that the two figures are seen to differ, and that the estimate ends above 0.
Testing::TestCase testOldAllocTotalMonotone(
    "threaded-gc-05c: the old-gen allocation total never decreases across GCs",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(pacingConfig());
        OldGenSpace& o = og(a);
        uint64_t prev = o.oldAllocTotal();
        bool alloc_dropped = false;
        for (int round = 0; round < 6; ++round) {
            {
                Root keep(a, alloc::listNil());
                for (int i = 0; i < 20000; ++i) {
                    { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
                }
                a.minorGC();
                a.minorGC();
            }
            while (OA::cycleActive(o)) a.minorGC();
            const size_t before = OA::allocatedBytes(o);
            tlh(a)->test_force_major_trigger_ = true;
            a.minorGC();
            while (OA::cycleActive(o)) a.minorGC();
            TEST_ASSERT(o.oldAllocTotal() >= prev);
            prev = o.oldAllocTotal();
            if (OA::allocatedBytes(o) < before) alloc_dropped = true;
        }
        TEST_ASSERT(alloc_dropped);
        TEST_ASSERT(o.promoRateEstimate() > 0);
    });

/// Checks that `Headroom` holds at an estimate at most 2 bytes per minor above the computed line, and that no trigger
/// holds at an estimate 4 lower. The heap is fresh, and the horizon is 9 minors: 8 slices and one more.
///
/// It then checks that with margin 0 no trigger holds at ten times the first estimate.
Testing::TestCase testHeadroomTriggerThreshold(
    "threaded-gc-05c: Headroom fires exactly when committed + margin * H_c * P_hat reaches the line",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = pacingConfig();
        cfg.major_gc_headroom_margin = 1.5;
        cfg.validate();
        auto& a = initAllocator(cfg);
        OldGenSpace& o = og(a);
        const double cap = static_cast<double>(a.getOldGenMaxBytes());
        const double com = static_cast<double>(a.getOldGenCommittedBytes());
        const double line = cfg.incremental_mark_finish_fraction * cap;
        const double per = 1.5 * static_cast<double>(o.pacingHorizonMinors());
        TEST_ASSERT(o.pacingHorizonMinors() == 9);
        // The cast rounds down, so this lies from 1 to 2 above the estimate at which the line is met.
        const int64_t p_fire = static_cast<int64_t>((line - com) / per) + 2;
        OA::setPromoRate(o, p_fire);
        TEST_ASSERT(OA::trigger(o) == TR::Headroom);
        OA::setPromoRate(o, p_fire - 4);
        TEST_ASSERT(OA::trigger(o) == TR::None);
        HeapConfig off = pacingConfig();
        auto& b = initAllocator(off);
        OA::setPromoRate(og(b), p_fire * 10);
        TEST_ASSERT(OA::trigger(og(b)) == TR::None);
    });

/// Checks that a run with a headroom margin of 1.5 has no more pressure finishes than the same run with the trigger
/// off. A pressure finish ends a mark cycle early, because the bytes in use reached the finish line or because the
/// cycle had put off too many frees.
///
/// The test does not check that `Headroom` fired, or that the control run had any pressure finish: 0 and 0 pass. It
/// prints the counts. The trigger counts it prints add `GlobalPressure` and `Headroom` together. Without
/// `ENABLE_GC_STATS` all the counts are 0 and the comparison checks nothing.
Testing::TestCase testHeadroomFiresBeforePressure(
    "threaded-gc-05c: on a small cap, Headroom starts cycles before a pressure finish",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        // Runs the program with headroom margin `margin`, and writes its pressure finishes to `*pressure` and its
        // global-pressure and headroom triggers to `*headroom`.
        auto scenario = [](double margin, uint64_t* pressure, uint64_t* headroom) {
            HeapConfig cfg = pacingConfig();
            cfg.max_heap_size = 48ULL * MiB;
            cfg.nursery_region_bytes = 16ULL * MiB;
            // The lines are set low to make them easier to reach; nothing checks that the run reaches them. The finish
            // line must stay above the pressure line.
            cfg.major_gc_global_pressure_fraction = 0.45f;
            cfg.incremental_mark_finish_fraction = 0.60;
            cfg.incremental_mark_slices = 16;
            cfg.major_gc_headroom_margin = margin;
            cfg.validate();
            auto& a = initAllocator(cfg);
            OldGenSpace& o = og(a);
#if ENABLE_GC_STATS
            const uint64_t p0 = o.getStats().im.finish_pressure;
            const uint64_t h0 = tlh(a)->getStats().major_gc_global_pressure_triggers;
#endif
            // Keeping only the 12 newest lists gives steady promotion with a bounded live size.
            std::vector<std::unique_ptr<Root>> win;
            for (int step = 0; step < 400; ++step) {
                Root lst(a, alloc::listNil());
                for (int i = 0; i < 10000; ++i) {
                    { const HPointer n = alloc::allocInt(step * 10000 + i); lst.h = alloc::cons(alloc::boxed(n), lst.h, true); }
                }
                win.push_back(std::make_unique<Root>(a, lst.h));
                if (win.size() > 12) win.erase(win.begin());
                a.minorGC();
            }
            while (OA::cycleActive(o)) a.minorGC();
#if ENABLE_GC_STATS
            *pressure = o.getStats().im.finish_pressure - p0;
            *headroom = tlh(a)->getStats().major_gc_global_pressure_triggers - h0;
#else
            *pressure = *headroom = 0;
#endif
        };
        uint64_t pc = 0, hc = 0, pt = 0, ht = 0;
        scenario(0.0, &pc, &hc);
        scenario(1.5, &pt, &ht);
        std::printf("    (pressure finishes: control %llu, headroom %llu; pressure+headroom triggers %llu vs %llu)\n",
                    (unsigned long long)pc, (unsigned long long)pt,
                    (unsigned long long)hc, (unsigned long long)ht);
        TEST_ASSERT(pt <= pc);
    });

/// Checks that, about 1,000 bytes before the live budget is reached, the paced trigger holds when 1,800 bytes are
/// expected over the horizon and the unpaced one does not. With 450 bytes expected, neither holds.
Testing::TestCase testPacedLiveBudgetFiresEarlierByHorizon(
    "threaded-gc-05c: the paced LiveBudget fires H_c * P_hat earlier",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (bool paced : {false, true}) {
            HeapConfig cfg = pacingConfig();
            cfg.major_gc_live_budget = 4.0;
            cfg.live_growth_bound = 0.0;
            cfg.major_gc_live_budget_paced = paced;
            cfg.validate();
            auto& a = initAllocator(cfg);
            OldGenSpace& o = og(a);
            Root keep(a, alloc::listNil());
            for (int i = 0; i < 20000; ++i) { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
            a.minorGC();
            a.minorGC();
            while (OA::cycleActive(o)) a.minorGC();
            const size_t alloc_now = OA::allocatedBytes(o);
            TEST_ASSERT(alloc_now > 4096);
            // With the baseline set to 0 below, all of `alloc_now` counts as allocated since the last major. Four times
            // `live`, the budget, is 1,001 to 1,004 bytes more than that.
            const size_t live = (alloc_now + 1000) / 4 + 1;
            OA::setLiveRefs(o, live, 0, 0);
            OA::setPromoRate(o, 200);        // 9 minors at 200 bytes: 1,800, past the budget
            const TR r = OA::trigger(o);
            TEST_ASSERT(r == (paced ? TR::LiveBudget : TR::None));
            OA::setPromoRate(o, 50);         // 450 bytes, short of it
            TEST_ASSERT(OA::trigger(o) == TR::None);
        }
    });

/// Checks that `GarbageFraction` holds with a fraction of 0.01 and no backstop, and that no trigger holds when the
/// backstop is 0.99. The live budget is on, as the backstop requires, but too large to be reached.
Testing::TestCase testGarbageBackstop(
    "threaded-gc-05c: the garbage-fraction backstop raises the threshold while LiveBudget is on",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (float backstop : {0.0f, 0.99f}) {
            HeapConfig cfg = pacingConfig();
            cfg.major_gc_garbage_fraction = 0.01f;
            cfg.major_gc_live_budget = 1000.0;     // on, but far from firing
            cfg.major_gc_garbage_backstop = backstop;
            cfg.validate();
            auto& a = initAllocator(cfg);
            OldGenSpace& o = og(a);
            Root keep(a, alloc::listNil());
            for (int i = 0; i < 20000; ++i) { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
            a.minorGC();
            a.minorGC();
            while (OA::cycleActive(o)) a.minorGC();
            // The baseline of 0 makes all allocated bytes count as allocated since the last major.
            OA::setLiveRefs(o, 1ull << 40, 0, 0);
            const double frac = static_cast<double>(OA::allocatedBytes(o)) /
                                static_cast<double>(o.getCommittedBytes());
            TEST_ASSERT(frac >= 0.01 && frac < 0.99);
            TEST_ASSERT(OA::trigger(o) == (backstop > 0.0f ? TR::None : TR::GarbageFraction));
        }
    });

/// Checks that a run with one background marker (`conc_mark` 2) agrees with a run that marks inside pauses (`conc_mark`
/// 0). They must agree on the steps that ended with a cycle running when the step before had not, the final estimate
/// and the final allocation total. The reference run must have at least two such steps.
///
/// The background run is repeated with `ECO_GC_HELPER_JITTER_US` set, but setting it here changes nothing: the
/// allocator reads the variable only when it is first initialized, which has happened by then. The third run is a plain
/// repeat of the second.
Testing::TestCase testPacingIgnoresMarkProgress(
    "threaded-gc-05c: paced triggers decide identically in mode 0 and mode 2 (+ jitter)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        // Runs the program in concurrent-marking mode `mode`. Returns the steps, counted from 1, whose closing minor
        // left a cycle running when the step before had not, then the estimate, then the allocation total.
        auto scenario = [](uint32_t mode) {
            HeapConfig cfg = pacingConfig();
            cfg.max_heap_size = 64ULL * MiB;
            cfg.nursery_region_bytes = 16ULL * MiB;
            cfg.major_gc_live_budget = 3.0;
            cfg.live_growth_bound = 1.5;
            cfg.major_gc_live_budget_paced = true;
            cfg.major_gc_headroom_margin = 1.5;
            cfg.gc_mark_threads = 2;
            cfg.conc_mark = mode;
            cfg.conc_mark_threads = 1;
            cfg.conc_mark_priority = 0;
            cfg.validate();
            auto& a = initAllocator(cfg);
            OldGenSpace& o = og(a);
            std::vector<uint64_t> starts;
            std::vector<std::unique_ptr<Root>> win;
            bool was = false;
            uint64_t minors = 0;
            for (int step = 0; step < 300; ++step) {
                Root lst(a, alloc::listNil());
                for (int i = 0; i < 2000; ++i) {
                    { const HPointer n = alloc::allocInt(step * 10000 + i); lst.h = alloc::cons(alloc::boxed(n), lst.h, true); }
                }
                win.push_back(std::make_unique<Root>(a, lst.h));
                if (win.size() > 20) win.erase(win.begin());
                a.minorGC();
                ++minors;
                const bool now = OA::cycleActive(o);
                if (now && !was) starts.push_back(minors);
                was = now;
            }
            starts.push_back(static_cast<uint64_t>(o.promoRateEstimate()));
            starts.push_back(o.oldAllocTotal());
            return starts;
        };
        const char* old = std::getenv("ECO_GC_HELPER_JITTER_US");
        const std::string saved = old ? old : "";
        const char* oldm = std::getenv("ECO_GC_CONC_MARK");
        const std::string savedm = oldm ? oldm : "";
        unsetenv("ECO_GC_CONC_MARK");
        const auto ref = scenario(0);
        TEST_ASSERT(ref.size() > 3);  // at least two recorded steps, besides the estimate and the total
        TEST_ASSERT(scenario(2) == ref);
        setenv("ECO_GC_HELPER_JITTER_US", "50", 1);
        const auto jit = scenario(2);
        if (old) setenv("ECO_GC_HELPER_JITTER_US", saved.c_str(), 1);
        else unsetenv("ECO_GC_HELPER_JITTER_US");
        if (oldm) setenv("ECO_GC_CONC_MARK", savedm.c_str(), 1);
        TEST_ASSERT(jit == ref);
    });
