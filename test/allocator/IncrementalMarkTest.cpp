// A major collection can be spread over many minor collections, with the program running in between. An object that its
// mark misses, or that is allocated meanwhile without a mark, is freed while still in use, and the damage may show
// only much later. These tests drive such *mark cycles* one minor collection at a time and look at the marks directly.
//
// A cycle begins at the end of a minor collection with a snapshot, *t0*: the old objects that the roots and the young
// objects refer to are queued for marking. Each of the next T minors (`incremental_mark_slices`) ends with a step, and
// the last step finishes the mark. The minor after that is the *handoff*, which frees dead memory and starts the sweep.
// An old object reachable at t0 is marked by the time the mark is complete, whatever the program overwrites meanwhile.
// Anything allocated in the old generation during the cycle is marked at birth, which is called *allocate-black*. A
// cycle can also end early, by a *pressure finish* when the old generation is nearly full, or by a *join* when a
// stop-the-world major is called for.
//
// The fixture. `incrConfig` gives a small heap. It is built in code, because these heaps do not read
// `ECO_HEAP_CONFIG`. With incremental marking on, `startCycle` runs a minor that starts a cycle, so a test knows where
// t0 is. `runToHandoffDue` stops when the mark is complete and nothing has been swept, so that a test can read the
// marks that the cycle made. `Root` keeps an object reachable. Four tests use a *YLOS* object (young large object): a
// large object holding references, kept in old-generation memory but still collected with the young objects. Boxed Ints
// serve as leaves, which compiled programs never make, so every test here opens a `G1SyntheticHeapScope` to turn off
// the checks against them.
//
// What the tests establish:
//
// - Configuration: four JSON keys set their fields (not run on Windows), and `validate` rejects four bad
//   configurations.
// - Pause kinds: `GCPhaseTotals` counts kinds 0 to 5 separately and merges the counts (statistics builds only).
// - The snapshot: a cycle with T = 0 leaves the same live totals as the same heap with incremental marking off
//   (`testIncrT0MatchesStwLiveSet` says when that is a stop-the-world major). A YLOS object held only by a young tuple
//   is marked, and so is an old object held only by a builder.
// - The schedule: with T = 4 the handoff is at the fifth minor after t0, both with a list to mark and with that list
//   dropped.
// - Changes during the cycle: an old object whose root or off-heap word is overwritten after t0 is marked when the
//   mark is complete, and a builder filled during the cycle keeps its elements.
// - Allocation during the cycle: five kinds of old-generation allocation are marked, and cells of uniform blocks
//   (blocks of one cell size) that were free at t0 are not reused before the handoff.
// - Triggers: none is reported when asked for after the minors of a running cycle, and the baseline they measure from
//   leaves out what the cycle allocated.
// - Frees: a dead large body, a dead YLOS object and wholly dead blocks are kept until the handoff.
// - Early ends: an explicit major, an allocation-failure major and heap pressure (statistics builds only) end the
//   cycle. After an allocator reset during a cycle, the new heap can run one.
// - Negative controls: three tests leave out one step of the protocol and expect the damage to show (see `expectHole`).
//
// Builds with `ECO_HEAP_VALIDATE` also run the collector's own checks during these cycles, and a check that fails
// aborts the process.
//
// `ECO_TEST_MARK_THREADS` and `ECO_TEST_CONC_MARK` change how the marking is done, as `incrConfig` says. By default
// background threads mark between the minors.
//
// Among what is not tested: a real allocation failure, which one test imitates by calling the major directly; which
// check aborts the child of a negative control; and a cycle finished early because it put off too many frees.

#include "IncrementalMarkTest.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCStats.hpp"
#include "Heap.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Short name for the test-only access to the old generation's private state.
using OA = OldGenSpaceTestAccess;
/// Short name for where a mark cycle is: `Idle`, `Marking` or `HandoffDue`.
using CS = OldGenSpace::CycleState;

// Code here that builds a list allocates each Int in a statement of its own, before it reads the list's root. C++ does
// not fix the order in which arguments are evaluated, so `cons(boxed(allocInt(v)), r.h, ...)` could copy `r.h` first,
// and then a collection inside `allocInt` could move the list and leave the copy stale.

/// Bytes in a kibibyte.
constexpr size_t KiB = 1024;
/// Bytes in a mebibyte.
constexpr size_t MiB = 1024 * 1024;

/// Returns a validated configuration for a small heap whose mark cycles have `slices` steps. Throws
/// `std::invalid_argument` if a value is out of range.
///
/// Buffers and old-generation pages are 32 KiB, the part of the nursery that takes new objects is two buffers and
/// cannot grow, and objects of 8 KiB or more are large. A marking slice may be as small as one unit, so that the little
/// work of these heaps is spread out. Helper threads for page work are off. `on` sets incremental marking. `divisor` is
/// `large_ptr_nursery_divisor`: 0 sends every large object that holds references to the YLOS.
///
/// `ECO_TEST_MARK_THREADS` sets the number of threads that mark inside a pause; unset, the compiled default stands,
/// which is chosen from the number of CPUs. `ECO_TEST_CONC_MARK` sets `conc_mark`, where 0 marks only inside pauses;
/// unset, the compiled default marks in the background too. Both are read with `atoi`, so text that is no number is 0.
HeapConfig incrConfig(uint32_t slices, bool on = true, uint32_t divisor = 8) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * KiB;
    cfg.nursery_block_count        = 4;
    cfg.nursery_max_block_count    = 4;
    cfg.initial_old_gen_size       = 256 * KiB;
    cfg.max_heap_size              = 256ULL * MiB;
    cfg.large_object_threshold     = 8 * KiB;
    cfg.large_ptr_nursery_divisor  = divisor;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode             = 0;
    cfg.incremental_mark           = on;
    cfg.incremental_mark_slices    = slices;
    cfg.incremental_mark_min_slice_units = 1;
    if (const char* mt = std::getenv("ECO_TEST_MARK_THREADS")) {
        cfg.gc_mark_threads = static_cast<uint32_t>(std::atoi(mt));
    }
    if (const char* cm = std::getenv("ECO_TEST_CONC_MARK")) {
        cfg.conc_mark = static_cast<uint32_t>(std::atoi(cm));
    }
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap. The pointer is valid until the next `initAllocator`, which makes a new heap.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the calling thread's old generation, valid as long as its heap (see `tlh`).
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

