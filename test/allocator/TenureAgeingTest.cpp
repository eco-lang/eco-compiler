// In the region nursery, a survivor other than a builder is copied once, into a survivor extent, and then stays there
// until it has lived through as many further minor collections as the tenure age, k. Only then is it copied to the old
// generation. If the liveness test at that point were wrong, a live object would be lost, or dead ones would fill the
// old generation. If dead objects were left as they are among the ageing ones, a later walk could follow their stale
// references. These tests check both, mostly for k > 1, where objects age in place.
//
// Terms:
// - G_n is the survivor extent that minor collection n fills. A nursery object other than a builder, created between
//   minors n - 1 and n, is copied there if minor n finds it live.
// - The hand-over of G_n is minor n + k, which gives the extent to a tenure job. The job copies the live objects to the
//   old generation. When k > 1 it also marks the live objects of the extents that the minors between n and n + k
//   filled, which are still ageing.
// - The merge normally comes at the start of the next minor, n + k + 1. A major collection or a test can cause it
//   sooner. It rewrites the slots of ageing objects to name the tenured copies (the heal), and turns each unmarked run
//   of the extents that the job marked into one `Tag_Free` filler (the zap).
// - A YLOS object is a young large object. It lies outside the nursery and ages without being copied.
// - Tenure mode 1 runs the job inside the hand-over pause. Mode 2 normally starts it on a background thread, but runs
//   it in the pause if the old generation cannot reserve the space it needs.
//
// Fixture: `ageConfig` makes extents of 4 MiB, meant to be large enough that the only minors are the explicit
// `minorGC` calls. Some tests build a few objects by hand. The others run `minortest::Workload`, a seeded random
// mutator, with a minor after every fixed number of steps. The heaps hold boxed Ints in places where compiled programs
// hold raw ones, so each test opens a `G1SyntheticHeapScope` to turn off the validate checks that would reject them.
//
// What the tests establish:
// - `testAgeOracleLegacy`: for k from 1 to 3 and for 1 and 4 minor workers, the workload gives the same checksum in the
//   region nursery as in the semi-space nursery with promotion age k. With GC statistics, the number of objects
//   promoted and their bytes by tag are the same too.
// - `testAgeLifetime`: for k from 1 to 3, an Int kept alive for j minors after its first copy (j from 0 to 4) is
//   tenured exactly when j >= k.
// - `testAgeNoNepotismAndZap`: a dead ageing pair does not get the Int it refers to tenured, and lies in a filler after
//   the merge but not before. A live pair does, and is not zapped.
// - `testAgeHealThroughMark`: the slot of a live ageing pair names a young Int until the merge, and the tenured copy
//   after it.
// - `testAgeYoungLarge`: a YLOS array that is live at its hand-over leaves the young generation at the same address,
//   with its length and its last element intact and its element 7 out of the nursery. One that is dead by then is no
//   longer young, and with GC statistics at least one is counted as freed.
// - `testAgeModesAgree`: for k of 2 and 3, mode 2, also when each job is told to stop early, gives the checksum and the
//   placement of tenured copies that mode 1 gives. With GC statistics five counters are compared too.
// - `testAgeLateHelpParallel`: slowed background jobs, which up to 4 threads finish in the pause, give the same
//   checksum as mode 1. With GC statistics five counters are compared too.
// - `testAgeNegativeControls`: in `ECO_HEAP_VALIDATE` builds, a run whose merge skips the zap aborts.
//
// The first, sixth and last of these fork, and check nothing on Windows. Without `ENABLE_GC_STATS` the statistics in
// a `Run` are all 0, so comparisons of them pass whatever the collector did.
//
// Among what is not tested: ageing builders, and the separately stored bodies of large Strings and Bytes held by ageing
// objects.

#include "TenureAgeingTest.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapHelpers.hpp"
#include "MinorWorkload.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The access to the nursery's private state.
using NTA = NurserySpaceTestAccess;

