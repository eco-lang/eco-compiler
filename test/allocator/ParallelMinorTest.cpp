// A minor collection copies the live objects out of the nursery, and in the semi-space nursery several workers may
// share that copying. If two of them copied one object, or one of them lost an object or left a hole that does not
// parse, a program would see wrong values later, far from the cause. These tests compare the parallel copier with the
// serial one, and check the structures it copies in pieces.
//
// Every test that collects uses the semi-space nursery, not the region nursery that is the default.
// `initLegacyAllocator` replaces the process's heap by one with the settings these tests give it, except that it always
// selects the semi-space nursery. `ECO_GC_MINOR_THREADS` does not change those settings, so each configuration sets the
// worker count itself. Most tests take their settings from `minorConfig`, and several use `minortest::Workload`, a
// repeatable random mutator whose checksum is computed by reading its values back.
//
// A worker copies into a private piece of to-space, called a LAB. When it leaves a LAB, the unused tail is covered by
// a filler, a dead object that lets a walk step over it. The exception is a LAB that is the last thing in to-space when
// the copying ends: its tail is given back instead.
//
// Each test opens a `G1SyntheticHeapScope`, because most of these heaps hold boxed Ints in slots where compiled Elm
// code stores raw ones, and validate builds would otherwise abort at them.
//
// What the tests check:
// - Three settings are read from JSON, and the worker count also from the environment variable's value, and it resolves
//   to the number of workers.
// - The thread gang has at least as many members as the minor collection wants.
// - With 1, 2, 4 and 8 workers a workload ends with the serial copier's checksum and object counts.
// - A long list, two lists with a shared tail, a large array, large Strings and a builder survive parallel minors.
// - Workers steal from each other.
// - A minor runs serially when to-space could overflow, and when little was allocated.
// - The survivors parse, and the fillers among them add up to the nursery's own figure.
// - A forked child can collect.
// - A workload with mark cycles gives the same checksums with 0, 1 and 4 workers.
// - Three deliberate faults each abort a validate build.
//
// The object counts, and the checks that a parallel path or a fallback was really taken, need `ENABLE_GC_STATS`.
//
// Among what is not tested: the region nursery's parallel minor, a collection with `minor_fifo_order` on or
// `minor_prefetch_children` off, and the text of the workload's Strings, which its checksum does not read.

#include "ParallelMinorTest.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#if defined(_WIN32)
#include <filesystem>
#include <random>
#else
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCHelperPool.hpp"
#include "HeapConfigJson.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"
#include "HeapHelpers.hpp"
#include "MinorWorkload.hpp"
#include "NurserySpace.hpp"

#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <csignal>
#include <functional>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Writes `body` to a new file in the temporary directory (`/tmp`, except on Windows) and returns its path. The caller
/// must delete the file. A failure to create it fails the test, as does a failure to write it, except on Windows, where
/// an error in flushing the text is not noticed.
std::string writeTempJson(const std::string& body) {
#if defined(_WIN32)
    // Windows has no `mkstemp`.
    const std::string path = (std::filesystem::temp_directory_path() /
                              ("eco-minor-cfg-" + std::to_string(std::random_device{}()) + ".json"))
                                 .string();
    std::ofstream out(path, std::ios::binary);
    out << body;
    TEST_ASSERT(out.good());
    return path;
#else
    char path[] = "/tmp/eco-minor-cfg-XXXXXX";
    const int fd = mkstemp(path);
    TEST_ASSERT(fd >= 0);
    TEST_ASSERT(write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size()));
    close(fd);
    return path;
#endif
}

}  // namespace