#if ENABLE_GC_STATS
/// Returns the mark-cycle counters of the calling thread's old generation, valid as long as its heap (see `tlh`).
const IncrMarkStats& im(Allocator& a) { return og(a).getStats().im; }
#endif

/// A registered root: the collector keeps the object `h` names alive, and updates `h` when it moves the object.
///
/// The slot is registered from construction to destruction, and the allocator must outlive it. It cannot be copied,
/// because the collector holds its address. Assign to `h` to root something else.
struct Root {
    Allocator& a;   ///< Where the slot is registered. Not owned.
    HPointer h;
    /// Roots `v`.
    Root(Allocator& alloc, HPointer v) : a(alloc), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
};

/// Returns the value of the heap Int `hp`. Throws `std::runtime_error` if it resolves to null or to another kind of
/// object.
i64 intValue(Allocator& a, HPointer hp) {
    void* obj = a.resolve(hp);
    if (obj == nullptr || getHeader(obj)->tag != Tag_Int) {
        throw std::runtime_error("expected a heap Int");
    }
    return static_cast<ElmInt*>(obj)->value;
}

/// Returns whether `obj` is a marked object of the old generation. False for an address outside its blocks.
bool marked(Allocator& a, const void* obj) { return OA::isMarked(og(a), obj); }

/// Returns a new Int of value `v` in the old generation. Throws `std::runtime_error` if it was not promoted.
///
/// It runs the minor collections that promote the Int. Call it with no mark cycle running, because those minors would
/// be steps of the cycle. The result is not rooted, so a major collection may free it.
HPointer oldInt(Allocator& a, i64 v) {
    Root r(a, alloc::allocInt(v));
    promoteToOldGen(a);
    if (a.isInNursery(a.resolve(r.h))) throw std::runtime_error("oldInt: not promoted");
    return r.h;
}

/// Allocates `n` Ints that nothing refers to. A GC point.
void churn(size_t n) {
    for (size_t i = 0; i < n; ++i) (void)alloc::allocInt(static_cast<i64>(0x5A5A0000 + i));
}


/// Runs minor collections while the mark cycle is marking. Throws `std::runtime_error` if that takes over 100,000.
///
/// A cycle that keeps to its schedule is then at `HandoffDue`: its mark is complete, and the sweep has not yet cleared
/// any marks. If a step finishes the cycle early, the cycle is over on return.
void runToHandoffDue(Allocator& a) {
    for (int guard = 0; OA::cycleState(og(a)) == CS::Marking; ++guard) {
        if (guard > 100000) throw std::runtime_error("cycle never closed");
        a.minorGC();
    }
}

/// Runs minor collections until no mark cycle is running. Throws `std::runtime_error` if that takes over 100,000.
void runToHandoff(Allocator& a) {
    for (int guard = 0; OA::cycleActive(og(a)); ++guard) {
        if (guard > 100000) throw std::runtime_error("cycle never handed off");
        a.minorGC();
    }
}

/// Runs a minor collection that starts a mark cycle at its end, as if a major trigger had fired. With T = 0 the whole
/// cycle runs in it. With incremental marking off, it runs a stop-the-world major or a cycle with no steps.
///
/// A cycle already running, such as one the heap's own triggers started, is first run to its handoff, so that t0 is in
/// this call.
void startCycle(Allocator& a) {
    runToHandoff(a);
    tlh(a)->test_force_major_trigger_ = true;
    a.minorGC();
}

/// Returns a new tuple `( x, y )`, not rooted. A GC point.
HPointer tupleOf(HPointer x, HPointer y) {
    return alloc::tuple2(alloc::boxed(x), alloc::boxed(y), 0);
}

/// Returns a new array of `n` boxed Ints, in which element `i` is `i * mul`. A GC point. The result is not rooted. The
/// array is a large object only if its size, header included, reaches the large-object threshold.
HPointer makeLargeIntArray(Allocator& alloc, size_t n, i64 mul) {
    std::vector<HPointer> elems(n, alloc::listNil());
    StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
    for (size_t i = 0; i < n; ++i) elems[i] = alloc::allocInt(static_cast<i64>(i) * mul);
    const size_t total = (sizeof(ElmArray) + n * sizeof(Unboxable) + 7) & ~size_t{7};
    ElmArray* a0 = static_cast<ElmArray*>(alloc.allocate(total, Tag_Array));
    a0->header.size = static_cast<u32>(n);
    a0->length = 0;
    a0->padding = 0;
    a0->header.unboxed = 0;
    for (size_t i = 0; i < n; ++i) alloc::arrayPush(a0, alloc::boxed(elems[i]), true);
    return alloc.wrap(a0);
}

/// Throws `std::runtime_error` unless the length of `arr` is `n` and each element `i` is the Int `i * mul`. The message
/// starts with `what`, except when an element is not a heap Int. `arr` must be an array.
void checkLargeIntArray(Allocator& alloc, HPointer arr, size_t n, i64 mul, const char* what) {
    ElmArray* a = static_cast<ElmArray*>(alloc.resolve(arr));
    if (a->length != n) throw std::runtime_error(std::string(what) + ": length");
    for (size_t i = 0; i < n; ++i) {
        if (intValue(alloc, a->elements[i].p) != static_cast<i64>(i) * mul) {
            throw std::runtime_error(std::string(what) + ": element " + std::to_string(i));
        }
    }
}

/// Returns a new String of `chars` copies of the code unit `fill`, not rooted. A GC point. From the large-object
/// threshold up, it is a header object with a separate body.
HPointer bigString(size_t chars, u16 fill) {
    std::vector<u16> buf(chars, fill);
    return alloc::allocString(buf.data(), buf.size());
}

/// Returns the address of the separate body of the large String `s`, and throws `std::runtime_error` if `s` has none.
/// The body does not move. The address is valid until the body is freed.
void* stringBody(Allocator& a, HPointer s) {
    void* h = a.resolve(s);
    if (getHeader(h)->tag != Tag_LargeStringHeader) throw std::runtime_error("not split");
    return largeBodyAddr(static_cast<LargeStringHeader*>(h));
}