/// Builds a configuration with promotion or tenure age `k` and 4 MiB per semi-space or extent.
///
/// `regions` is 1 for the region nursery and 0 for the semi-space one. `threads` is the number of minor workers, `mode`
/// the tenure mode, and `help_threads` the number of threads that finish an unfinished background job in the pause.
/// The size is meant to hold whatever a test allocates between two explicit minors, so that no others run.
///
/// The value of `minor_lab_bytes` is not the default, which keeps the test helpers from replacing `threads` when
/// `ECO_TEST_MINOR_THREADS` is set. Throws `std::invalid_argument` if the settings are not valid together.
HeapConfig ageConfig(uint32_t regions, uint32_t k, uint32_t threads = 1, uint32_t mode = 1,
                     uint32_t help_threads = 1) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 256;
    cfg.nursery_max_block_count    = 256;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 1024ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    cfg.large_ptr_nursery_max_size = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc       = true;
    cfg.gc_thread_mode             = 0;
    cfg.gc_minor_threads           = threads;
    cfg.minor_lab_bytes            = 4096;
    cfg.minor_parallel_min_bytes   = 0;
    cfg.promotion_age              = k;
    cfg.nursery_regions            = regions;
    cfg.tenure_mode                = mode;
    cfg.tenure_help                = 1;
    cfg.tenure_help_threads        = help_threads;
    cfg.validate();
    return cfg;
}

// The references and the pointer that the next four functions return are good until the allocator is next initialised.

/// Returns the calling thread's heap.
ThreadLocalHeap* heapOf(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the nursery of the calling thread's heap.
NurserySpace& nurseryOf(Allocator& a) { return heapOf(a)->getNursery(); }
/// Returns the old generation of the calling thread's heap.
OldGenSpace& oldgenOf(Allocator& a) { return heapOf(a)->getOldGen(); }
/// Returns the state of the region nursery. The heap must be in region mode.
RegionState& regionOf(Allocator& a) { return *NTA::region(nurseryOf(a)); }

/// Returns whether the object `hp` names lies in the nursery. A young large object does not. `hp` must not be an
/// embedded constant.
bool young(Allocator& a, HPointer hp) {
    return NTA::contains(nurseryOf(a), AllocatorTestAccess::fromPointer(hp));
}
/// Returns whether the address `p` lies inside a filler, by walking the survivors of its extent from the start.
///
/// Reading the header at `p` would not do. The merge turns a whole run of dead objects into one filler by writing a
/// header at the start of the run, so the old header of an object inside the run may still be there. Fails the test if
/// `p` is not among the survivors of an extent. The heap must be in region mode.
bool zapped(Allocator& a, void* p) {
    RegionState& R = regionOf(a);
    const int i = R.extentOf(p);
    if (i < 0) TEST_FAIL("not in a survivor extent");
    const region::Extent& X = R.x[i];
    for (char* q = X.base; q < X.surv_top;) {
        const size_t sz = getObjectSize(q);
        if (static_cast<char*>(p) >= q && static_cast<char*>(p) < q + sz) return getHeader(q)->tag == Tag_Free;
        q += sz;
    }
    TEST_FAIL("address outside the survivor part");
}

/// Returns the value of the boxed Int that `hp` names.
int64_t intOf(HPointer hp) {
    return static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(hp))->value;
}

/// What one run of the workload produced, for comparison with another run.
///
/// The checksum is always set. The layout members are set in region mode only. The others come from the GC statistics,
/// and stay 0 without `ENABLE_GC_STATS`. A `Run` is copied through a pipe as raw bytes, so it must stay trivially
/// copyable.
struct Run {
    // `prom_by_tag` is a hash of the bytes promoted for each tag.
    uint64_t checksum = 0, survived = 0, promoted = 0, minors = 0, prom_by_tag = 0;
    // `late` counts the background jobs that were still running when they were needed. `marked` counts the objects
    // that the jobs' ageing marks found live. `zapped` counts runs of neighbouring dead objects, not objects.
    // `layout_hash` covers the addresses of the copies made by the serial tenure engine, and a marker word for each
    // merged job. `layout_n` is the number of words hashed. `par_marks` counts the times that several threads finished
    // a job's ageing mark, or the sweep that follows it, in a pause.
    uint64_t late = 0, stops = 0, marked = 0, zapped = 0, layout_hash = 0, layout_n = 0, par_marks = 0;
    uint64_t zapped_bytes = 0;   // The bytes in those runs, however the dead objects are grouped.
};

