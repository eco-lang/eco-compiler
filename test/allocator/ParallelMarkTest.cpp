// Tests of marking the old generation with several threads inside a collection pause. The markers share one grey set
// and one budget. If they lost an entry, a live object could be freed. If a count depended on which thread did the
// work, later collections could be scheduled differently from one run of a program to the next. Neither fault shows
// where it happens.
//
// Terms. A mark cycle starts in the pause called t0, at the end of one minor collection, and does a slice of marking
// at the end of each of the next T minors. The last slice marks everything left, and the minor after it does the
// handoff, which ends the cycle; only then may the objects left unmarked be freed. A cycle can also be finished early.
// A unit is one mark entry scanned: an object, together with the first chunk of its elements if it is a long array or
// list backing, or one further chunk. A run is one call of `OldGenSpace::runMarkers`, which marks up to a budget of
// units. In a mark cycle with more than one marker, a run whose budget is above 0 uses the process's `GCMarkGang`,
// which it configures when needed. `MarkWork.hpp` describes the entries, the work-stealing deque and the tickets that
// meter a run.
//
// Fixture. `parConfig` gives a small heap with a chosen number of markers, and no marking between pauses unless
// `ECO_TEST_CONC_MARK` asks for it; `ECO_HEAP_CONFIG` has no effect on it. `buildGraph` makes a random graph of old
// tuples that is the same for the same seed, and `graphScenario` runs whole cycles over one and records what was
// marked. The heaps hold boxed Ints, which compiled programs do not make, so each test opens a `G1SyntheticHeapScope`,
// inside which validating builds (`ECO_HEAP_VALIDATE`) accept them. No test sets a jitter; the gang has one only if
// `ECO_GC_HELPER_JITTER_US` does.
//
// What the tests establish:
//
// - The address, kind and field of a mark entry survive encoding.
// - On one thread, the deque returns the newest entry to its owner and the oldest to a thief, and loses or repeats none
//   of the 1,000,000 entries it grew to hold.
// - The gang runs each member once per run, for 1 to 8 members, and still runs in a forked child.
// - `gc_mark_threads` has its default, is read from the environment variable's text with bad values refused, and
//   resolves to the expected number of markers.
// - The sampled elements of a long array and of a long list backing are marked, and the array is split into the
//   expected number of chunk entries (statistics builds only). A cycle over a long array keeps its schedule.
// - 1 and 4 markers mark the same nodes with the same units per slice. With 1, 2, 3 and 8 markers that holds too, and
//   the live totals after three cycles are equal.
// - Runs with fixed budgets use the same units with 1, 2, 3 and 8 markers, and work a run leaves is finished by later
//   runs.
// - At least one entry is stolen in a cycle with 4 markers (statistics builds only).
// - With incremental marking off, 4 markers finish a major in the pause that started it, and find the live total that 1
//   marker does. An explicit major finishes a running cycle first.
// - Three negative controls break the marker on purpose and check that the fault shows.
//
// Among what is not tested: two threads using one deque directly; elements of the long array and backing between the
// sampled ones; and marking between pauses, unless `ECO_TEST_CONC_MARK` turns it on.

#include "ParallelMarkTest.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sched.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCHelperPool.hpp"
#include "GCStats.hpp"
#include "Heap.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "MarkWork.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Returns the units of each run of the latest `runsUntilEmpty` call, in `testParMarkNegativeStealWithoutTicket`. The
/// vector lives as long as the program, and the next such call overwrites it.
std::vector<uint64_t>& lastSeq() {
    static std::vector<uint64_t> v;
    return v;
}

/// The accessor through which tests read and drive the private state of an `OldGenSpace`.
using OA = OldGenSpaceTestAccess;
/// Where a mark cycle is: `Idle`, `Marking` or `HandoffDue`.
using CS = OldGenSpace::CycleState;
/// The number of bytes in a kibibyte.
constexpr size_t KiB = 1024;
/// The number of bytes in a mebibyte.
constexpr size_t MiB = 1024 * 1024;

/// Builds the configuration of these tests: a nursery of eight 32 KiB blocks that cannot grow, no page work on
/// the `GCHelperPool`, and incremental marking with `threads` markers (0 for the automatic count) and `slices` slices
/// per cycle.
///
/// `divisor` is `large_ptr_nursery_divisor`; 0 keeps every pointer-bearing object of 8 KiB or more out of the nursery.
///
/// `conc_mark` is 0, so that all marking happens in pauses. The environment variable `ECO_TEST_CONC_MARK` replaces it.
/// A test that calls `runMarkers` itself needs 0: with 1 the t0 pause leaves it no work, and with 2 background markers
/// may be running. Throws `std::invalid_argument` if the result is not a valid configuration.
HeapConfig parConfig(uint32_t threads, uint32_t slices = 4, uint32_t divisor = 8) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * KiB;
    cfg.nursery_block_count        = 8;
    cfg.nursery_max_block_count    = 8;
    cfg.initial_old_gen_size       = 256 * KiB;
    cfg.max_heap_size              = 512ULL * MiB;
    cfg.large_object_threshold     = 8 * KiB;
    cfg.large_ptr_nursery_divisor  = divisor;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode             = 0;
    cfg.incremental_mark           = true;
    cfg.incremental_mark_slices    = slices;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads            = threads;
    cfg.conc_mark                  = 0;
    if (const char* cm = std::getenv("ECO_TEST_CONC_MARK")) {
        cfg.conc_mark = static_cast<uint32_t>(std::atoi(cm));
    }
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap, which lasts until the next `initAllocator`, or null if the thread has none.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the old generation of the calling thread's heap, which must exist. It is valid until the next
/// `initAllocator`.
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