#if !defined(_WIN32)
/// Runs `fn` in a forked child, waits for it, and returns the wait status of the child.
///
/// The child exits with the value `fn` returns, or with 4 if `fn` throws. If a signal kills it, as an abort does,
/// `WIFSIGNALED` holds. Its stderr is discarded unless `ECO_TEST_CHILD_STDERR` is set. If `fork` fails,
/// which is not checked, the result means nothing.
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
// Configuration and pause kinds
// ============================================================================

/// Checks the defaults of `incremental_mark` and `incremental_mark_slices`, and that `validate` throws for each of four
/// configurations: no bitmap allocation, a finish fraction no higher than the pressure trigger, a predicted growth
/// below 1, and more than 4096 slices.
///
/// Except on Windows, it also loads a JSON file with five keys and checks the fields. `incremental_mark` is set to true
/// there, its default, so only the other four show that a key was read.
Testing::TestCase testIncrConfigJson(
    "threaded-gc-05a: incremental_mark_* JSON keys and validation",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig def;
        TEST_ASSERT(def.incremental_mark == INCREMENTAL_MARK);
        TEST_ASSERT(def.incremental_mark_slices == INCREMENTAL_MARK_SLICES);
#if !defined(_WIN32)
        auto load = [](const char* json, HeapConfig& out) {
            char path[] = "/tmp/eco-gc05a-cfg-XXXXXX";
            int fd = mkstemp(path);
            TEST_ASSERT(fd >= 0);
            TEST_ASSERT(write(fd, json, std::strlen(json)) ==
                        static_cast<ssize_t>(std::strlen(json)));
            close(fd);
            applyHeapConfigJsonFile(out, path);
            unlink(path);
        };
        HeapConfig a;
        load("{\"incremental_mark\": true, \"incremental_mark_slices\": 7,"
             " \"incremental_mark_min_slice_units\": \"2K\","
             " \"incremental_mark_predict_growth\": 1.5,"
             " \"incremental_mark_finish_fraction\": 0.9}", a);
        TEST_ASSERT(a.incremental_mark);
        TEST_ASSERT(a.incremental_mark_slices == 7);
        TEST_ASSERT(a.incremental_mark_min_slice_units == 2048);
        TEST_ASSERT(a.incremental_mark_predict_growth == 1.5);
        TEST_ASSERT(a.incremental_mark_finish_fraction == 0.9);
        a.validate();
#endif
        auto throws = [](HeapConfig c) {
            try {
                c.validate();
            } catch (const std::invalid_argument&) {
                return true;
            }
            return false;
        };
        HeapConfig b;
        b.incremental_mark = true;
        b.old_gen_bitmap_alloc = false;
        TEST_ASSERT(throws(b));
        HeapConfig c;
        c.incremental_mark_finish_fraction = c.major_gc_global_pressure_fraction;
        TEST_ASSERT(throws(c));
        HeapConfig d;
        d.incremental_mark_predict_growth = 0.5;
        TEST_ASSERT(throws(d));
        HeapConfig e;
        e.incremental_mark_slices = 5000;
        TEST_ASSERT(throws(e));
    });

/// Checks that `addPause` counts each of the kinds 0 to 5 separately, and that `merge` carries the counts over. It adds
/// the pauses by hand and runs no collection. Without `ENABLE_GC_STATS` it checks nothing.
Testing::TestCase testPauseKindsCounted(
    "threaded-gc-05a: pause kinds 0-5 are counted",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        GCPhaseTotals t;
        for (uint8_t k = 0; k < 6; ++k) t.addPause(1000 * k, 10, k);
        for (int k = 0; k < 6; ++k) TEST_ASSERT(t.pause_count_by_kind[k] == 1);
        GCPhaseTotals u;
        u.merge(t);
        for (int k = 0; k < 6; ++k) TEST_ASSERT(u.pause_count_by_kind[k] == 1);
#endif
    });

// ============================================================================
// The t0 snapshot
// ============================================================================

namespace {

/// What `t0Scenario` finds after the major it forces: the old generation's live bytes from the mark, its live baseline
/// for the triggers and its allocated bytes, and the state of the object O.
struct T0Result {
    size_t major_live, post_sweep_live, allocated;
    bool o_marked;
    i64 o_value;   ///< Read through the tuple that holds O.
};

/// Resets the allocator, builds a heap, forces a major collection on it and returns what that left.
///
/// The heap holds one list that is rooted, one that has been dropped, and an old Int O that only a young tuple refers
/// to. If `incremental` is true, the forced major is a mark cycle with T = 0. If it is false, incremental marking is
/// off, and the major is a stop-the-world one only when one thread marks: with more, it is a cycle with no steps as
/// well.
T0Result t0Scenario(bool incremental) {
    auto& a = initAllocator(incrConfig(0, incremental));
    Root keep(a, alloc::listNil());
    Root drop(a, alloc::listNil());
    for (i64 i = 0; i < 3000; ++i) {
        { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
        { const HPointer n = alloc::allocInt(-i); drop.h = alloc::cons(alloc::boxed(n), drop.h, true); }
    }
    a.minorGC();
    a.minorGC();
    drop.h = alloc::listNil();
    HPointer o = oldInt(a, 4242);
    void* o_ptr = a.resolve(o);
    Root x(a, tupleOf(o, o));                    // The only path to O.
    TEST_ASSERT(a.isInNursery(a.resolve(x.h)));
    startCycle(a);
    TEST_ASSERT(!OA::cycleActive(og(a)));
    T0Result r{OA::majorLive(og(a)), OA::postSweepLive(og(a)),
               og(a).getAllocatedBytes(), marked(a, o_ptr), 0};
    Tuple2* t = static_cast<Tuple2*>(a.resolve(x.h));
    r.o_value = intValue(a, t->a.p);
    return r;
}

}  // namespace

/// Checks that `t0Scenario` gives the same live, baseline and allocated bytes with incremental marking on and off, and
/// that O is marked and keeps its value in both. It compares totals, not the sets of marked objects.
///
/// The run with incremental marking off is a stop-the-world major only if one thread marks, as on a machine with one
/// CPU or with `ECO_TEST_MARK_THREADS=1`. Otherwise both runs are mark cycles with no steps, and no stop-the-world
/// major is compared.
Testing::TestCase testIncrT0MatchesStwLiveSet(
    "threaded-gc-05a: T = 0 marks exactly what the STW major marks",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const T0Result stw = t0Scenario(false);
        const T0Result inc = t0Scenario(true);
        TEST_ASSERT(stw.o_marked && inc.o_marked);
        TEST_ASSERT(stw.o_value == 4242 && inc.o_value == 4242);
        TEST_ASSERT(stw.major_live == inc.major_live);
        TEST_ASSERT(stw.post_sweep_live == inc.post_sweep_live);
        TEST_ASSERT(stw.allocated == inc.allocated);
    });