/// Runs the workload with `seed` in a new heap made from `cfg`, with a minor after every `every` steps, `minors` times
/// over, and returns what it produced.
///
/// The checksum is taken after every 16th minor and at the end, and covers what can be reached from the workload's 64
/// slots, to the limits of `Workload::hashValue`. In region mode, a `stop_after` that is not 0 makes each tenure job
/// that does that many items stop once after them, and a `sleep_us` that is not 0 makes every tenure job sleep that
/// many microseconds after each item. Both act only in `runJobExact`, which runs the serial tenure engine, and are
/// ignored in semi-space mode. The last tenure job is merged before the results are read, so that they include it.
Run runScript(const HeapConfig& cfg, uint64_t seed, size_t minors, size_t every,
              uint64_t stop_after = 0, uint64_t sleep_us = 0) {
    auto& a = cfg.nursery_regions == 0 ? initLegacyAllocator(cfg) : initAllocator(cfg);
    NurserySpace& ns = nurseryOf(a);
    const bool regions = ns.regionMode();
    if (regions) {
        ns.test_record_layout_ = true;
        ns.test_layout_.clear();
        ns.test_tenure_force_stop_after_ = stop_after;
        ns.test_tenure_sleep_us_ = sleep_us;
    }
    Run r;
    {
        minortest::Workload w(a, 64, seed);
        for (size_t g = 0; g < minors; ++g) {
            w.run(every);
            a.minorGC();
            if (g % 16 == 15) r.checksum = r.checksum * 31 + w.checksum();
        }
        r.checksum = r.checksum * 31 + w.checksum();
    }
    if (regions) {
        NTA::tenureFlush(ns, oldgenOf(a));
        ns.test_tenure_force_stop_after_ = 0;
        ns.test_tenure_sleep_us_ = 0;
        ns.test_record_layout_ = false;
        uint64_t h = 1469598103934665603ull;
        for (uintptr_t x : ns.test_layout_) { h ^= x; h *= 1099511628211ull; }
        r.layout_hash = h;
        r.layout_n = ns.test_layout_.size();
        ns.test_layout_.clear();
    }
#if ENABLE_GC_STATS
    const GCStats& st = ns.getStats();
    r.survived = st.objects_survived;
    r.promoted = st.objects_promoted;
    r.minors = st.minor_gc_count;
    for (int i = 0; i < GCStats::NUM_ALLOC_TAGS; ++i) r.prom_by_tag = r.prom_by_tag * 1000003 + st.promoted_bytes_by_tag[i];
    r.late = st.rg.late;
    r.stops = st.rg.stops;
    r.marked = st.rg.age_marked;
    r.zapped = st.rg.zapped;
    r.par_marks = st.rg.age_par_marks;
    r.zapped_bytes = st.rg.zapped_bytes;
#endif
    return r;
}

#if !defined(_WIN32)   // `fork` is POSIX only.
/// Runs `runScript` in a forked child and returns its result.
///
/// Runs that are to be compared each start as a copy of the same parent process. The order in which a collection visits
/// the roots, and with it where objects are placed, can depend on the state of the process.
///
/// Fails the test if the child does not exit normally with a whole result. An exception in the child is not caught
/// here, so it would unwind into the child's copy of the caller.
Run runInChild(const HeapConfig& cfg, uint64_t seed, size_t minors, size_t every,
               uint64_t stop_after = 0, uint64_t sleep_us = 0) {
    int fds[2];
    if (pipe(fds) != 0) TEST_FAIL("pipe");
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        const Run r = runScript(cfg, seed, minors, every, stop_after, sleep_us);
        (void)!write(fds[1], &r, sizeof r);
        _exit(0);
    }
    close(fds[1]);
    Run r;
    const ssize_t got = read(fds[0], &r, sizeof r);
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (got != static_cast<ssize_t>(sizeof r) || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        TEST_FAIL("child run failed");
    return r;
}
#endif

/// Prints a comparison of `x` and `y` to stderr after a failure, under the label `what`. The checksum, the tags and
/// the layout hash are shown as 1 if they agree and 0 if not. `marked` and `zapped` are those of `x` only.
void dump(const char* what, const Run& x, const Run& y) {
    std::fprintf(stderr, "%s: checksum %d promoted %llu/%llu minors %llu/%llu tags %d survived %llu/%llu "
                 "layout %llu/%llu same %d marked %llu zapped %llu\n", what,
                 (int)(x.checksum == y.checksum), (unsigned long long)x.promoted, (unsigned long long)y.promoted,
                 (unsigned long long)x.minors, (unsigned long long)y.minors, (int)(x.prom_by_tag == y.prom_by_tag),
                 (unsigned long long)x.survived, (unsigned long long)y.survived,
                 (unsigned long long)x.layout_n, (unsigned long long)y.layout_n,
                 (int)(x.layout_hash == y.layout_hash), (unsigned long long)x.marked,
                 (unsigned long long)x.zapped);
}