/// Checks that the worker count, its cap and `minor_parallel_min_bytes` are read from a JSON file, that a value for
/// `ECO_GC_MINOR_THREADS` replaces the file's worker count, that a null value leaves it, and that "65" and "x" are
/// refused. The file also gives the LAB size and prefetching, but with their default values, so the test would pass if
/// those two were not read.
///
/// Also checks the count these resolve to: the one asked for; for 0, the smaller of the cap and the CPUs available; and
/// 1 without bitmap allocation. Last, `HeapConfig::validate` must refuse a LAB size of 1,000 bytes, which is below the
/// minimum. The variable itself is never set or read.
Testing::TestCase testMinorThreadsConfigParse(
    "threaded-gc-06: gc_minor_threads parses from JSON and env; 0 = auto honours the cap",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig c;
        TEST_ASSERT(c.gc_minor_threads == GC_MINOR_THREADS);
        const std::string p = writeTempJson(
            "{\"gc_minor_threads\": 6, \"gc_minor_threads_cap\": 3, \"minor_lab_bytes\": \"8K\","
            " \"minor_parallel_min_bytes\": \"1M\", \"minor_prefetch_children\": true}");
        applyHeapConfigJsonFile(c, p.c_str());
        std::remove(p.c_str());
        c.validate();
        TEST_ASSERT(c.gc_minor_threads == 6);
        TEST_ASSERT(c.gc_minor_threads_cap == 3);
        TEST_ASSERT(c.minor_lab_bytes == 8 * 1024);
        TEST_ASSERT(c.minor_parallel_min_bytes == 1024 * 1024);
        TEST_ASSERT(c.minor_prefetch_children);
        applyMinorThreadsEnv(c, "4");
        TEST_ASSERT(c.gc_minor_threads == 4);
        applyMinorThreadsEnv(c, nullptr);             // the variable is unset
        TEST_ASSERT(c.gc_minor_threads == 4);
        bool threw = false;
        try { applyMinorThreadsEnv(c, "65"); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        threw = false;
        try { applyMinorThreadsEnv(c, "x"); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        c.old_gen_bitmap_alloc = true;
        TEST_ASSERT(OldGenSpace::resolveMinorThreads(c) == 4);
        c.gc_minor_threads = 0;
        TEST_ASSERT(OldGenSpace::resolveMinorThreads(c) == std::min(3u, gc::availableCpus()));
        c.old_gen_bitmap_alloc = false;
        TEST_ASSERT(OldGenSpace::resolveMinorThreads(c) == 1);
        HeapConfig bad;
        bad.minor_lab_bytes = 1000;
        threw = false;
        try { bad.validate(); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
    });

/// Checks that a heap with 2 marking threads and 6 minor workers reports 6 minor workers, and that `ensureGang` then
/// gives a gang of at least 6 members. The gang belongs to the process and is not made smaller, so one that an earlier
/// test left larger passes too.
Testing::TestCase testGangSizedForMinorAndMark(
    "threaded-gc-06: the gang is sized for max(gc_mark_threads, gc_minor_threads)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = pressureHeapConfig();
        cfg.max_heap_size = 512ULL * 1024 * 1024;
        cfg.gc_mark_threads = 2;
        cfg.gc_minor_threads = 6;
        cfg.validate();
        auto& a = initLegacyAllocator(cfg);
        OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
        TEST_ASSERT(og.minorThreads() == 6);
        gc::GCMarkGang& g = og.ensureGang();
        TEST_ASSERT(g.configured() && g.members() >= 6);
    });

// ============================================================================
// The parallel copier
// ============================================================================

namespace {

/// The accessor for the nursery's private state.
using NTA = NurserySpaceTestAccess;
/// The accessor for the old generation's private state.
using OA = OldGenSpaceTestAccess;

/// Builds the configuration most tests here use, with `threads` minor workers. 0 asks for the automatic count.
///
/// Each half of the nursery is 1 MiB, which leaves room for the LABs of 8 workers, at 4 KiB each. A minor is never too
/// small to run in parallel, and page work is not given to a helper thread. The environment variable
/// `ECO_TEST_CONC_MARK`, if set, replaces the concurrent-marking mode.
HeapConfig minorConfig(uint32_t threads) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 64;
    cfg.nursery_max_block_count    = 64;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 512ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc       = true;
    cfg.gc_thread_mode             = 0;
    cfg.gc_minor_threads           = threads;
    cfg.minor_lab_bytes            = 4096;
    cfg.minor_parallel_min_bytes   = 0;
    if (const char* cm = std::getenv("ECO_TEST_CONC_MARK")) cfg.conc_mark = static_cast<uint32_t>(std::atoi(cm));
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap, which is null if it has none. The pointer is valid until the allocator is next
/// reset, as each `initLegacyAllocator` does.
ThreadLocalHeap* heapOf(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the nursery of the calling thread's heap, which must exist. The reference is valid as long as the pointer
/// from `heapOf`.
NurserySpace& nurseryOf(Allocator& a) { return heapOf(a)->getNursery(); }

/// Replaces the heap by one with the settings of `minorConfig`, and returns the process's allocator.
///
/// With `threads` 0 its minors use the serial copier. With 1 they use the parallel copier with one worker, which
/// happens only because a test switch forces it. With more they use the parallel copier with that many. In either
/// parallel case, a minor whose copies might overflow to-space still runs serially.
Allocator& initMinor(uint32_t threads) {
    auto& a = initLegacyAllocator(minorConfig(threads == 0 ? 1 : threads));
    nurseryOf(a).test_force_parallel_engine_ = threads == 1;
    return a;
}

/// What one run of the workload produced. Apart from `checksum`, the members come from the collector's statistics and
/// stay 0 without `ENABLE_GC_STATS`.
struct Counts {
    // `survived` and `promoted` count objects, `parallel` counts the minors the parallel copier ran, and `fillers` is
    // in bytes and is not compared by any test.
    uint64_t checksum = 0, survived = 0, promoted = 0, minors = 0, parallel = 0, fillers = 0;
    // Hashes of the bytes that survived and that were promoted, over the object tags in order.
    uint64_t surv_by_tag = 0, prom_by_tag = 0;
};

/// Runs `steps` steps of a 128-slot workload seeded with `seed`, then one more minor, on a new heap made by
/// `initMinor(threads)`, and returns its counts.
Counts workloadCounts(uint32_t threads, uint64_t seed, size_t steps) {
    auto& a = initMinor(threads);
    Counts c;
    {
        minortest::Workload w(a, 128, seed);
        w.run(steps);
        a.minorGC();
        c.checksum = w.checksum();
    }
#if ENABLE_GC_STATS
    const GCStats& st = nurseryOf(a).getStats();
    c.survived = st.objects_survived;
    c.promoted = st.objects_promoted;
    c.minors = st.minor_gc_count;
    c.parallel = st.pmin.minors_parallel;
    c.fillers = st.pmin.filler_bytes_total;
    for (int i = 0; i < GCStats::NUM_ALLOC_TAGS; ++i) {
        c.surv_by_tag = c.surv_by_tag * 1000003 + st.survived_bytes_by_tag[i];
        c.prom_by_tag = c.prom_by_tag * 1000003 + st.promoted_bytes_by_tag[i];
    }
#endif
    nurseryOf(a).test_force_parallel_engine_ = false;
    return c;
}

/// Returns the sum of the list `l`. Each cell must be a `Cons` whose head is a boxed Int, which is not checked.
int64_t sumIntList(HPointer l) {
    int64_t s = 0;
    while (l.ptr_ind == 0 && l.ptr != 0) {
        Cons* c = static_cast<Cons*>(AllocatorTestAccess::fromPointer(l));
        HPointer h = c->head.p;
        s += static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(h))->value;
        l = c->tail;
    }
    return s;
}

}  // namespace

/// Checks, for two seeds, that 80,000 workload steps with 1, 2, 4 and 8 workers end with the checksum of the serial
/// copier, and with the same number of minors, objects survived and promoted, and bytes of each by object tag.
///
/// With `ENABLE_GC_STATS` it also checks that the parallel copier ran in those runs and not in the serial one, and that
/// there were more than 10 minors. Without it only the checksums are compared.
Testing::TestCase testEngineMatchesSerialObjectCounters(
    "threaded-gc-06: the parallel engine reproduces the serial object counters (1..8 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint64_t seed : {11ull, 12ull}) {
            const Counts ref = workloadCounts(0, seed, 80000);
            TEST_ASSERT(ref.parallel == 0);
            for (uint32_t n : {1u, 2u, 4u, 8u}) {
                const Counts c = workloadCounts(n, seed, 80000);
                if (c.checksum != ref.checksum || c.survived != ref.survived ||
                    c.promoted != ref.promoted || c.minors != ref.minors ||
                    c.surv_by_tag != ref.surv_by_tag || c.prom_by_tag != ref.prom_by_tag) {
                    std::fprintf(stderr, "n=%u seed=%llu: survived %llu/%llu promoted %llu/%llu "
                                 "minors %llu/%llu checksum %d\n", n, (unsigned long long)seed,
                                 (unsigned long long)c.survived, (unsigned long long)ref.survived,
                                 (unsigned long long)c.promoted, (unsigned long long)ref.promoted,
                                 (unsigned long long)c.minors, (unsigned long long)ref.minors,
                                 (int)(c.checksum == ref.checksum));
                    TEST_FAIL("object counters differ from the serial reference");
                }
#if ENABLE_GC_STATS
                TEST_ASSERT(c.parallel > 0);
                TEST_ASSERT(ref.minors > 10);
#endif
            }
        }
    });