/// One heap word registered as a GC root from construction to destruction.
///
/// A collection updates `h` when it moves the object, so read `h` again after one. A `Root` keeps a reference to its
/// allocator, whose root set refers to `h` by address, so it can be neither copied nor moved.
struct Root {
    Allocator& a;
    HPointer h;
    /// Roots `v` in the root set of `alloc`, which must outlive this object.
    Root(Allocator& alloc, HPointer v) : a(alloc), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
};

/// Runs minor collections until no mark cycle is running, which does nothing if none is. Throws if the cycle is still
/// running after 100,001 of them.
void runToHandoff(Allocator& a) {
    for (int g = 0; OA::cycleActive(og(a)); ++g) {
        if (g > 100000) throw std::runtime_error("cycle never handed off");
        a.minorGC();
    }
}

/// Starts a new mark cycle, after finishing any that is running. It does so by running a minor collection with the
/// major trigger forced.
///
/// If the configuration makes majors run without steps, because incremental marking is off, the major is over on return
/// and no cycle is running.
void startCycle(Allocator& a) {
    runToHandoff(a);
    tlh(a)->test_force_major_trigger_ = true;
    a.minorGC();
}

/// Returns the value of the boxed Int `hp`. Throws if `hp` does not refer to one.
i64 intValue(Allocator& a, HPointer hp) {
    void* obj = a.resolve(hp);
    if (!obj || getHeader(obj)->tag != Tag_Int) throw std::runtime_error("expected an Int");
    return static_cast<ElmInt*>(obj)->value;
}

/// Builds a random graph of `n` tuples in the old generation and returns their addresses, the newest tuple first.
///
/// Each component of a tuple is one of the 64 tuples made before it, or a new boxed Int when the draw goes past the
/// first tuple. `seed` fixes every choice. `roots` is replaced by `n_roots` tuples drawn from the graph, possibly with
/// repeats. They are not registered as roots: the caller must do that before the next collection, and afterwards only
/// what they reach stays alive. An address in the result is that of a live object only while its tuple is reachable.
///
/// `n` must be at least 1. The minor collections it runs may start a mark cycle. Throws if the newest tuple was not
/// promoted.
std::vector<void*> buildGraph(Allocator& a, size_t n, uint64_t seed,
                              std::vector<HPointer>& roots, size_t n_roots) {
    std::mt19937_64 rng(seed);
    Root list(a, alloc::listNil());
    std::vector<HPointer> nodes;
    // A list of all the tuples keeps them reachable through one root while they are built and promoted.
    for (size_t i = 0; i < n; ++i) {
        HPointer x, y;
        {
            HPointer c = list.h;
            const size_t kx = rng() % 64, ky = rng() % 64;
            x = alloc::listNil();
            y = alloc::listNil();
            for (size_t k = 0; k < 64 && !alloc::isNil(c); ++k) {
                Cons* cell = static_cast<Cons*>(a.resolve(c));
                if (k == kx) x = cell->head.p;
                if (k == ky) y = cell->head.p;
                c = cell->tail;
            }
        }
        if (alloc::isNil(x)) x = alloc::allocInt(static_cast<i64>(i));
        Root rx(a, x);
        Root ry(a, alloc::isNil(y) ? alloc::allocInt(-static_cast<i64>(i)) : y);
        HPointer t = alloc::tuple2(alloc::boxed(rx.h), alloc::boxed(ry.h), 0);
        list.h = alloc::cons(alloc::boxed(t), list.h, true);
    }
    promoteToOldGen(a);
    std::vector<void*> addrs;
    for (HPointer c = list.h; !alloc::isNil(c);) {
        Cons* cell = static_cast<Cons*>(a.resolve(c));
        nodes.push_back(cell->head.p);
        addrs.push_back(a.resolve(cell->head.p));
        c = cell->tail;
    }
    if (a.isInNursery(addrs.front())) throw std::runtime_error("graph not promoted");
    roots.clear();
    for (size_t r = 0; r < n_roots; ++r) roots.push_back(nodes[rng() % nodes.size()]);
    return addrs;
}