#if !defined(_WIN32)
/// Runs 120 minors of the workload in a forked child, in a region nursery of tenure age `k`, and returns whether the
/// child ended with SIGABRT.
///
/// `arm` is called once in the child, before the workload starts, to break something. False does not mean that the run
/// was sound: it is also the answer for a child that another signal killed, or that could not be started.
bool childAborts(uint32_t k, const std::function<void(Allocator&)>& arm) {
    const pid_t pid = fork();
    if (pid == 0) {
        auto& a = initAllocator(ageConfig(1, k));
        arm(a);
        minortest::Workload w(a, 64, 5);
        for (int g = 0; g < 120; ++g) {
            w.run(40);
            a.minorGC();
            (void)w.checksum();
        }
        _exit(0);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
#endif

}  // namespace

// The semi-space nursery serves as the reference. Its survivors share the space that new objects are allocated in, so
// minors triggered by allocation would fall at different points in the two nurseries. The minors are therefore
// explicit, and with GC statistics the test checks that there were no others. It also checks, for k > 1, that the
// ageing mark and the zap found work, and that the region nursery made fewer survivor copies, since it does not copy an
// ageing object again.
Testing::TestCase testAgeOracleLegacy(
    "threaded-gc-07b: E1: region promotion_age k tenures what legacy promotion_age k promotes (k 1-3; 1, 4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        for (uint32_t k : {1u, 2u, 3u}) {
            for (uint32_t n : {1u, 4u}) {
                const Run ref = runInChild(ageConfig(0, k, n), 61 + k, 240, 20);
                const Run r = runInChild(ageConfig(1, k, n), 61 + k, 240, 20);
                const bool ok = r.checksum == ref.checksum && r.promoted == ref.promoted &&
                                r.minors == ref.minors && r.prom_by_tag == ref.prom_by_tag;
                if (!ok) {
                    std::fprintf(stderr, "k=%u n=%u\n", k, n);
                    dump("oracle", r, ref);
                    TEST_FAIL("region ageing does not tenure what legacy promotes");
                }
#if ENABLE_GC_STATS
                TEST_ASSERT(ref.minors == 240);   // Only the explicit minors ran.
                TEST_ASSERT(ref.promoted > 0);
                if (k > 1) TEST_ASSERT(r.marked > 0 && r.zapped > 0);   // There was something to mark and to zap.
                if (k > 1) TEST_ASSERT(r.survived < ref.survived);      // Ageing objects are not copied again.
#endif
            }
        }
#endif
    });

Testing::TestCase testAgeLifetime(
    "threaded-gc-07b: an object live through j minors after its first copy is tenured iff j >= k",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t k : {1u, 2u, 3u}) {
            for (uint32_t j = 0; j <= 4; ++j) {
                auto& a = initAllocator(ageConfig(1, k));
                const uint64_t t0 = regionOf(a).rs.tenured;
                HPointer x = alloc::allocInt(1000 + j);
                a.getRootSet().addRoot(&x);
                a.minorGC();                          // Minor 1 makes the first copy.
                for (uint32_t i = 0; i < j; ++i) a.minorGC();
                a.getRootSet().removeRoot(&x);
                x = alloc::listNil();
                for (int i = 0; i < 6; ++i) a.minorGC();   // Enough for every hand-over and merge.
                const uint64_t tenured = regionOf(a).rs.tenured - t0;
                if (tenured != (j >= k ? 1u : 0u)) {
                    std::fprintf(stderr, "k=%u j=%u tenured %llu\n", k, j, (unsigned long long)tenured);
                    TEST_FAIL("wrong tenure decision for a j-minor lifetime");
                }
            }
        }
    });