/// Checks the sum of a 100,000-cell list of boxed Ints after each of two minors, with 1 and with 4 workers, and that
/// its first cell has then left the nursery. More minors run while the list is built.
///
/// A worker copies a list in runs of limited length. With `ENABLE_GC_STATS` the test checks that at least one run
/// reached the limit and was split.
Testing::TestCase testEngineLongListRuns(
    "threaded-gc-06: a 100,000-cell list survives in spine runs (1, 4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t n : {1u, 4u}) {
            auto& a = initMinor(n);
            HPointer l = alloc::listNil();
            a.getRootSet().addRoot(&l);
            int64_t expect = 0;
            for (int64_t i = 0; i < 100000; ++i) {
                const HPointer x = alloc::allocInt(i);
                l = alloc::cons(alloc::boxed(x), l, true);
                expect += i;
            }
            a.minorGC();
            TEST_ASSERT(sumIntList(l) == expect);
#if ENABLE_GC_STATS
            TEST_ASSERT(nurseryOf(a).getStats().pmin.spine_splits > 0);
#endif
            a.minorGC();   // the second minor to find the first cell promotes it
            TEST_ASSERT(sumIntList(l) == expect);
            TEST_ASSERT(!NTA::contains(nurseryOf(a), AllocatorTestAccess::fromPointer(l)));
            a.getRootSet().removeRoot(&l);
            nurseryOf(a).test_force_parallel_engine_ = false;
        }
    });