/// What `graphScenario` observed of one configuration, for comparison with another.
///
/// The first three members describe the first cycle, once its marking was done and before its handoff.
struct MarkRecord {
    std::vector<uint8_t> marked;               ///< 1 for each marked node, in the order `buildGraph` returns.
    std::vector<uint64_t> units_after_slice;   ///< The units of the cycle so far, after each slice.
    uint64_t traced = 0;                       ///< The live bytes counted by all markers.
    /// The live totals that later collections are scheduled by, after the last cycle.
    size_t major_live = 0, post_sweep = 0;
    /// Returns whether every member is equal.
    bool operator==(const MarkRecord& o) const {
        return marked == o.marked && units_after_slice == o.units_after_slice &&
               traced == o.traced && major_live == o.major_live && post_sweep == o.post_sweep;
    }
};

/// Marks a graph of `n` tuples with `threads` markers and returns what was observed.
///
/// It resets the heap, builds the graph from a fixed seed with 40 roots, and runs `cycles` cycles of 4 slices to their
/// handoffs. Calls with the same `n` and `cycles` build the same graph.
MarkRecord graphScenario(uint32_t threads, size_t n, int cycles = 1) {
    auto& a = initAllocator(parConfig(threads));
    std::vector<HPointer> roots;
    std::vector<void*> addrs = buildGraph(a, n, 1234, roots, 40);
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    MarkRecord rec;
    for (int c = 0; c < cycles; ++c) {
        startCycle(a);
        while (OA::cycleState(og(a)) == CS::Marking) {
            a.minorGC();
            if (c == 0) rec.units_after_slice.push_back(OA::cycleUnits(og(a)));
        }
        if (c == 0) {
            for (void* p : addrs) rec.marked.push_back(OA::isMarked(og(a), p) ? 1 : 0);
            rec.traced = OA::markLiveSum(og(a));
        }
        runToHandoff(a);
    }
    rec.major_live = OA::majorLive(og(a));
    rec.post_sweep = OA::postSweepLive(og(a));
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
    return rec;
}

#if !defined(_WIN32)
/// Runs `fn` in a forked child and returns the child's wait status, for `WIFEXITED` and `WIFSIGNALED`.
///
/// The child exits with the result of `fn`, or with 4 if `fn` throws, and never returns to the test runner. Its stderr
/// is discarded unless the environment variable `ECO_TEST_CHILD_STDERR` is set. If `fork` fails the result is normally
/// 0, which reads as a child that exited with 0.
int runInChild(const std::function<int()>& fn) {
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        if (std::getenv("ECO_TEST_CHILD_STDERR") == nullptr) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) dup2(fd, 2);
        }
        int rc = 3;
        try {
            rc = fn();
        } catch (...) {
            rc = 4;
        }
        _exit(rc);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}
#endif

}  // namespace

// ============================================================================
// Mark entries, the deque, the gang and the configuration
// ============================================================================

/// Checks that an object entry and a chunk entry give back the address and field put in, that an object entry's field
/// becomes 0 when it is too large to store, and that neither entry equals `kEmpty` or `kAbort`.
Testing::TestCase testMarkEntryEncoding(
    "threaded-gc-05b: mark entry encoding round-trips",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        using namespace markwork;
        // Any aligned address below 2^43 will do: an entry only encodes it.
        void* p = reinterpret_cast<void*>(uintptr_t{0x10000001000});
        const uint64_t e = objEntry(p, 12345);
        TEST_ASSERT(!isChunk(e) && entryAddr(e) == p && entryField(e) == 12345);
        TEST_ASSERT(entryField(objEntry(p, kFieldMax + 1)) == 0);   // 0 means the block is not known
        const uint64_t c = chunkEntry(p, 77);
        TEST_ASSERT(isChunk(c) && entryAddr(c) == p && entryField(c) == 77);
        TEST_ASSERT(e != kEmpty && c != kEmpty && e != kAbort && c != kAbort);
    });

/// Checks the order in which `take` and `steal`, both called on one thread, return five entries, and that both then
/// return `kEmpty`.
Testing::TestCase testDequeLifoOwnerFifoThief(
    "threaded-gc-05b: deque is LIFO for the owner, FIFO for a thief",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        markwork::WorkStealingDeque d(4);
        for (uint64_t v = 1; v <= 5; ++v) d.push(v);
        TEST_ASSERT(d.steal() == 1);
        TEST_ASSERT(d.take() == 5);
        TEST_ASSERT(d.steal() == 2);
        TEST_ASSERT(d.take() == 4);
        TEST_ASSERT(d.take() == 3);
        TEST_ASSERT(d.take() == markwork::kEmpty);
        TEST_ASSERT(d.steal() == markwork::kEmpty);
        d.reset();
    });