// The next two tests use T = 1 and not 0, so that there is a point where the mark is complete and the handoff has not
// yet begun to sweep. The snapshot does not depend on T.

/// Checks that a YLOS array held only by a young tuple is marked as soon as the cycle has started, and still when the
/// mark is complete, and that its elements are intact after the handoff and after three more minors.
Testing::TestCase testIncrT0YlosCellMarked(
    "threaded-gc-05a: a YLOS object reachable through a young object is marked at t0",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(1, true, /*divisor=*/0));
        HPointer arr0 = makeLargeIntArray(a, 1500, 3);
        Root arr(a, arr0);
        void* arr_ptr = a.resolve(arr.h);
        TEST_ASSERT(og(a).isYoungLarge(arr_ptr));
        Root x(a, tupleOf(arr.h, arr.h));
        arr.h = alloc::listNil();                // Only the tuple holds it now.
        startCycle(a);
        TEST_ASSERT(marked(a, arr_ptr));
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, arr_ptr));
        runToHandoff(a);
        Tuple2* t = static_cast<Tuple2*>(a.resolve(x.h));
        checkLargeIntArray(a, t->a.p, 1500, 3, "YLOS after the cycle");
        for (int k = 0; k < 3; ++k) {
            churn(2000);
            a.minorGC();
        }
        t = static_cast<Tuple2*>(a.resolve(x.h));
        checkLargeIntArray(a, t->a.p, 1500, 3, "YLOS after minors");
    });

/// Checks that an old Int held only by an array still being filled (a builder) is marked when the mark is complete, and
/// keeps its value after the handoff.
Testing::TestCase testIncrT0BuilderChildrenSurvive(
    "threaded-gc-05a: a nursery builder holding the only reference to an old object",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(1));
        HPointer o = oldInt(a, 77);
        void* o_ptr = a.resolve(o);
        Root b(a, alloc::allocArrayBuilder(8));
        alloc::arrayPush(static_cast<ElmArray*>(a.resolve(b.h)), alloc::boxed(o), true);
        startCycle(a);
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, o_ptr));
        runToHandoff(a);
        ElmArray* arr = static_cast<ElmArray*>(a.resolve(b.h));
        TEST_ASSERT(intValue(a, arr->elements[0].p) == 77);
    });

// ============================================================================
// Cycles spread over several minors
// ============================================================================

/// Checks that a cycle with T = 4 and a list of 2000 Ints to mark is still marking after minors 1 to 3, has completed
/// its mark after minor 4, and is over after minor 5. It must do at least 2000 units of marking and, in statistics
/// builds, count four slices and one cycle.
///
/// A second cycle, with the list dropped, must also have completed its mark after minor 4 and be over after minor 5,
/// and its third minor must add no marked units.
Testing::TestCase testIncrScheduleFixed(
    "threaded-gc-05a: the handoff is at minor t0 + T + 1 whatever the progress",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        Root keep(a, alloc::listNil());
        for (i64 i = 0; i < 2000; ++i)
            { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
        a.minorGC();
        a.minorGC();
#if ENABLE_GC_STATS
        const uint64_t slices0 = im(a).slices;
        const uint64_t cycles0 = im(a).cycles;
#endif
        startCycle(a);
        TEST_ASSERT(OA::cycleState(og(a)) == CS::Marking);
        TEST_ASSERT(OA::gcPhase(og(a)) == GCPhase::Marking);
        for (uint32_t k = 1; k <= 3; ++k) {
            a.minorGC();
            TEST_ASSERT(OA::cycleK(og(a)) == k);
            TEST_ASSERT(OA::cycleState(og(a)) == CS::Marking);
        }
        a.minorGC();                                  // k = 4: the last step.
        TEST_ASSERT(OA::cycleState(og(a)) == CS::HandoffDue);
        a.minorGC();                                  // k = 5: the handoff.
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(OA::gcPhase(og(a)) != GCPhase::Marking);
        TEST_ASSERT(OA::prevCycleUnits(og(a)) >= 2000);
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).slices - slices0 == 4);
        TEST_ASSERT(im(a).cycles - cycles0 == 1);
#endif
        // With the list dropped there is little or nothing to mark, and the schedule must not shorten.
        keep.h = alloc::listNil();
        startCycle(a);
        a.minorGC();
        a.minorGC();
        const uint64_t units_after_2 = OA::cycleUnits(og(a));
        a.minorGC();
        TEST_ASSERT(OA::cycleUnits(og(a)) == units_after_2);
        a.minorGC();
        TEST_ASSERT(OA::cycleState(og(a)) == CS::HandoffDue);
        a.minorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
    });

/// Checks that an old Int, held at t0 only by a young tuple, is marked when the mark is complete although the tuple is
/// promoted during the cycle, and that it keeps its value while four rounds of lists are allocated and dropped.
Testing::TestCase testIncrOldReachableOnlyFromSurvivor(
    "threaded-gc-05a: an old object reachable only through a t0 survivor survives",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        HPointer o = oldInt(a, 31337);
        void* o_ptr = a.resolve(o);
        Root x(a, tupleOf(o, o));
        startCycle(a);                       // The snapshot visits the tuple, still young.
        a.minorGC();                         // Promoted marked, so the mark never visits it.
        tenureMerge(a);
        TEST_ASSERT(!a.isInNursery(a.resolve(x.h)));
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, o_ptr));
        runToHandoff(a);
        // Allocate enough to reuse the Int's cell if it had been freed.
        for (int k = 0; k < 4; ++k) {
            Root tmp(a, alloc::listNil());
            for (i64 i = 0; i < 3000; ++i)
                { const HPointer n = alloc::allocInt(i); tmp.h = alloc::cons(alloc::boxed(n), tmp.h, true); }
            a.minorGC();
            a.minorGC();
        }
        Tuple2* t = static_cast<Tuple2*>(a.resolve(x.h));
        TEST_ASSERT(intValue(a, t->a.p) == 31337);
    });