/// Checks, after each of three minors with 4 workers, that two lists built on one 1,000-cell tail still reach the same
/// cell where the tail begins, and that each list has its original sum. If the tail were copied twice, there could be
/// two such cells.
Testing::TestCase testEngineSharedTailList(
    "threaded-gc-06: two lists sharing a 1,000-cell tail keep one tail (4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(4);
        HPointer tail = alloc::listNil(), l1 = alloc::listNil(), l2 = alloc::listNil();
        a.getRootSet().addRoot(&tail);
        a.getRootSet().addRoot(&l1);
        a.getRootSet().addRoot(&l2);
        for (int i = 0; i < 1000; ++i) { const HPointer x = alloc::allocInt(i); tail = alloc::cons(alloc::boxed(x), tail, true); }
        l1 = tail; l2 = tail;
        for (int i = 0; i < 500; ++i) { const HPointer x = alloc::allocInt(1); l1 = alloc::cons(alloc::boxed(x), l1, true); }
        for (int i = 0; i < 700; ++i) { const HPointer x = alloc::allocInt(2); l2 = alloc::cons(alloc::boxed(x), l2, true); }
        tail = alloc::listNil();
        for (int g = 0; g < 3; ++g) {
            a.minorGC();
            HPointer p1 = l1, p2 = l2;
            for (int i = 0; i < 500; ++i) p1 = static_cast<Cons*>(AllocatorTestAccess::fromPointer(p1))->tail;
            for (int i = 0; i < 700; ++i) p2 = static_cast<Cons*>(AllocatorTestAccess::fromPointer(p2))->tail;
            TEST_ASSERT(AllocatorTestAccess::fromPointer(p1) == AllocatorTestAccess::fromPointer(p2));
            TEST_ASSERT(sumIntList(l1) == 500 + 499500);
            TEST_ASSERT(sumIntList(l2) == 1400 + 499500);
        }
        a.getRootSet().removeRoot(&tail);
        a.getRootSet().removeRoot(&l1);
        a.getRootSet().removeRoot(&l2);
    });