/// Checks that 1,000,000 entries pushed into a deque that starts with room for 16 come back once each, by `take` and
/// `steal` in turn. One thread makes every call, and all the growth happens before the first entry is removed.
Testing::TestCase testDequeGrowKeepsEntries(
    "threaded-gc-05b: deque growth keeps every entry (1 M, take + steal)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        markwork::WorkStealingDeque d(4);
        const uint64_t n = 1000000;
        for (uint64_t v = 1; v <= n; ++v) d.push(v);
        TEST_ASSERT(d.grows() >= 10);
        std::vector<uint8_t> seen(n + 1, 0);
        uint64_t got = 0;
        for (uint64_t k = 0;; ++k) {
            const uint64_t e = (k & 1) ? d.steal() : d.take();
            if (e == markwork::kEmpty) {
                if (d.emptyApprox()) break;
                continue;
            }
            TEST_ASSERT(e >= 1 && e <= n && seen[e] == 0);
            seen[e] = 1;
            ++got;
        }
        TEST_ASSERT(got == n);
        d.retireOldArrays();
    });

/// Checks 1,000 runs for each member count from 1 to 8: members below the count run once, and the others not at all.
Testing::TestCase testGangRunsEveryMemberOnce(
    "threaded-gc-05b: GCMarkGang runs every member exactly once per run",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& g = gc::GCMarkGang::instance();
        if (g.configured()) g.shutdownForTesting();
        g.configure(8, 0);
        struct Ctx { std::atomic<uint32_t> hits[8]; } ctx;
        for (unsigned n = 1; n <= 8; ++n) {
            for (int r = 0; r < 1000; ++r) {
                for (auto& h : ctx.hits) h.store(0);
                g.run([](void* c, unsigned i) { static_cast<Ctx*>(c)->hits[i].fetch_add(1); },
                      &ctx, n);
                for (unsigned i = 0; i < 8; ++i)
                    TEST_ASSERT(ctx.hits[i].load() == (i < n ? 1u : 0u));
            }
        }
        g.shutdownForTesting();
    });

/// Checks that a run of 4 members in a forked child makes 4 calls, after a run in the parent has started the gang's
/// threads, which the child does not inherit. Checks nothing on Windows.
Testing::TestCase testGangForkChild(
    "threaded-gc-05b: a forked child can run the gang",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        auto& g = gc::GCMarkGang::instance();
        if (g.configured()) g.shutdownForTesting();
        g.configure(4, 0);
        std::atomic<uint32_t> hits{0};
        g.run([](void* c, unsigned) { static_cast<std::atomic<uint32_t>*>(c)->fetch_add(1); },
              &hits, 4);
        TEST_ASSERT(hits.load() == 4);
        const int st = runInChild([]() -> int {
            std::atomic<uint32_t> h{0};
            gc::GCMarkGang::instance().run(
                [](void* c, unsigned) { static_cast<std::atomic<uint32_t>*>(c)->fetch_add(1); },
                &h, 4);
            return h.load() == 4 ? 0 : 1;
        });
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        g.shutdownForTesting();
#endif
    });

/// Checks the defaults of the two marker settings, the parsing of the environment variable's text ("6" is taken, "65"
/// and "x" throw), that `validate` refuses a cap of 0, and that turning bitmap allocation off gives one marker. JSON
/// is not tested, despite the test's name.
Testing::TestCase testMarkThreadsConfig(
    "threaded-gc-05b: gc_mark_threads JSON, env and validation",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig def;
        TEST_ASSERT(def.gc_mark_threads == GC_MARK_THREADS);
        TEST_ASSERT(def.gc_mark_threads_cap == GC_MARK_THREADS_CAP);
        HeapConfig a;
        applyMarkThreadsEnv(a, "6");
        TEST_ASSERT(a.gc_mark_threads == 6);
        bool threw = false;
        try { applyMarkThreadsEnv(a, "65"); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        threw = false;
        try { applyMarkThreadsEnv(a, "x"); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        HeapConfig b;
        b.gc_mark_threads_cap = 0;
        threw = false;
        try { b.validate(); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        HeapConfig c;
        c.old_gen_bitmap_alloc = false;
        c.incremental_mark = false;
        c.gc_mark_threads = 8;
        TEST_ASSERT(OldGenSpace::resolveMarkThreads(c) == 1);
    });

/// Checks that the automatic marker count is the smaller of the cap and `availableCpus`, and that an explicit count is
/// not limited by the cap.
///
/// On Linux it also cuts this thread's CPU affinity to two CPUs, if it has that many, checks that `availableCpus`
/// returns 2, and restores the affinity. A cgroup quota of one CPU or less makes that check fail.
Testing::TestCase testParMarkAutoThreadCount(
    "threaded-gc-05b: auto marker count = min(cap, available CPUs)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig c;
        c.gc_mark_threads = 0;
        c.gc_mark_threads_cap = 64;
        TEST_ASSERT(OldGenSpace::resolveMarkThreads(c) == std::min(64u, gc::availableCpus()));
        c.gc_mark_threads_cap = 3;
        TEST_ASSERT(OldGenSpace::resolveMarkThreads(c) == std::min(3u, gc::availableCpus()));
        c.gc_mark_threads = 5;
        TEST_ASSERT(OldGenSpace::resolveMarkThreads(c) == 5);
#if defined(__linux__)
        cpu_set_t old;
        CPU_ZERO(&old);
        TEST_ASSERT(sched_getaffinity(0, sizeof old, &old) == 0);
        if (CPU_COUNT(&old) >= 2) {
            cpu_set_t two;
            CPU_ZERO(&two);
            int added = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE && added < 2; ++cpu) {
                if (CPU_ISSET(cpu, &old)) { CPU_SET(cpu, &two); ++added; }
            }
            TEST_ASSERT(sched_setaffinity(0, sizeof two, &two) == 0);
            const unsigned got = gc::availableCpus();
            sched_setaffinity(0, sizeof old, &old);
            TEST_ASSERT(got == 2);
        }
#endif
    });