/// Checks that an old Int is marked when the mark is complete, and keeps its value, when the program puts it in a new
/// tuple after t0 and then overwrites the root that held it. Checks too that the next cycle leaves it unmarked once the
/// tuple is dropped.
Testing::TestCase testIncrRootOverwrittenAfterT0(
    "threaded-gc-05a: a root overwritten after t0 cannot lose its old target",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        Root r(a, oldInt(a, 555));
        void* o_ptr = a.resolve(r.h);
        startCycle(a);
        Root n(a, tupleOf(r.h, r.h));
        r.h = alloc::listNil();
        runToHandoffDue(a);                  // The tuple is promoted, already marked, on the way.
        TEST_ASSERT(marked(a, o_ptr));
        runToHandoff(a);
        Tuple2* t = static_cast<Tuple2*>(a.resolve(n.h));
        TEST_ASSERT(intValue(a, t->a.p) == 555);
        n.h = alloc::listNil();
        startCycle(a);
        runToHandoffDue(a);
        TEST_ASSERT(!marked(a, o_ptr));
        runToHandoff(a);
    });

namespace {
/// Heap words kept outside the heap, which the collector finds only through the scanner of `registerTestStore`.
std::vector<uint64_t> g_test_store;
/// Unused: nothing sets it, and the one read discards the value.
bool g_test_store_registered = false;
/// Registers `g_test_store` as roots of the calling thread's heap, by way of an external root scanner. Call it once
/// after each `initAllocator`, which drops the scanner.
void registerTestStore(Allocator& a) {
    (void)g_test_store_registered;
    a.getRootSet().addExternalRootScanner(
        [](RootSet::EvacuateFn f) {
            for (uint64_t& w : g_test_store) f(w);
        },
        "test-incr-store");
}
/// Returns the 64 bits of `h`.
uint64_t bitsOf(HPointer h) {
    uint64_t b;
    std::memcpy(&b, &h, sizeof(b));
    return b;
}
/// Returns the heap word whose bits are `b`.
HPointer hpOf(uint64_t b) {
    HPointer h;
    std::memcpy(&h, &b, sizeof(h));
    return h;
}
}  // namespace

/// Checks what `testIncrRootOverwrittenAfterT0` does, for an old Int that at t0 is held by a word of `g_test_store`. It
/// does not run the second cycle.
Testing::TestCase testIncrExternalStoreOverwrittenAfterT0(
    "threaded-gc-05a: an off-heap store overwritten after t0 cannot lose its old target",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        g_test_store.assign(1, bitsOf(alloc::listNil()));
        registerTestStore(a);
        g_test_store[0] = bitsOf(oldInt(a, 909));
        void* o_ptr = a.resolve(hpOf(g_test_store[0]));
        startCycle(a);
        Root n(a, tupleOf(hpOf(g_test_store[0]), hpOf(g_test_store[0])));
        g_test_store[0] = bitsOf(alloc::listNil());
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, o_ptr));
        runToHandoff(a);
        Tuple2* t = static_cast<Tuple2*>(a.resolve(n.h));
        TEST_ASSERT(intValue(a, t->a.p) == 909);
        g_test_store.clear();
    });

/// Checks that five kinds of old-generation memory allocated during a cycle are marked at once and when the mark is
/// complete: the head of a promoted list, String bodies of 10 KB and 40 KB, a YLOS array, and an Int from
/// `allocatePermanent`. After the handoff the array must be intact, and so must the last unit of the larger String.
///
/// Despite the test's name, these are not all the ways to allocate there: a large object without references is one that
/// is left out.
Testing::TestCase testIncrAllocateBlackEveryEntryPoint(
    "threaded-gc-05a: every old-gen allocation during a cycle is black",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(16, true, /*divisor=*/0));
        Root seed(a, oldInt(a, 1));
        startCycle(a);
        TEST_ASSERT(OA::cycleActive(og(a)));
        // Promotion.
        Root list(a, alloc::listNil());
        for (i64 i = 0; i < 500; ++i)
            { const HPointer n = alloc::allocInt(i); list.h = alloc::cons(alloc::boxed(n), list.h, true); }
        promoteToOldGen(a);
        void* head = a.resolve(list.h);
        TEST_ASSERT(!a.isInNursery(head));
        TEST_ASSERT(marked(a, head));
        // A body smaller than a page, which shares its block with other large objects.
        Root s1(a, bigString(5000, 'a'));
        void* b1 = stringBody(a, s1.h);
        TEST_ASSERT(marked(a, b1));
        // A body larger than a page, which has a block of its own.
        Root s2(a, bigString(20000, 'b'));
        void* b2 = stringBody(a, s2.h);
        TEST_ASSERT(marked(a, b2));
        // A YLOS object.
        Root y(a, makeLargeIntArray(a, 1500, 5));
        void* y_ptr = a.resolve(y.h);
        TEST_ASSERT(og(a).isYoungLarge(y_ptr));
        TEST_ASSERT(marked(a, y_ptr));
        // An object allocated directly in the old generation.
        void* p = a.allocatePermanent(sizeof(ElmInt), Tag_Int);
        static_cast<ElmInt*>(p)->value = 12;
        TEST_ASSERT(marked(a, p));
        TEST_ASSERT(OA::cycleActive(og(a)));
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, a.resolve(list.h)));
        TEST_ASSERT(marked(a, b1) && marked(a, b2) && marked(a, y_ptr) && marked(a, p));
        runToHandoff(a);
        checkLargeIntArray(a, y.h, 1500, 5, "YLOS allocated black");
        TEST_ASSERT(static_cast<u16*>(stringBody(a, s2.h))[19999] == 'b');
    });