/// Checks the length and every element of an array of 16,000 boxed Ints after two minors with 4 workers.
///
/// A worker that scans a long array divides it into chunks that others can take. With `ENABLE_GC_STATS` the test checks
/// that at least one chunk was made, but not that another worker took it.
Testing::TestCase testEngineChunkedArray(
    "threaded-gc-06: a 16,000-element boxed array is scanned in chunks (4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(4);
        std::vector<HPointer> elems(16000, alloc::listNil());
        HPointer arr = alloc::listNil();
        {
            StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
            for (size_t i = 0; i < elems.size(); ++i) elems[i] = alloc::allocInt(static_cast<i64>(i));
            arr = alloc::arrayFromPointers(elems);
        }
        a.getRootSet().addRoot(&arr);
#if ENABLE_GC_STATS
        const uint64_t ch0 = nurseryOf(a).getStats().pmin.chunks;
#endif
        a.minorGC();
        a.minorGC();
        ElmArray* ar = static_cast<ElmArray*>(AllocatorTestAccess::fromPointer(arr));
        TEST_ASSERT(ar->length == 16000);
        for (u32 i = 0; i < ar->length; ++i)
            TEST_ASSERT(static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(ar->elements[i].p))->value == static_cast<i64>(i));
#if ENABLE_GC_STATS
        TEST_ASSERT(nurseryOf(a).getStats().pmin.chunks > ch0);
#endif
        a.getRootSet().removeRoot(&arr);
    });

/// Returns a copy of the units of the String `hp`, which must be a `Tag_String` leaf or a `Tag_LargeStringHeader`; any
/// other tag fails the test.
static std::u16string readU16(HPointer hp) {
    void* o = AllocatorTestAccess::fromPointer(hp);
    Header* h = getHeader(o);
    TEST_ASSERT(h->tag == Tag_String || h->tag == Tag_LargeStringHeader);
    return std::u16string(reinterpret_cast<const char16_t*>(flatStringChars(o)), h->size);
}

/// Checks the contents of two Strings of about 40,000 units after each of four minors with 4 workers, and that the
/// first keeps its object tag.
///
/// Strings of this size are over the large-object threshold, so each is a small header object that names a separate
/// body, which never moves. The test does not check that a header was promoted, nor that the tag is the header's.
Testing::TestCase testEngineLargeBodies(
    "threaded-gc-06: split-header strings survive and promote in a parallel minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(4);
        std::u16string big(40000, u'x');
        for (size_t i = 0; i < big.size(); i += 97) big[i] = static_cast<char16_t>(u'a' + (i % 26));
        HPointer s1 = alloc::allocString(big);
        a.getRootSet().addRoot(&s1);
        HPointer s2 = alloc::allocString(big + u"y");
        a.getRootSet().addRoot(&s2);
        const uint32_t tag0 = getHeader(AllocatorTestAccess::fromPointer(s1))->tag;
        for (int g = 0; g < 4; ++g) {
            for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);   // garbage
            a.minorGC();
            TEST_ASSERT(getHeader(AllocatorTestAccess::fromPointer(s1))->tag == tag0);
            TEST_ASSERT(readU16(s1) == big);
            TEST_ASSERT(readU16(s2) == big + u"y");
        }
        a.getRootSet().removeRoot(&s1);
        a.getRootSet().removeRoot(&s2);
    });