// `x` is an Int in G_1 and `h` a pair in G_2 that refers to it. From minor 2 on, `h` holds the only reference to the
// Int. The arm that does not keep `h` drops it before minor 3.
Testing::TestCase testAgeNoNepotismAndZap(
    "threaded-gc-07b: a dead ageing holder does not tenure its target; the merge zaps it; a live one does",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (bool keep : {false, true}) {
            auto& a = initAllocator(ageConfig(1, 3));
            RegionState& R = regionOf(a);
            const uint64_t t0 = R.rs.tenured;
            HPointer x = alloc::allocInt(77);
            HPointer h = alloc::listNil();
            a.getRootSet().addRoot(&x);
            a.getRootSet().addRoot(&h);
            a.minorGC();                                              // 1: the Int is copied to G_1.
            h = alloc::tuple2(alloc::boxed(x), alloc::boxed(alloc::allocInt(5)), 0);
            x = alloc::listNil();
            a.minorGC();                                              // 2: the pair is copied to G_2.
            void* h_addr = AllocatorTestAccess::fromPointer(h);
            TEST_ASSERT(young(a, h));
            if (!keep) h = alloc::listNil();
            a.minorGC();                                              // 3: nothing is handed over yet.
            a.minorGC();                                              // 4: G_1 handed over; its job marks G_2, G_3.
            TEST_ASSERT(!zapped(a, h_addr));                          // The zap waits for the merge.
            a.minorGC();                                              // 5: the merge of that job heals and zaps.
            if (!keep) {
                TEST_ASSERT(zapped(a, h_addr));
            } else {
                TEST_ASSERT(!zapped(a, h_addr) && getHeader(h_addr)->tag == Tag_Tuple2);
                TEST_ASSERT(intOf(static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h))->a.p) == 77);
            }
            a.minorGC();
            a.minorGC();
            const uint64_t tenured = R.rs.tenured - t0;
            if (!keep) {
                TEST_ASSERT(tenured == 0);   // Neither the Int nor the pair.
            } else {
                // The Int in G_1, then the pair and the Int in its second field.
                TEST_ASSERT(tenured == 3);
                TEST_ASSERT(!young(a, h));
                Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h));
                TEST_ASSERT(!young(a, t->a.p) && intOf(t->a.p) == 77);
            }
            a.getRootSet().removeRoot(&x);
            a.getRootSet().removeRoot(&h);
        }
    });

Testing::TestCase testAgeHealThroughMark(
    "threaded-gc-07b: a live ageing holder's slot names the tenured copy after the merge (k = 3)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(ageConfig(1, 3));
        HPointer x = alloc::allocInt(4242);
        HPointer h = alloc::listNil();
        a.getRootSet().addRoot(&x);
        a.getRootSet().addRoot(&h);
        a.minorGC();                                  // 1: the Int is copied to G_1.
        h = alloc::tuple2(alloc::boxed(x), alloc::boxed(alloc::allocInt(1)), 0);
        x = alloc::listNil();
        a.minorGC();                                  // 2: the pair is copied to G_2.
        a.minorGC();                                  // 3: nothing is handed over yet.
        a.minorGC();                                  // 4: G_1 is handed over; the job's mark finds the slot.
        TEST_ASSERT(young(a, h));
        Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h));
        TEST_ASSERT(young(a, t->a.p));                // The slot is not healed until the merge.
        a.minorGC();                                  // 5: the merge heals the slot; G_2 is handed over.
        t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h));
        TEST_ASSERT(!young(a, t->a.p));
        TEST_ASSERT(intOf(t->a.p) == 4242);
#if ENABLE_GC_STATS
        TEST_ASSERT(regionOf(a).rs.age_heal >= 1);
#endif
        a.minorGC();
        a.minorGC();
        TEST_ASSERT(!young(a, h));
        t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h));
        TEST_ASSERT(intOf(t->a.p) == 4242);
        a.getRootSet().removeRoot(&x);
        a.getRootSet().removeRoot(&h);
    });

// `y` is an array of 1,500 boxed Ints and `h` a pair that comes to hold the only reference to it. The arm that does not
// keep `h` drops it before minor 3, and the array is handed over at minor 4.
Testing::TestCase testAgeYoungLarge(
    "threaded-gc-07b: a YLOS object ages with its generation: promoted in place if live at k, freed if not",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (bool keep : {true, false}) {
            auto& a = initAllocator(ageConfig(1, 3));
            OldGenSpace& og = oldgenOf(a);
            HPointer y = alloc::listNil();
            HPointer h = alloc::listNil();
            a.getRootSet().addRoot(&y);
            a.getRootSet().addRoot(&h);
            {
                std::vector<HPointer> e(1500);   // 12 KB of references, too large for the nursery.
                for (size_t i = 0; i < e.size(); ++i) e[i] = alloc::allocInt(static_cast<i64>(i));
                y = alloc::arrayFromPointers(e);
            }
            void* y_addr = AllocatorTestAccess::fromPointer(y);
            TEST_ASSERT(og.isYoungLarge(y_addr));
            a.minorGC();                                              // 1: the array joins the objects of G_1.
            h = alloc::tuple2(alloc::boxed(y), alloc::boxed(alloc::allocInt(3)), 0);
            y = alloc::listNil();
            a.minorGC();                                              // 2: the pair is copied to G_2.
            if (!keep) h = alloc::listNil();
            for (int i = 0; i < 5; ++i) a.minorGC();                  // 3 to 7: hand-over at 4, merge at 5.
            if (keep) {
                Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(h));
                void* yy = AllocatorTestAccess::fromPointer(t->a.p);
                TEST_ASSERT(yy == y_addr);                            // It was not moved.
                TEST_ASSERT(!og.isYoungLarge(yy));
                ElmArray* arr = static_cast<ElmArray*>(yy);
                TEST_ASSERT(arr->length == 1500);
                TEST_ASSERT(intOf(arr->elements[1499].p) == 1499);
                TEST_ASSERT(!young(a, arr->elements[7].p));           // Element 7 was tenured.
            } else {
                TEST_ASSERT(!og.isYoungLarge(y_addr));
#if ENABLE_GC_STATS
                TEST_ASSERT(regionOf(a).rs.ylos_gen_freed >= 1);
#endif
            }
            a.getRootSet().removeRoot(&y);
            a.getRootSet().removeRoot(&h);
        }
    });