/// Checks that cells of uniform blocks that were free at t0 are not given to objects promoted during the cycle, and
/// that at least one is given out after the handoff.
///
/// The first cycle makes the free cells, by dropping every other one of 3000 old Ints. The second is the one tested. If
/// the test fails, its vectors stay registered as roots until the next `initAllocator`.
Testing::TestCase testIncrNoPreT0UniformReuse(
    "threaded-gc-05a: free cells of pre-t0 uniform blocks are not reused mid-cycle",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(8));
        const size_t n = 3000;
        std::vector<HPointer> v(n, alloc::listNil());
        for (auto& h : v) a.getRootSet().addRoot(&h);
        for (size_t i = 0; i < n; ++i) v[i] = alloc::allocInt(static_cast<i64>(i));
        promoteToOldGen(a);
        std::vector<void*> dead;
        for (size_t i = 0; i < n; i += 2) {
            dead.push_back(a.resolve(v[i]));
            v[i] = alloc::listNil();
        }
        startCycle(a);                  // Cycle 1 frees the dropped Ints.
        runToHandoff(a);
        // Only cells whose block is still uniform count. The handoff turns a mostly dead block into a mixed one, whose
        // free cells go on free lists, and a cycle may allocate from those.
        std::unordered_set<void*> dead_uniform;
        for (void* p : dead)
            if (OA::inUniformBlock(og(a), p)) dead_uniform.insert(p);
        TEST_ASSERT(!dead_uniform.empty());   // Otherwise nothing below is tested.
        startCycle(a);                  // Cycle 2 must not reuse those cells.
        std::vector<HPointer> w(1500, alloc::listNil());
        for (auto& h : w) a.getRootSet().addRoot(&h);
        for (size_t i = 0; i < w.size(); ++i) w[i] = alloc::allocInt(static_cast<i64>(i));
        promoteToOldGen(a);
        TEST_ASSERT(OA::cycleActive(og(a)));
        size_t reused = 0;
        for (auto& h : w) if (dead_uniform.count(a.resolve(h))) ++reused;
        TEST_ASSERT(reused == 0);
        runToHandoff(a);
        std::vector<HPointer> z(1500, alloc::listNil());
        for (auto& h : z) a.getRootSet().addRoot(&h);
        for (size_t i = 0; i < z.size(); ++i) z[i] = alloc::allocInt(static_cast<i64>(i));
        promoteToOldGen(a);
        size_t reused_after = 0;
        for (auto& h : z) if (dead_uniform.count(a.resolve(h))) ++reused_after;
        TEST_ASSERT(reused_after > 0);
        for (auto& h : v) a.getRootSet().removeRoot(&h);
        for (auto& h : w) a.getRootSet().removeRoot(&h);
        for (auto& h : z) a.getRootSet().removeRoot(&h);
    });

/// Checks that `evaluateMajorGCTrigger` reports no trigger after any minor of a cycle before the handoff, although the
/// garbage fraction is set so low that the heap's own triggers start the cycle. It is not asked between the minors,
/// while the program allocates.
Testing::TestCase testIncrTriggersSuppressed(
    "threaded-gc-05a: no major trigger fires while a cycle is active",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = incrConfig(4);
        cfg.major_gc_garbage_fraction = 0.0001f;
        cfg.validate();
        auto& a = initAllocator(cfg);
        Root keep(a, alloc::listNil());
        for (i64 i = 0; i < 2000; ++i)
            { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
        for (int k = 0; k < 50 && !OA::cycleActive(og(a)); ++k) {
            churn(1000);
            a.minorGC();
        }
        TEST_ASSERT(OA::cycleActive(og(a)));
        while (OA::cycleActive(og(a))) {
            TEST_ASSERT(OA::trigger(og(a)) == OldGenSpace::MajorGCTriggerReason::None);
            churn(1000);
            a.minorGC();
        }
    });

/// Checks that after a cycle during which a list was promoted, the major's live bytes are those the mark reached, the
/// baseline of the triggers equals them, and the allocated bytes are higher. What the cycle allocated thus counts as
/// allocated since the major, as it would after a stop-the-world major at t0.
Testing::TestCase testIncrLiveBudgetUsesTracedLive(
    "threaded-gc-05a: the LiveBudget reference and trigger baseline exclude allocate-black bytes",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        Root keep(a, alloc::listNil());
        for (i64 i = 0; i < 2000; ++i)
            { const HPointer n = alloc::allocInt(i); keep.h = alloc::cons(alloc::boxed(n), keep.h, true); }
        a.minorGC();
        a.minorGC();
        startCycle(a);
        Root more(a, alloc::listNil());
        for (i64 i = 0; i < 2000; ++i)
            { const HPointer n = alloc::allocInt(i); more.h = alloc::cons(alloc::boxed(n), more.h, true); }
        runToHandoff(a);                           // The new list is promoted on the way.
        TEST_ASSERT(OA::majorLive(og(a)) == OA::cycleTracedLive(og(a)));
        TEST_ASSERT(OA::postSweepLive(og(a)) == OA::majorLive(og(a)));
        TEST_ASSERT(og(a).getAllocatedBytes() > OA::postSweepLive(og(a)));
    });

/// Checks that an array that was an empty builder at t0, and was filled during the cycle with 32 old Ints that nothing
/// else holds afterwards, still has all of them after that cycle and another.
Testing::TestCase testIncrBuilderFilledDuringCycle(
    "threaded-gc-05a: a t0 builder filled during the cycle keeps its elements",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(4));
        const size_t n = 32;
        std::vector<HPointer> olds(n, alloc::listNil());
        for (auto& h : olds) a.getRootSet().addRoot(&h);
        for (size_t i = 0; i < n; ++i) olds[i] = alloc::allocInt(static_cast<i64>(i) * 13);
        a.minorGC();
        a.minorGC();
        Root b(a, alloc::allocArrayBuilder(n));
        startCycle(a);
        for (size_t i = 0; i < n; ++i) {
            alloc::arrayPush(static_cast<ElmArray*>(a.resolve(b.h)), alloc::boxed(olds[i]), true);
            olds[i] = alloc::listNil();            // Only the builder holds it now.
        }
        alloc::clear_builder(getHeader(a.resolve(b.h)));
        runToHandoff(a);
        startCycle(a);
        runToHandoff(a);
        ElmArray* arr = static_cast<ElmArray*>(a.resolve(b.h));
        TEST_ASSERT(arr->length == n);
        for (size_t i = 0; i < n; ++i)
            TEST_ASSERT(intValue(a, arr->elements[i].p) == static_cast<i64>(i) * 13);
        for (auto& h : olds) a.getRootSet().removeRoot(&h);
    });