/// Checks, after each of three minors with 4 workers, that a rooted array marked as a builder is still in the nursery,
/// still marked, and still of age 0. A builder is an object that is still being filled, which must not be promoted.
Testing::TestCase testEngineBuilderStaysYoung(
    "threaded-gc-06: a builder object survives parallel minors young (age 0)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(4);
        HPointer b = alloc::allocArrayBuilder(16);
        a.getRootSet().addRoot(&b);
        for (int g = 0; g < 3; ++g) {
            for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
            a.minorGC();
            void* o = AllocatorTestAccess::fromPointer(b);
            TEST_ASSERT(NTA::contains(nurseryOf(a), o));
            TEST_ASSERT(getHeader(o)->builder == 1 && getHeader(o)->age == 0);
        }
        alloc::clear_builder(getHeader(AllocatorTestAccess::fromPointer(b)));
        a.getRootSet().removeRoot(&b);
    });

/// Checks that, with 4 workers and a root that is an array of 50,000 tuples, some worker steals work in one of up to 20
/// attempts. Each attempt builds a new array and then requests a minor, and only steals in that minor count. This needs
/// `ENABLE_GC_STATS`; without it the test makes one attempt and does not look for a steal.
///
/// After that minor, each attempt also checks that both fields of every tuple refer to one Int, which has the right
/// value.
Testing::TestCase testParMinorStealing(
    "threaded-gc-06: a single wide root is shared by stealing (4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(4);
        // Whether another worker steals before the one that has the root finishes alone is a scheduling race, not a
        // property of the collector: the parallel phase is short, and on a machine with fewer free CPUs than workers a
        // helper may not be scheduled before it ends. So each attempt builds a new root, and the first steal ends the
        // loop.
        // The number of attempts without a steal after which the test fails.
        constexpr int kAttempts = 20;
#if ENABLE_GC_STATS
        bool stole = false;
#endif
        for (int attempt = 0; attempt < kAttempts; ++attempt) {
            std::vector<HPointer> elems(50000, alloc::listNil());
            HPointer arr = alloc::listNil();
            {
                StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
                for (size_t i = 0; i < elems.size(); ++i) {
                    const HPointer x = alloc::allocInt(static_cast<i64>(i));
                    elems[i] = alloc::tuple2(alloc::boxed(x), alloc::boxed(x), 0);
                }
                arr = alloc::arrayFromPointers(elems);
            }
            a.getRootSet().addRoot(&arr);
#if ENABLE_GC_STATS
            const uint64_t st0 = nurseryOf(a).getStats().pmin.steals;
            a.minorGC();
            stole = nurseryOf(a).getStats().pmin.steals > st0;
#else
            a.minorGC();
#endif
            ElmArray* ar = static_cast<ElmArray*>(AllocatorTestAccess::fromPointer(arr));
            for (u32 i = 0; i < ar->length; ++i) {
                Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(ar->elements[i].p));
                TEST_ASSERT(static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(t->a.p))->value == static_cast<i64>(i));
                TEST_ASSERT(t->a.p.ptr == t->b.p.ptr);
            }
            a.getRootSet().removeRoot(&arr);
#if ENABLE_GC_STATS
            if (stole) break;
#else
            break;   // there is no steal count to wait for
#endif
        }
#if ENABLE_GC_STATS
        TEST_ASSERT(stole);
#endif
    });

/// Checks that a minor runs serially, is counted as doing so for lack of space, and leaves no filler, when the workers'
/// LABs could overflow to-space. Without `ENABLE_GC_STATS` it checks nothing.
Testing::TestCase testParMinorFallbackSpace(
    "threaded-gc-06: a minor whose survivors could overflow LAB slack runs serially",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = minorConfig(4);
        cfg.minor_lab_bytes = 256 * 1024;      // four LABs fill a 1 MiB half, whatever survives
        cfg.validate();
        auto& a = initLegacyAllocator(cfg);
#if ENABLE_GC_STATS
        const uint64_t s0 = nurseryOf(a).getStats().pmin.serial_space;
        for (int i = 0; i < 200000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
        TEST_ASSERT(nurseryOf(a).getStats().pmin.serial_space > s0);
        TEST_ASSERT(NTA::fillerBytes(nurseryOf(a)) == 0);
#endif
    });