// ============================================================================
// Chunking
// ============================================================================

/// Checks, with 1 and with 4 markers, that a cycle marks every 997th element of the array and the last one, and that
/// the last element still has its value after the handoff. Statistics builds also check the number of chunk entries.
Testing::TestCase testMarkChunkedArrayAllChildren(
    "threaded-gc-05b: a 100,000-element array is marked through chunk entries",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t threads : {1u, 4u}) {
            auto& a = initAllocator(parConfig(threads, 4, /*divisor=*/0));
            const size_t n = 100000;
            std::vector<HPointer> elems(n, alloc::listNil());
            HPointer arr_h;
            {
                StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
                for (size_t i = 0; i < n; ++i) elems[i] = alloc::allocInt(static_cast<i64>(i) * 3);
                const size_t total = sizeof(ElmArray) + n * sizeof(Unboxable);
                ElmArray* a0 = static_cast<ElmArray*>(a.allocate(total, Tag_Array));
                a0->header.size = static_cast<u32>(n);
                a0->length = 0;
                a0->padding = 0;
                a0->header.unboxed = 0;
                for (size_t i = 0; i < n; ++i) alloc::arrayPush(a0, alloc::boxed(elems[i]), true);
                arr_h = a.wrap(a0);
            }
            Root arr(a, arr_h);
            a.minorGC();
            a.minorGC();
            a.minorGC();   // the array, a young large object, is promoted where it lies
            TEST_ASSERT(!og(a).isYoungLarge(a.resolve(arr.h)));
#if ENABLE_GC_STATS
            const uint64_t chunks0 = og(a).getStats().pm.chunks_pushed;
#endif
            startCycle(a);
            while (OA::cycleState(og(a)) == CS::Marking) a.minorGC();
            ElmArray* ap = static_cast<ElmArray*>(a.resolve(arr.h));
            for (size_t i = 0; i < n; i += 997)
                TEST_ASSERT(OA::isMarked(og(a), a.resolve(ap->elements[i].p)));
            TEST_ASSERT(OA::isMarked(og(a), a.resolve(ap->elements[n - 1].p)));
#if ENABLE_GC_STATS
            // A chunk is 1024 elements (`MARK_CHUNK_ELEMS`). The first is scanned with the array, not pushed.
            TEST_ASSERT(og(a).getStats().pm.chunks_pushed - chunks0 == (n + 1023) / 1024 - 1);
#endif
            runToHandoff(a);
            TEST_ASSERT(intValue(a, static_cast<ElmArray*>(a.resolve(arr.h))->elements[n - 1].p) ==
                        static_cast<i64>(n - 1) * 3);
        }
    });

/// Checks that a cycle with 4 markers marks every 101st element of a backing whose live slots are 300 to 4999, and the
/// last one, which also keeps its value. That chunk entries were used is not checked.
Testing::TestCase testMarkChunkedListBacking(
    "threaded-gc-05b: a long list backing with hd > 0 is marked through chunks",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(parConfig(4, 4, /*divisor=*/0));
        const u32 cap = 5000, hd = 300;
        Root lb(a, alloc::listBacking(cap, 0));
        static_cast<ListBacking*>(a.resolve(lb.h))->hd = hd;
        for (u32 i = hd; i < cap; ++i) {
            HPointer v = alloc::allocInt(static_cast<i64>(i));
            static_cast<ListBacking*>(a.resolve(lb.h))->elems[i] = alloc::boxed(v);
        }
        a.minorGC();
        a.minorGC();
        a.minorGC();
        startCycle(a);
        while (OA::cycleState(og(a)) == CS::Marking) a.minorGC();
        ListBacking* p = static_cast<ListBacking*>(a.resolve(lb.h));
        for (u32 i = hd; i < cap; i += 101)
            TEST_ASSERT(OA::isMarked(og(a), a.resolve(p->elems[i].p)));
        TEST_ASSERT(OA::isMarked(og(a), a.resolve(p->elems[cap - 1].p)));
        runToHandoff(a);
        p = static_cast<ListBacking*>(a.resolve(lb.h));
        TEST_ASSERT(intValue(a, p->elems[cap - 1].p) == static_cast<i64>(cap - 1));
    });