// ============================================================================
// Frees put off to the handoff
// ============================================================================

/// Checks that when a large String dies during a cycle, its body is put on the list of deferred frees, stays marked,
/// and is not given to a new String of the same size, and that the list is empty after the handoff. It does not check
/// that the body's memory was freed.
Testing::TestCase testIncrDeferredBodyFree(
    "threaded-gc-05a: a body whose header dies mid-cycle is freed at the handoff",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(6));
        Root s(a, bigString(5000, 'x'));
        startCycle(a);
        void* body = stringBody(a, s.h);
        TEST_ASSERT(marked(a, body));
        s.h = alloc::listNil();
        a.minorGC();
        tenureMerge(a);                               // The region nursery finds the death one minor later.
        TEST_ASSERT(OA::cycleActive(og(a)));
        TEST_ASSERT(OA::deferredFrees(og(a)) == 1);
        TEST_ASSERT(marked(a, body));
        Root s2(a, bigString(5000, 'y'));
        TEST_ASSERT(stringBody(a, s2.h) != body);
        runToHandoff(a);
        TEST_ASSERT(OA::deferredFrees(og(a)) == 0);
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).deferred_frees >= 1);
#endif
    });

/// Checks that when a YLOS array dies during a cycle, it is put on the list of deferred frees and stays marked, and
/// that after the handoff the list is empty and the array is unmarked.
Testing::TestCase testIncrDeferredYlosFree(
    "threaded-gc-05a: a YLOS object that dies mid-cycle is freed at the handoff",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(6, true, /*divisor=*/0));
        Root y(a, makeLargeIntArray(a, 1500, 2));
        startCycle(a);
        void* y_ptr = a.resolve(y.h);
        TEST_ASSERT(marked(a, y_ptr));
        y.h = alloc::listNil();
        a.minorGC();
        tenureMerge(a);
        TEST_ASSERT(OA::deferredFrees(og(a)) == 1);
        TEST_ASSERT(marked(a, y_ptr));
        runToHandoff(a);
        TEST_ASSERT(OA::deferredFrees(og(a)) == 0);
        TEST_ASSERT(!marked(a, y_ptr));
    });

/// Checks that a YLOS array that stops being young during a cycle, without moving, is not put on the list of deferred
/// frees, is marked when the mark is complete, and has its elements intact after that cycle and another.
Testing::TestCase testIncrYlosPromotedInPlaceDuringCycle(
    "threaded-gc-05a: a t0 YLOS object promoted in place mid-cycle survives",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(6, true, /*divisor=*/0));
        Root y(a, makeLargeIntArray(a, 1500, 9));
        void* y_ptr = a.resolve(y.h);
        startCycle(a);
        TEST_ASSERT(og(a).isYoungLarge(y_ptr));
        a.minorGC();
        tenureMerge(a);
        TEST_ASSERT(!og(a).isYoungLarge(y_ptr));
        TEST_ASSERT(OA::deferredFrees(og(a)) == 0);
        runToHandoffDue(a);
        TEST_ASSERT(marked(a, y_ptr));
        runToHandoff(a);
        checkLargeIntArray(a, y.h, 1500, 9, "after handoff");
        startCycle(a);
        runToHandoff(a);
        checkLargeIntArray(a, y.h, 1500, 9, "after next cycle");
    });

/// Checks that the number of old-generation blocks does not fall below its value at t0 while a cycle is marking,
/// although a list of 40,000 Ints is already dead then, and that it has fallen below it after the handoff.
Testing::TestCase testIncrNoReleaseDuringCycle(
    "threaded-gc-05a: dead blocks at t0 are released only at the handoff",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(6));
        {
            Root big(a, alloc::listNil());
            for (i64 i = 0; i < 40000; ++i)
                { const HPointer n = alloc::allocInt(i); big.h = alloc::cons(alloc::boxed(n), big.h, true); }
            a.minorGC();
            a.minorGC();
        }
        startCycle(a);
        const size_t blocks_t0 = OA::blockCount(og(a));
        while (OA::cycleState(og(a)) == CS::Marking) {
            TEST_ASSERT(OA::blockCount(og(a)) >= blocks_t0);
            a.minorGC();
        }
        TEST_ASSERT(OA::blockCount(og(a)) >= blocks_t0);
        a.minorGC();                                  // The handoff.
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(OA::blockCount(og(a)) < blocks_t0);
    });

// ============================================================================
// Cycles that end early
// ============================================================================

/// Checks that `majorGC` during a cycle ends the cycle, counts it as joined (statistics builds only), and leaves
/// unmarked an Int that died after t0. The cycle alone would have kept that Int, so this shows that a further mark ran.
Testing::TestCase testIncrJoinOnExplicitMajor(
    "threaded-gc-05a: an explicit major joins the cycle, then runs a STW major",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(8));
        Root o(a, oldInt(a, 64));
        void* o_ptr = a.resolve(o.h);
#if ENABLE_GC_STATS
        const uint64_t joins0 = im(a).finish_join;
#endif
        startCycle(a);
        a.minorGC();
        o.h = alloc::listNil();
        a.majorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).finish_join == joins0 + 1);
#endif
        TEST_ASSERT(!marked(a, o_ptr));
    });