/// Checks that a minor after only 1,000 Ints, far below a 64 MiB `minor_parallel_min_bytes`, is counted as serial for
/// being small and not as parallel. Without `ENABLE_GC_STATS` it checks nothing.
Testing::TestCase testParMinorFallbackSmall(
    "threaded-gc-06: below minor_parallel_min_bytes a minor runs serially",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = minorConfig(4);
        cfg.minor_parallel_min_bytes = 64ULL * 1024 * 1024;
        cfg.validate();
        auto& a = initLegacyAllocator(cfg);
#if ENABLE_GC_STATS
        const uint64_t s0 = nurseryOf(a).getStats().pmin.serial_small;
        const uint64_t p0 = nurseryOf(a).getStats().pmin.minors_parallel;
        for (int i = 0; i < 1000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
        TEST_ASSERT(nurseryOf(a).getStats().pmin.serial_small > s0);
        TEST_ASSERT(nurseryOf(a).getStats().pmin.minors_parallel == p0);
#endif
    });

/// Checks, after each of 20 minors requested in a workload with 8 workers, that the survivors can be walked from object
/// to object and that the fillers met add up to the nursery's own figure.
///
/// `forEachSurvivor` makes the walk, skips the fillers itself, and asserts that it ends exactly at the bump pointer.
/// The test's comparison of bytes amounts to a comparison of filler bytes, which `forEachSurvivor` also asserts. With
/// `ENABLE_GC_STATS` the test also checks that a parallel minor ran. The final checksum is not compared with anything:
/// it only reads the values back.
Testing::TestCase testParMinorFillersParse(
    "threaded-gc-06: after a parallel minor the survivor prefix parses and counts object bytes",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initMinor(8);
        minortest::Workload w(a, 256, 99);
        for (int g = 0; g < 20; ++g) {
            w.run(3000);
            a.minorGC();
            size_t bytes = 0;
            const size_t n = nurseryOf(a).forEachSurvivor([](void* o) {
                TEST_ASSERT(getHeader(o)->tag != Tag_Free);
            }, &bytes);
            TEST_ASSERT(bytes == NTA::objectBytesAllocated(nurseryOf(a)));
            (void)n;
        }
#if ENABLE_GC_STATS
        TEST_ASSERT(nurseryOf(a).getStats().pmin.minors_parallel > 0);
#endif
        (void)w.checksum();
    });

/// Checks that a child forked after a minor with 4 workers can run a workload, collect and read its values back, and
/// exits with status 0. The parent's gang threads do not exist in the child.
///
/// It does not check that the child's minors were parallel, or the values. On Windows it checks nothing.
Testing::TestCase testParMinorForkChild(
    "threaded-gc-06: a forked child runs parallel minors",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        auto& a = initMinor(4);
        for (int i = 0; i < 50000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
        const pid_t pid = fork();
        if (pid == 0) {
            int ok = 1;
            try {
                minortest::Workload w(a, 64, 5);
                w.run(20000);
                a.minorGC();
                (void)w.checksum();
            } catch (...) { ok = 0; }
            _exit(ok ? 0 : 3);
        }
        int status = 0;
        TEST_ASSERT(waitpid(pid, &status, 0) == pid);
        TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
    });