/// Checks the schedule of a cycle of T = 6 slices over an array of 40,000 elements: marking is done after the sixth
/// minor and the cycle has ended after the seventh. How the chunks were divided among the slices is not checked.
Testing::TestCase testMarkChunkBudgetSplitsArray(
    "threaded-gc-05b: chunks spread over slices; the handoff stays at t0 + T + 1",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = parConfig(2, 6, /*divisor=*/0);
        cfg.incremental_mark_min_slice_units = 10;
        cfg.validate();
        auto& a = initAllocator(cfg);
        std::vector<HPointer> elems(40000, alloc::listNil());
        HPointer arr_h;
        {
            StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
            for (size_t i = 0; i < elems.size(); ++i) elems[i] = alloc::allocInt(static_cast<i64>(i));
            const size_t total = sizeof(ElmArray) + elems.size() * sizeof(Unboxable);
            ElmArray* a0 = static_cast<ElmArray*>(a.allocate(total, Tag_Array));
            a0->header.size = static_cast<u32>(elems.size());
            a0->length = 0;
            a0->padding = 0;
            a0->header.unboxed = 0;
            for (auto& e : elems) alloc::arrayPush(a0, alloc::boxed(e), true);
            arr_h = a.wrap(a0);
        }
        Root arr(a, arr_h);
        a.minorGC();
        a.minorGC();
        a.minorGC();
        startCycle(a);
        for (uint32_t k = 1; k <= 6; ++k) {
            a.minorGC();
            TEST_ASSERT(OA::cycleK(og(a)) == k);
        }
        TEST_ASSERT(OA::cycleState(og(a)) == CS::HandoffDue);
        a.minorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
    });

// ============================================================================
// Runs and cycles with several markers
// ============================================================================

/// Checks that one cycle with 4 markers gives the same marks, units after each slice and traced bytes as with 1. The
/// live totals are not compared.
Testing::TestCase testParMarkMatchesSerial(
    "threaded-gc-05b: 4 markers mark exactly what 1 marks, slice by slice",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const MarkRecord serial = graphScenario(1, 60000);
        const MarkRecord par = graphScenario(4, 60000);
        TEST_ASSERT(serial.units_after_slice == par.units_after_slice);
        TEST_ASSERT(serial.marked == par.marked);
        TEST_ASSERT(serial.traced == par.traced);
        size_t n_marked = 0;
        for (uint8_t m : serial.marked) n_marked += m;
        TEST_ASSERT(n_marked > 0 && n_marked < serial.marked.size());   // some nodes live, some dead
    });

/// Checks that six runs with fixed budgets, the last large enough to finish, use the same units with 2, 3 and 8 markers
/// as with 1, and leave no work. With 1 marker the first three runs must use exactly their budgets.
Testing::TestCase testParMarkUnitsExactPerSlice(
    "threaded-gc-05b: a run consumes exactly min(budget, remaining) at any N",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        std::vector<uint64_t> ref;
        for (uint32_t threads : {1u, 2u, 3u, 8u}) {
            auto& a = initAllocator(parConfig(threads, 64));
            std::vector<HPointer> roots;
            buildGraph(a, 40000, 99, roots, 30);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            startCycle(a);
            std::vector<uint64_t> seq;
            const int64_t budgets[] = {1, 7, 1000, 1, 250, 1000000000};
            for (int64_t b : budgets) seq.push_back(OA::runMarkers(og(a), b));
            TEST_ASSERT(OA::markStackEmpty(og(a)));
            if (threads == 1) {
                ref = seq;
                TEST_ASSERT(ref[0] == 1 && ref[1] == 7 && ref[2] == 1000);
            } else {
                TEST_ASSERT(seq == ref);
            }
            runToHandoff(a);
            for (auto& r : roots) a.getRootSet().removeRoot(&r);
        }
    });

/// Checks that three cycles with 2, 3 and 8 markers give a `MarkRecord` equal to the one with 1 marker. Mark bits and
/// units are recorded in the first cycle only. The test sets no jitter, despite its name.
Testing::TestCase testParMarkDeterministicAcrossThreadCounts(
    "threaded-gc-05b: three cycles are bit-identical at 1, 2, 3, 8 markers and with jitter",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const MarkRecord ref = graphScenario(1, 30000, 3);
        for (uint32_t threads : {2u, 3u, 8u}) {
            TEST_ASSERT(graphScenario(threads, 30000, 3) == ref);
        }
    });