/// Checks that a major with the reason `AllocFailure` ends a running cycle and keeps a rooted Int, and that the heap
/// can run another cycle afterwards. No allocation fails here: the test makes the call that a failed large allocation
/// makes.
Testing::TestCase testIncrJoinOnYlosAllocFailure(
    "threaded-gc-05a: an allocation-failure major joins the cycle",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(incrConfig(8));
        Root keep(a, oldInt(a, 5));
        startCycle(a);
        a.minorGC();
        tlh(a)->majorGC(GCStats::MajorReason::AllocFailure);
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(intValue(a, keep.h) == 5);
        startCycle(a);
        runToHandoff(a);
        TEST_ASSERT(intValue(a, keep.h) == 5);
    });

/// Checks, in statistics builds, that a cycle is counted as finished for pressure by the next minor, when the finish
/// fraction is so low that the old generation already exceeds it. It also checks that a rooted Int keeps its value.
/// Without `ENABLE_GC_STATS` that is all it checks, so there it does not show that the cycle ended.
Testing::TestCase testIncrPressureFinish(
    "threaded-gc-05a: old-gen pressure finishes the cycle early",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = incrConfig(8);
        cfg.major_gc_global_pressure_fraction = 0.0005f;
        cfg.incremental_mark_finish_fraction = 0.0009;   // It must stay above the pressure trigger.
        cfg.validate();
        auto& a = initAllocator(cfg);
        Root keep(a, oldInt(a, 8));
#if ENABLE_GC_STATS
        const uint64_t p0 = im(a).finish_pressure;
#endif
        if (!OA::cycleActive(og(a))) startCycle(a);
        a.minorGC();
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).finish_pressure > p0);
#endif
        TEST_ASSERT(intValue(a, keep.h) == 8);
    });

/// Checks that `initAllocator` during a cycle leaves a heap with no cycle running and no deferred frees, and that a new
/// cycle on it runs to its handoff and keeps a rooted Int. The new heap is a new object, so the first two checks do not
/// test the clean-up of the old one.
Testing::TestCase testIncrResetMidCycle(
    "threaded-gc-05a: an allocator reset mid-cycle drops the cycle",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = incrConfig(6);
        {
            auto& a = initAllocator(cfg);
            Root s(a, bigString(5000, 'r'));
            startCycle(a);
            s.h = alloc::listNil();
            a.minorGC();
            TEST_ASSERT(OA::cycleActive(og(a)));
        }
        auto& a = initAllocator(cfg);
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(OA::deferredFrees(og(a)) == 0);
        Root k(a, oldInt(a, 3));
        startCycle(a);
        runToHandoff(a);
        TEST_ASSERT(intValue(a, k.h) == 3);
    });

// ============================================================================
// Negative controls. Each leaves out one step of the protocol and expects an object to be left unmarked.
// ============================================================================

namespace {
/// Runs `scenario` in a forked child and returns whether the fault it plants showed.
///
/// `scenario` must return 0 if it saw the object unmarked. In an `ECO_HEAP_VALIDATE` build a check of the collector is
/// expected to abort the child instead, so there the result is whether any signal killed it, whatever the cause. On
/// Windows nothing runs and the result is true.
bool expectHole(const std::function<int()>& scenario) {
#if defined(_WIN32)
    (void)scenario;
    return true;
#else
    const int st = runInChild(scenario);
#if ECO_HEAP_VALIDATE
    return WIFSIGNALED(st);
#else
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
#endif
#endif
}
}  // namespace

/// Checks, through `expectHole`, that an old Int held only by a young tuple is left unmarked when the snapshot does not
/// visit the young objects.
Testing::TestCase testIncrNegativeSkipYoungWalk(
    "threaded-gc-05a: negative control — no young walk at t0 loses an object",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        TEST_ASSERT(expectHole([]() -> int {
            auto& a = initAllocator(incrConfig(4));
            HPointer o = oldInt(a, 1);
            void* o_ptr = a.resolve(o);
            Root x(a, tupleOf(o, o));
            tlh(a)->test_snapshot_skip_young_walk_ = true;
            startCycle(a);
            tlh(a)->test_snapshot_skip_young_walk_ = false;
            runToHandoffDue(a);
            const bool m = marked(a, o_ptr);
            runToHandoff(a);                          // A validate build should abort here.
            return m ? 1 : 0;
        }));
    });

/// Checks, through `expectHole`, that an old Int held at t0 only by `g_test_store` is left unmarked when the snapshot
/// leaves out external roots, although a new tuple holds it from then on.
Testing::TestCase testIncrNegativeSkipExternal(
    "threaded-gc-05a: negative control — no external roots at t0 loses an object",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        TEST_ASSERT(expectHole([]() -> int {
            auto& a = initAllocator(incrConfig(4));
            g_test_store.assign(1, bitsOf(alloc::listNil()));
            registerTestStore(a);
            g_test_store[0] = bitsOf(oldInt(a, 2));
            void* o_ptr = a.resolve(hpOf(g_test_store[0]));
            tlh(a)->test_snapshot_skip_external_ = true;
            startCycle(a);
            tlh(a)->test_snapshot_skip_external_ = false;
            Root n(a, tupleOf(hpOf(g_test_store[0]), hpOf(g_test_store[0])));
            g_test_store[0] = bitsOf(alloc::listNil());
            runToHandoffDue(a);
            const bool m = marked(a, o_ptr);
            runToHandoff(a);                          // A validate build should abort here.
            return m ? 1 : 0;
        }));
    });

/// Checks, through `expectHole`, that an Int promoted during a cycle is left unmarked when promotion does not set the
/// mark.
///
/// It uses the semi-space nursery, because the region nursery normally promotes into cells whose marks the switch does
/// not affect.
Testing::TestCase testIncrNegativeSkipAllocateBlack(
    "threaded-gc-05a: negative control — no allocate-black leaves promotions white",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        TEST_ASSERT(expectHole([]() -> int {
            auto& a = initLegacyAllocator(incrConfig(8));
            Root seed(a, oldInt(a, 1));
            startCycle(a);
            OA::setSkipAllocateBlack(og(a), true);
            Root x(a, alloc::allocInt(99));
            promoteToOldGen(a);                       // A validate build should abort here.
            void* p = a.resolve(x.h);
            OA::setSkipAllocateBlack(og(a), false);
            return (!a.isInNursery(p) && !marked(a, p)) ? 0 : 1;
        }));
    });