namespace {
/// Runs a workload while mark cycles run, on a new heap, and returns a hash of the checksums taken along the way and at
/// the end. `threads` means what it means to `initMinor`.
///
/// There are 90 rounds, each of 2,500 steps and a minor. Every 15th round, starting with the first, asks for a mark
/// cycle unless one is running. Two background threads mark, so minors may promote objects while they do. A cycle still
/// running after the last round is finished before the last checksum. If `cycles_out` is not null, it receives the
/// number of cycles asked for.
uint64_t cycleWorkload(uint32_t threads, uint64_t* cycles_out) {
    HeapConfig cfg = minorConfig(threads == 0 ? 1 : threads);
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = 6;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads = 2;
    cfg.conc_mark = 2;
    cfg.conc_mark_threads = 2;
    cfg.conc_mark_assist_lag = 1;
    cfg.validate();
    auto& a = initLegacyAllocator(cfg);
    nurseryOf(a).test_force_parallel_engine_ = threads == 1;
    ThreadLocalHeap* h = heapOf(a);
    uint64_t sum = 0, cycles = 0;
    {
        minortest::Workload w(a, 128, 77);
        for (int g = 0; g < 90; ++g) {
            w.run(2500);
            if (g % 15 == 0 && !OA::cycleActive(h->getOldGen())) {
                h->test_force_major_trigger_ = true;
                ++cycles;
            }
            a.minorGC();
            if (g % 10 == 0) sum = sum * 31 + w.checksum();
        }
        while (OA::cycleActive(h->getOldGen())) a.minorGC();
        sum = sum * 31 + w.checksum();
    }
    nurseryOf(a).test_force_parallel_engine_ = false;
    if (cycles_out) *cycles_out = cycles;
    return sum;
}
}  // namespace

/// Checks that `cycleWorkload` returns the same hash with the serial copier and with 1 and 4 parallel workers.
///
/// The serial run must have asked for at least 5 mark cycles. That counts requests, not cycles that ran, and nothing
/// checks that a minor overlapped the background marking.
Testing::TestCase testParMinorDuringCycle(
    "threaded-gc-06: parallel minors under a running concurrent mark cycle keep every value",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        uint64_t cycles = 0;
        const uint64_t ref = cycleWorkload(0, &cycles);
        TEST_ASSERT(cycles >= 5);
        for (uint32_t n : {1u, 4u}) TEST_ASSERT(cycleWorkload(n, nullptr) == ref);
    });

// ============================================================================
// Deliberate faults, which the checks of a validate build must catch
// ============================================================================

namespace {
#if ECO_HEAP_VALIDATE && !defined(_WIN32)
/// Returns whether a forked child is ended by `SIGABRT` when it makes a new heap with 4 minor workers, calls `arm` with
/// the allocator, and runs a workload.
///
/// `arm` is called once, in the child, and switches on the fault to test. False means that the child exited or was
/// ended by another signal, or that it could not be waited for.
bool childAborts(const std::function<void(Allocator&)>& arm) {
    const pid_t pid = fork();
    if (pid == 0) {
        auto& a = initMinor(4);
        arm(a);
        minortest::Workload w(a, 128, 3);
        for (int g = 0; g < 30; ++g) {
            w.run(4000);
            a.minorGC();
        }
        _exit(0);   // no check fired
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
#endif
}  // namespace

/// Checks that a validate build aborts on each of three faults, and does not abort without one.
///
/// The faults are: some survivors are copied twice, which the count of objects in to-space should show (PM1 in the
/// abort messages); one LAB tail gets no filler, so a walk of to-space should fail (PM3); and an old-generation block
/// used for promotion stays marked as being allocated from, though no cursor owns it (PM4). Only the signal is checked,
/// not which check raised it. The run without a fault passes if the child ends in any way other than `SIGABRT`.
///
/// It checks nothing without `ECO_HEAP_VALIDATE`, or on Windows.
Testing::TestCase testParMinorNegativeControls(
    "threaded-gc-06: PM1 / PM3 / PM4 fire on a double copy, a missing filler, a kept cursor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE && !defined(_WIN32)
        TEST_ASSERT(childAborts([](Allocator& a) { nurseryOf(a).test_minor_double_copy_every_ = 997; }));
        TEST_ASSERT(childAborts([](Allocator& a) { nurseryOf(a).test_minor_skip_filler_ = true; }));
        TEST_ASSERT(childAborts([](Allocator& a) {
            OA::setKeepWorkerCursor(heapOf(a)->getOldGen(), true);
        }));
        TEST_ASSERT(!childAborts([](Allocator&) {}));
#endif
    });