// Promoted, survived, minor, marked and zapped counts are compared, and not the promoted bytes by tag. Whether a job
// was really stopped early is not checked. A stopped job is finished by one thread, on the engine that started it,
// which is why the placement can be compared.
Testing::TestCase testAgeModesAgree(
    "threaded-gc-07b: at k = 2, 3 mode 2 (with forced stops) reproduces mode 1: every counter and placement",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        for (uint32_t k : {2u, 3u}) {
            const Run m1 = runInChild(ageConfig(1, k, 1, 1), 71, 200, 25);
            for (uint64_t stop : {0ull, 1ull, 97ull}) {
                const Run m2 = runInChild(ageConfig(1, k, 1, 2), 71, 200, 25, stop);
                const bool ok = m2.checksum == m1.checksum && m2.promoted == m1.promoted &&
                                m2.survived == m1.survived && m2.minors == m1.minors &&
                                m2.layout_hash == m1.layout_hash && m2.layout_n == m1.layout_n &&
                                m2.marked == m1.marked && m2.zapped == m1.zapped;
                if (!ok) {
                    std::fprintf(stderr, "k=%u stop=%llu\n", k, (unsigned long long)stop);
                    dump("modes", m2, m1);
                    TEST_FAIL("ageing mode 2 differs from mode 1");
                }
            }
        }
#endif
    });

// Both runs are in this process. In the second, a job sleeps 20 microseconds after each item that it does in
// `runJobExact`, which is meant to keep jobs running until the next minor needs them. With GC statistics the test
// requires that this happened at least once, and that several threads finished an ageing mark or its sweep at least
// once. The placement is not compared.
Testing::TestCase testAgeLateHelpParallel(
    "threaded-gc-07b: a slowed ageing job is finished by help on 4 workers (the mark too); objects equal",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const Run m1 = runScript(ageConfig(1, 2, 1, 1), 81, 120, 25);
        const Run slow = runScript(ageConfig(1, 2, 1, 2, 4), 81, 120, 25, 0, 20);
        if (!(slow.checksum == m1.checksum && slow.promoted == m1.promoted &&
              slow.survived == m1.survived && slow.minors == m1.minors && slow.marked == m1.marked &&
              slow.zapped_bytes == m1.zapped_bytes)) {
            dump("help", slow, m1);
            dump("help-ref", m1, slow);
            TEST_FAIL("help with the parallel engine changed the ageing job's objects");
        }
#if ENABLE_GC_STATS
        TEST_ASSERT(slow.late > 0);
        TEST_ASSERT(slow.par_marks > 0);
#endif
    });

// The runs with nothing broken only have to end without SIGABRT. The broken run must end with SIGABRT, whichever check
// raises it, and is made only in `ECO_HEAP_VALIDATE` builds.
Testing::TestCase testAgeNegativeControls(
    "threaded-gc-07b: a skipped zap (TV2Y) is caught; the unbroken control survives",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        TEST_ASSERT(!childAborts(2, [](Allocator&) {}));
        TEST_ASSERT(!childAborts(3, [](Allocator&) {}));
#if ECO_HEAP_VALIDATE
        TEST_ASSERT(childAborts(2, [](Allocator& a) { nurseryOf(a).test_skip_zap_ = true; }));
#endif
#endif
    });