/// Checks that repeated runs of at most 500 units finish the mark, in more than 3 runs and with no run over its budget.
/// It does not check that the work left was in several deques.
Testing::TestCase testParMarkResumesAcrossSlices(
    "threaded-gc-05b: work left in several deques is resumed by later runs",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(parConfig(4, 64));
        std::vector<HPointer> roots;
        buildGraph(a, 40000, 5, roots, 30);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        startCycle(a);
        int runs = 0;
        uint64_t total = 0;
        while (!OA::markStackEmpty(og(a))) {
            const uint64_t u = OA::runMarkers(og(a), 500);
            TEST_ASSERT(u <= 500);
            total += u;
            TEST_ASSERT(++runs < 100000);
        }
        TEST_ASSERT(runs > 3 && total > 0);
        runToHandoff(a);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Checks that the count of stolen entries rises over a cycle with 4 markers. The steals depend on how the threads are
/// scheduled. Checks nothing in builds without statistics.
Testing::TestCase testParMarkStealingHappens(
    "threaded-gc-05b: a wide root is shared between markers by stealing",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        auto& a = initAllocator(parConfig(4, 4));
        std::vector<HPointer> roots;
        buildGraph(a, 80000, 17, roots, 200);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        const uint64_t steals0 = og(a).getStats().pm.steals;
        startCycle(a);
        runToHandoff(a);
        TEST_ASSERT(og(a).getStats().pm.steals > steals0);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
#endif
    });

/// Checks that with incremental marking off a triggered major is over when its pause ends, and finds the same live
/// bytes with 1 and with 4 markers. Statistics builds also check that only the major with 4 markers was a mark cycle.
Testing::TestCase testParMarkIncrementalOffUsesT0Cycle(
    "threaded-gc-05b: incremental off + 4 markers runs trigger majors as T = 0 cycles",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto scenario = [](uint32_t threads) {
            HeapConfig cfg = parConfig(threads);
            cfg.incremental_mark = false;
            cfg.validate();
            auto& a = initAllocator(cfg);
            std::vector<HPointer> roots;
            buildGraph(a, 30000, 3, roots, 20);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
#if ENABLE_GC_STATS
            const uint64_t cycles0 = og(a).getStats().im.cycles;
#endif
            tlh(a)->test_force_major_trigger_ = true;
            a.minorGC();
            TEST_ASSERT(!OA::cycleActive(og(a)));
#if ENABLE_GC_STATS
            // One marker runs an ordinary stop-the-world major. More need a cycle, here one with no slices.
            TEST_ASSERT(og(a).getStats().im.cycles - cycles0 == (threads > 1 ? 1u : 0u));
#endif
            const size_t live = OA::majorLive(og(a));
            for (auto& r : roots) a.getRootSet().removeRoot(&r);
            return live;
        };
        TEST_ASSERT(scenario(1) == scenario(4));
    });

/// Checks that an explicit major requested during a cycle with 4 markers leaves no cycle running. Statistics builds
/// also check that it made at least one parallel run and finished exactly one cycle early.
Testing::TestCase testParMarkJoinDrainParallel(
    "threaded-gc-05b: an explicit major joins the cycle with a parallel drain",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(parConfig(4, 16));
        std::vector<HPointer> roots;
        buildGraph(a, 30000, 8, roots, 20);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        startCycle(a);
        TEST_ASSERT(OA::markParallel(og(a)));
#if ENABLE_GC_STATS
        const uint64_t runs0 = og(a).getStats().pm.runs;
        const uint64_t joins0 = og(a).getStats().im.finish_join;
#endif
        a.majorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
#if ENABLE_GC_STATS
        TEST_ASSERT(og(a).getStats().pm.runs > runs0);
        TEST_ASSERT(og(a).getStats().im.finish_join == joins0 + 1);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

// ============================================================================
// Negative controls. Each turns on a deliberate fault in a forked child, to show that the fault would be noticed: by a
// check that aborts the child in validating builds, or by a wrong result. An abort is recognised only as death by a
// signal, whichever check raised it. The faults depend on thread timing, hence the repeated attempts. None of them
// checks anything on Windows.
// ============================================================================

/// Checks that leaving marker 1's live bytes out of the merged totals is noticed: the post-sweep live total falls below
/// that of a serial mark or, in validating builds, the child aborts.
Testing::TestCase testParMarkNegativeSkipMergeWorker1(
    "threaded-gc-05b: negative control — skipping marker 1's accumulator is caught",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        const size_t ref_live = [] {
            auto& a = initAllocator(parConfig(1));
            std::vector<HPointer> roots;
            buildGraph(a, 60000, 21, roots, 40);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            startCycle(a);
            runToHandoff(a);
            // This total comes from the merged per-block counts. `majorLive` is summed from the markers before the
            // merge, so it cannot show a skipped one.
            const size_t v = OA::postSweepLive(og(a));
            for (auto& r : roots) a.getRootSet().removeRoot(&r);
            return v;
        }();
        // Under load marker 1 may mark nothing in a cycle, and then skipping it loses nothing. So the child forces
        // cycles until one loses bytes. It exits with 0 when one does, with 1 on a total that is too high, and with 2
        // if 32 cycles lost nothing, in which case the control showed nothing.
        const int st = runInChild([ref_live]() -> int {
            auto& a = initAllocator(parConfig(4));
            std::vector<HPointer> roots;
            buildGraph(a, 60000, 21, roots, 40);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            runToHandoff(a);   // a cycle that the build started finishes without the fault
            og(a).test_skip_merge_worker1_ = true;
            for (int c = 1; c <= 32; ++c) {
                startCycle(a);
                runToHandoff(a);   // validating builds abort here, on bytes left unmerged
                const size_t got = OA::postSweepLive(og(a));
                if (got < ref_live) {
                    std::fprintf(stderr, "    child: caught in forced cycle %d\n", c);
                    return 0;
                }
                if (got != ref_live) return 1;
            }
            return 2;
        });
        if (WIFEXITED(st) && WEXITSTATUS(st) != 0) {
            std::fprintf(stderr, "    DIAG: child exit %d (%s)\n", WEXITSTATUS(st),
                         WEXITSTATUS(st) == 2 ? "marker 1 marked nothing in 32 forced cycles"
                                              : "the skipped accumulator was not seen");
        }
#if ECO_HEAP_VALIDATE
        // The abort at the merge and the child's own comparison both catch the fault, so either is accepted.
        TEST_ASSERT(WIFSIGNALED(st) || (WIFEXITED(st) && WEXITSTATUS(st) == 0));
#else
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
#endif
#endif
    });

/// Checks that marking with 8 markers and mark bits set without atomic operations kills the child in at least one of 20
/// attempts, each with a different graph. Two markers can then both claim one object, and validating builds abort when
/// an entry is scanned twice. Checks nothing in other builds.
Testing::TestCase testParMarkNegativePlainBits(
    "threaded-gc-05b: negative control — non-atomic mark bits are caught by IM10 (probabilistic)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32) && ECO_HEAP_VALIDATE
        int fired = 0;
        for (int attempt = 0; attempt < 20 && fired == 0; ++attempt) {
            const int st = runInChild([attempt]() -> int {
                auto& a = initAllocator(parConfig(8, 4));
                std::vector<HPointer> roots;
                buildGraph(a, 60000, 100 + attempt, roots, 400);
                for (auto& r : roots) a.getRootSet().addRoot(&r);
                og(a).test_plain_bits_parallel_ = true;
                startCycle(a);
                runToHandoff(a);
                return 0;
            });
            if (WIFSIGNALED(st)) ++fired;
        }
        std::printf("    (plain-bit control fired within %s)\n", fired ? "20 attempts" : "NO attempt");
        TEST_ASSERT(fired > 0);
#endif
    });

/// Checks that the number of 3-unit runs needed to finish a mark is the same with 8 markers as with 1, and that this
/// changes when markers may steal without a ticket, since entries may then be scanned uncounted.
///
/// The second part passes if, in one of 10 children, the number of runs differs or, in validating builds, the child
/// dies by a signal.
Testing::TestCase testParMarkNegativeStealWithoutTicket(
    "threaded-gc-05b: negative control — stealing without a ticket breaks exact units",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        // Returns the number of runs, and leaves the units of each in `lastSeq`. `hook` turns the fault on. Unless
        // `to_handoff` is set the cycle is left unfinished, for the next `initAllocator` to discard.
        auto runsUntilEmpty = [](uint32_t threads, bool hook, bool to_handoff) {
            auto& a = initAllocator(parConfig(threads, 64));
            std::vector<HPointer> roots;
            buildGraph(a, 60000, 31, roots, 400);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            og(a).test_steal_without_ticket_ = hook;
            startCycle(a);
            int runs = 0;
            std::vector<uint64_t>& seq = lastSeq();
            seq.clear();
            while (!OA::markStackEmpty(og(a)) && runs < 1000000) {
                seq.push_back(OA::runMarkers(og(a), 3));
                ++runs;
            }
            og(a).test_steal_without_ticket_ = false;
            if (to_handoff) runToHandoff(a);   // validating builds compare entries scanned with units here
            for (auto& r : roots) a.getRootSet().removeRoot(&r);
            return runs;
        };
        const int ref = runsUntilEmpty(1, false, false);
        const std::vector<uint64_t> ref_seq = lastSeq();
        const int got = runsUntilEmpty(8, false, false);
        if (got != ref) {
            const std::vector<uint64_t>& s8 = lastSeq();
            size_t k = 0;
            while (k < ref_seq.size() && k < s8.size() && ref_seq[k] == s8[k]) ++k;
            std::fprintf(stderr, "    DIAG: runs %d vs %d; first divergence at run %zu: "
                "serial %llu, 8 markers %llu (of %zu / %zu runs)\n", ref, got, k,
                (unsigned long long)(k < ref_seq.size() ? ref_seq[k] : 0),
                (unsigned long long)(k < s8.size() ? s8[k] : 0), ref_seq.size(), s8.size());
        }
        TEST_ASSERT(got == ref);
        int broke = 0;
        for (int attempt = 0; attempt < 10 && broke == 0; ++attempt) {
            const int st = runInChild([&]() -> int {
                return runsUntilEmpty(8, true, true) != ref ? 0 : 1;
            });
#if ECO_HEAP_VALIDATE
            if (WIFSIGNALED(st)) ++broke;
#endif
            if (WIFEXITED(st) && WEXITSTATUS(st) == 0) ++broke;
        }
        TEST_ASSERT(broke > 0);
#endif
    });
