// The collector has no write barrier, so it relies on a rule: once an object has survived a collection, no code outside
// the collector writes it again, apart from filling a hash slot, unless it is a builder, that is an object marked as
// still being filled. Code that breaks the rule does not fail where it breaks it. The census (`P1Census.hpp`) is the
// checker that finds such writes, and without these tests it could stop finding them, or start reporting legal ones,
// unnoticed. The last test applies the census to the runtime's own list builder.
//
// The census has three detectors. Detector O keeps hashes of promoted objects and hashes them again later. Detector W
// checks the age of the object at the calls of some helpers that write. Detector N does for nursery survivors what O
// does for promoted objects.
//
// Each heap has the region nursery, with extents of 64 KiB that do not grow, and a large-object threshold of 8 KiB. The
// objects are mostly boxed Ints, which compiled programs must not make. In a census build, every test but the first
// uses a `CensusMode`, by which violations are counted and not fatal, and every promoted object is sampled. Each test
// opens a `G1SyntheticHeapScope`, which turns off, on the test's own thread, two of the validate-build checks for a
// boxed Int, Float or Char in a boxed slot.
//
// What the tests establish:
// - The mode can be overridden and the override taken back, and the sampling rate and check interval have legal values.
//   The hash ignores the age, color and builder bits and changes with one byte of the body.
// - Detector O counts one write into a promoted Custom once, under its tag, constructor and word, and not again at the
//   next major collection.
// - Detector O reports nothing for promoted Ints that nobody writes, over six rounds of collections.
// - Detector O drops an entry when a major collection finds its object dead.
// - Detector O's table is emptied when a compaction is scheduled. The test checks nothing if none is scheduled or the
//   table was empty before.
// - Detector W counts no violation for a push into a new array, one for a push into an array that has survived a minor
//   collection, and none if that array is a builder.
// - A chunked list built across a minor collection keeps its elements, and is left with no builder. In a census build
//   no detector counts a violation for it. A list too long for chunks keeps its elements too.
//
// The tests before the last are empty, and pass, unless `P1_CENSUS_COMPILED` is true, which takes a build with
// `ECO_HEAP_VALIDATE` or the CMake option `ECO_P1_CENSUS`. The last one runs in every build.
//
// Among what is not tested: reading the settings from the environment, the abort in mode 2, sampling at a rate other
// than 1, the reports, a write that detector N should catch, and an illegal write through a helper other than
// `arrayPush`.

#include "P1CensusTest.hpp"

#include <cstring>
#include <stdexcept>
#include <vector>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "P1Census.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

// Declared, with its contract, in `HeapHelpers.hpp`.
extern "C" bool eco_g_list_chunks;

namespace {

/// Returns a config for a small heap: nursery extents of 64 KiB, which do not grow, and a large-object threshold of
/// 8 KiB. Released old-generation pages are not discarded, and no helper pool does page work.
HeapConfig smallConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size       = 32 * 1024;
    cfg.nursery_block_count     = 4;
    cfg.nursery_max_block_count = cfg.nursery_block_count;
    cfg.initial_old_gen_size    = 256 * 1024;
    cfg.max_heap_size           = 256ULL * 1024 * 1024;
    cfg.large_object_threshold  = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode          = 0;
    cfg.validate();
    return cfg;
}

/// Returns the config of the chunk chain test, which has the same values as `smallConfig`. The test depends on the
/// nursery's size: 20,000 elements take 160 KB of slots, more than its 64 KiB, so they are too many for a chunk chain.
HeapConfig smallNurseryConfig() {
    HeapConfig cfg = smallConfig();
    cfg.nursery_block_count     = 4;
    cfg.nursery_max_block_count = 4;
    cfg.validate();
    return cfg;
}

/// Returns a new pair of the raw Ints `v` and 0, for use as a boxed list element. A GC point.
///
/// A boxed Int would not do, because a boxed list slot must not hold one.
HPointer holder(i64 v) {
    return alloc::tuple2(alloc::unboxedInt(v), alloc::unboxedInt(0), 0x5);
}

/// Returns the first Int of the pair `hp`, which `holder` made. Throws if `hp` refers to an object that is not a pair.
/// `hp` must not be null or an embedded constant.
i64 holderValue(HPointer hp) {
    void* obj = Allocator::instance().resolve(hp);
    if (obj == nullptr || getHeader(obj)->tag != Tag_Tuple2) {
        throw std::runtime_error("expected a heap pair");
    }
    return static_cast<Tuple2*>(obj)->a.i;
}

/// Allocates `n` boxed Ints and keeps none of them. With `n` large enough to fill the nursery this runs minor
/// collections, and later objects are written over the memory of dead ones.
void churn(size_t n) {
    for (size_t i = 0; i < n; ++i) (void)alloc::allocInt(static_cast<i64>(0x5A5A0000 + i));
}

#if P1_CENSUS_COMPILED
/// A scope in which the census runs in a given mode and at a given sampling rate, starting from zero counts.
///
/// The destructor empties the tables of detectors O and W, but not detector N's counts, and gives the mode and rate
/// back to the environment's settings, not to an override that was in force before. A copy would do that twice, so do
/// not make one; nothing prevents it.
struct CensusMode {
    /// Sets mode `m` (0 off, 1 count, 2 abort) and records one promoted object in `sample`, a power of two. Then
    /// empties detector O's table of promoted objects and sets the counts of all three detectors to zero. Survivors
    /// that a nursery has already recorded for detector N stay recorded.
    explicit CensusMode(int m, uint32_t sample = 1) {
        p1::setModeForTesting(m);
        p1::setSampleForTesting(sample);
        p1::resetForTesting();
        NurserySpaceTestAccess::resetSurvivorWriteCensus();
    }
    ~CensusMode() {
        p1::resetForTesting();
        p1::setSampleForTesting(0);
        p1::setModeForTesting(-1);
    }
};
#endif

}  // namespace

// ============================================================================
// The census itself. These tests are empty in a build without it.
// ============================================================================

/// Checks that the starting mode is 0, 1 or 2, that overriding it with 0 and with 2 takes effect, and that taking the
/// override back restores it. The sampling rate must be a power of two and the check interval at least 1.
///
/// Then checks `hashObject` on a 24-byte buffer made up as a boxed Int: setting the age, color and builder bits keeps
/// the hash, and changing one byte after the header changes it. The test sets no environment variable and does not
/// compare the settings with the environment.
Testing::TestCase testP1CensusModeParsing(
    "HEAP_SNAPSHOT_001: census mode override and defaults",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        const int m = p1::mode();
        TEST_ASSERT(m >= 0 && m <= 2);
        p1::setModeForTesting(0);
        TEST_ASSERT(p1::mode() == 0);
        p1::setModeForTesting(2);
        TEST_ASSERT(p1::mode() == 2);
        p1::setModeForTesting(-1);
        TEST_ASSERT(p1::mode() == m);
        TEST_ASSERT(p1::sample() >= 1 && (p1::sample() & (p1::sample() - 1)) == 0);
        TEST_ASSERT(p1::every() >= 1);
        alignas(8) char obj[24] = {};
        Header* h = reinterpret_cast<Header*>(obj);
        h->tag = Tag_Int;
        const uint64_t h0 = p1::hashObject(obj, sizeof obj);
        h->age = 2; h->color = 1; h->builder = 1;
        TEST_ASSERT(p1::hashObject(obj, sizeof obj) == h0);
        obj[8] = 1;
        TEST_ASSERT(p1::hashObject(obj, sizeof obj) != h0);
#endif
    });

/// Promotes a Custom with two raw Int fields, writes its second field, and checks that the next major collection counts
/// one mismatch: for constructor 7, with word 3, the second field, as the first that differs. A second major collection
/// must not add to the count.
Testing::TestCase testP1OldGenCatchesWriteAfterPromotion(
    "HEAP_SNAPSHOT_001: detector O catches a write into a promoted object",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        const u64 kTwoInts = 0b0101;
        Unboxable v1; v1.i = 1;
        Unboxable v2; v2.i = 2;
        HPointer obj = alloc::custom(7, {v1, v2}, kTwoInts);
        alloc.getRootSet().addRoot(&obj);
        alloc.minorGC();                       // copied to a survivor extent
        alloc.minorGC();                       // handed to a tenure job
        tenureMerge(alloc);                    // the job is merged, and its copies recorded
        TEST_ASSERT(p1::countsForTesting().o_recorded >= 1);
        static_cast<Custom*>(alloc.resolve(obj))->values[1].i = 99;   // the violation
        alloc.majorGC();                       // checks the table before it marks
        TEST_ASSERT(p1::countsForTesting().o_mismatched == 1);
        TEST_ASSERT(p1::oHitsForTesting(Tag_Custom, 7, 3) == 1);
        alloc.majorGC();
        TEST_ASSERT(p1::countsForTesting().o_mismatched == 1);
        alloc.getRootSet().removeRoot(&obj);
#endif
    });

/// Promotes boxed Ints and never writes them, over six rounds of allocation, two minor collections and a major one, and
/// checks that detector O recorded some, checked some and found no mismatch.
///
/// The Ints that are promoted are those in `keep`, which stay rooted until the end. So no promoted object dies here,
/// and the test does not reach the case of a dead object's old-generation cell being used again.
Testing::TestCase testP1OldGenNoFalsePositiveAcrossMajors(
    "HEAP_SNAPSHOT_001: detector O has no false positives across majors and cell reuse",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        std::vector<HPointer> keep;
        keep.reserve(4000);
        for (int round = 0; round < 6; ++round) {
            for (int i = 0; i < 4000; ++i) {
                HPointer p = alloc::allocInt(round * 10000 + i);
                if (i % 5 == 0 && keep.size() < keep.capacity()) {
                    keep.push_back(p);
                    alloc.getRootSet().addRoot(&keep.back());
                }
            }
            alloc.minorGC();
            alloc.minorGC();
            alloc.majorGC();
            churn(20000);
        }
        auto c = p1::countsForTesting();
        TEST_ASSERT(c.o_recorded > 0);
        TEST_ASSERT(c.o_checked > 0);
        TEST_ASSERT(c.o_mismatched == 0);
        for (auto& h : keep) alloc.getRootSet().removeRoot(&h);
#endif
    });

/// Promotes one boxed Int, unroots it, and checks that a major collection drops at least one entry from detector O's
/// table and leaves fewer than before.
Testing::TestCase testP1OldGenPruneDropsDead(
    "HEAP_SNAPSHOT_001: detector O drops unmarked objects at mark end",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        HPointer obj = alloc::allocInt(42);
        alloc.getRootSet().addRoot(&obj);
        alloc.minorGC();
        alloc.minorGC();
        tenureMerge(alloc);                    // promoted and recorded
        const uint64_t entries = p1::countsForTesting().o_entries;
        TEST_ASSERT(entries >= 1);
        alloc.getRootSet().removeRoot(&obj);   // now garbage
        alloc.majorGC();
        auto c = p1::countsForTesting();
        TEST_ASSERT(c.o_dropped >= 1);
        TEST_ASSERT(c.o_entries < entries);
#endif
    });

/// Asks for a compaction and checks that detector O's table is then empty, and that this was counted once.
///
/// It checks nothing if the request is refused, as it is while the sweep after the major collection is unfinished or
/// when no block is worth evacuating, or if the table was empty before.
Testing::TestCase testP1OldGenCompactionInvalidates(
    "HEAP_SNAPSHOT_001: scheduling compaction clears detector O's table",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        std::vector<HPointer> keep;
        keep.reserve(400);
        for (int i = 0; i < 20000; ++i) {
            HPointer p = alloc::allocInt(i);
            if (i % 50 == 0 && keep.size() < keep.capacity()) {
                keep.push_back(p);
                alloc.getRootSet().addRoot(&keep.back());
            }
        }
        alloc.minorGC();
        alloc.minorGC();
        alloc.majorGC();
        auto* og = AllocatorTestAccess::getOldGen(alloc);
        const uint64_t before = p1::countsForTesting().o_entries;
        OldGenSpaceTestAccess::scheduleCompaction(*og);
        if (OldGenSpaceTestAccess::getCompactPhase(*og) != CompactionPhase::Idle && before > 0) {
            auto c = p1::countsForTesting();
            TEST_ASSERT(c.o_entries == 0);
            TEST_ASSERT(c.o_invalidations == 1);
        }
        for (auto& h : keep) alloc.getRootSet().removeRoot(&h);
        initAllocator(smallConfig());          // leave no compaction in flight
#endif
    });

/// Pushes a raw Int into an array that has not been through a collection, and checks that detector W saw a write and
/// counted no violation.
Testing::TestCase testP1WriteSiteFreshIsLegal(
    "HEAP_SNAPSHOT_001: detector W accepts writes into fresh objects",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        initAllocator(smallConfig());
        HPointer arr = alloc::allocArray(4);
        Unboxable v; v.i = 5;
        alloc::arrayPush(Allocator::instance().resolve(arr), v, false);
        auto c = p1::countsForTesting();
        TEST_ASSERT(c.w_calls >= 1);
        TEST_ASSERT(c.w_violations == 0);
#endif
    });

/// Pushes into an array after one minor collection and checks that detector W counted one violation for `arrayPush`.
Testing::TestCase testP1WriteSiteAgedCaught(
    "HEAP_SNAPSHOT_001: detector W catches a push into a survived array",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        HPointer arr = alloc::allocArray(4);
        alloc.getRootSet().addRoot(&arr);
        alloc.minorGC();                        // survives: age 1
        Unboxable v; v.i = 5;
        alloc::arrayPush(alloc.resolve(arr), v, false);   // the violation
        TEST_ASSERT(p1::wViolationsForTesting("arrayPush") == 1);
        alloc.getRootSet().removeRoot(&arr);
#endif
    });

/// Pushes into an array after one minor collection, as the test above does, but with the array a builder, and checks
/// that detector W counted no violation.
Testing::TestCase testP1WriteSiteBuilderExempt(
    "HEAP_SNAPSHOT_001: detector W exempts builder objects",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
        auto& alloc = initAllocator(smallConfig());
        HPointer arr = alloc::allocArrayBuilder(4);
        alloc.getRootSet().addRoot(&arr);
        alloc.minorGC();
        Unboxable v; v.i = 5;
        alloc::arrayPush(alloc.resolve(arr), v, false);
        TEST_ASSERT(p1::countsForTesting().w_violations == 0);
        alloc::clear_builder(getHeader(alloc.resolve(arr)));
        alloc.getRootSet().removeRoot(&arr);
#endif
    });

// ============================================================================
// Chunk chains built across a collection. This runs in every build.
//
// A chunk chain here is a list made of chunk views, nodes that each refer to a block of elements called a backing. The
// backings are allocated first and filled afterwards, so a collection can come between the two. They are builders until
// they are filled, which makes the late writes legal. "S1" in the test's name and messages stands for this hazard.
// ============================================================================

namespace {

/// Throws if `list` does not have `n` elements, or if element `i` is a pair whose first Int is not `i * mul + add` or
/// is an object of another type. The elements must not be null or embedded constants. `what` starts the message, except
/// when an element is not a pair. It must not be null.
void checkList(HPointer list, size_t n, i64 mul, i64 add, const char* what) {
    size_t i = 0;
    for (alloc::ListCursor c(list); !c.done(); c.next(), ++i) {
        if (i >= n || holderValue(c.current().p) != static_cast<i64>(i) * mul + add) {
            throw std::runtime_error(std::string(what) + ": element " + std::to_string(i) + " wrong");
        }
    }
    if (i != n) throw std::runtime_error(std::string(what) + ": wrong length");
}

/// Returns whether a list cell or chunk view of `list`, or the backing of one of its views, is a builder. The elements
/// are not looked at. `list` must be a list.
bool anyBuilderInSpine(HPointer list) {
    auto& alloc = Allocator::instance();
    for (HPointer cur = list; !alloc::isNil(cur);) {
        void* o = alloc.resolve(cur);
        Header* h = getHeader(o);
        if (h->builder) return true;
        if (h->tag == Tag_ConsChunk) {
            ConsChunk* cv = static_cast<ConsChunk*>(o);
            if (getHeader(alloc.resolve(cv->backing))->builder) return true;
            cur = cv->next;
        } else if (h->tag == Tag_Cons) {
            cur = static_cast<Cons*>(o)->tail;
        } else {
            break;
        }
    }
    return false;
}

}  // namespace

/// Builds two lists with list chunks on and checks every element of each after further allocation and collections.
///
/// The first has one and a half times the elements of a full backing. With `ENABLE_GC_STATS` the test also checks that
/// a minor collection ran while it was built. No node or backing may still be a builder afterwards, and in a census
/// build detectors O, N and W must have counted no violation. The second list, of 20,000 elements, is too long for a
/// chunk chain, so it is made of list cells. Its form is not checked, nor is the census after it.
///
/// If a check fails, `eco_g_list_chunks` stays on for the tests that follow.
Testing::TestCase testP1ChunkChainSurvivesMidConstructionGC(
    "HEAP_SNAPSHOT_001 S1: a chunk-chain list built across a minor GC keeps every element",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        CensusMode cm(1);
#endif
        auto& alloc = initAllocator(smallNurseryConfig());
        const bool saved = eco_g_list_chunks;
        eco_g_list_chunks = true;
        NurserySpace& nursery = AllocatorTestAccess::getThreadHeap(alloc)->getNursery();

        // (1) A chunk chain. The first backing to be allocated is the smaller one. The nursery is filled until there is
        // room for that backing but not for the full one after it, so the collection should come when the first exists
        // and is still unfilled.
        const u32 maxElems = alloc::listBackingMaxElems();
        const size_t n = maxElems + maxElems / 2;          // two backings
        TEST_ASSERT(alloc::chunkChainFits(static_cast<u32>(n)));
        std::vector<HPointer> elems(n, alloc::listNil());
        Elm::StackRootRangeGuard elems_guard(elems.data(), elems.size(), ~uint64_t{0});
        for (size_t i = 0; i < n; ++i) elems[i] = holder(static_cast<i64>(i * 3 + 1));
        alloc.minorGC();
        alloc.minorGC();
        const size_t first_link = (n % maxElems) * sizeof(Unboxable) + 64;
        while (NurserySpaceTestAccess::headroom(nursery) > first_link + 1024) {
            (void)alloc::allocInt(-1);
        }
#if ENABLE_GC_STATS
        const uint64_t minors0 = alloc.getCombinedStats().minor_gc_count;
#endif
        HPointer list = alloc::listFromPointers(elems);
        alloc.getRootSet().addRoot(&list);
#if ENABLE_GC_STATS
        TEST_ASSERT(alloc.getCombinedStats().minor_gc_count > minors0);   // during the build
#endif
        churn(20000);
        alloc.minorGC();
        churn(20000);
        alloc.minorGC();
        checkList(list, n, 3, 1, "S1 chunk chain");
        TEST_ASSERT(!anyBuilderInSpine(list));
#if P1_CENSUS_COMPILED
        alloc.majorGC();                                  // makes detector O check its entries
        auto c = p1::countsForTesting();
        auto n1 = NurserySpaceTestAccess::survivorWriteCensusCounts();
        if (c.o_mismatched != 0 || n1.mismatched != 0 || c.w_violations != 0) {
            throw std::runtime_error("S1: chunk chain written after survival: O=" +
                std::to_string(c.o_mismatched) + " N=" + std::to_string(n1.mismatched) +
                " W=" + std::to_string(c.w_violations));
        }
#endif
        alloc.getRootSet().removeRoot(&list);

        // (2) Too long for a chunk chain, so a list of cells.
        const size_t big = 20000;
        TEST_ASSERT(!alloc::chunkChainFits(static_cast<u32>(big)));
        std::vector<HPointer> many(big, alloc::listNil());
        Elm::StackRootRangeGuard many_guard(many.data(), many.size(), ~uint64_t{0});
        for (size_t i = 0; i < big; ++i) many[i] = holder(static_cast<i64>(i * 5 + 2));
        HPointer biglist = alloc::listFromPointers(many);
        alloc.getRootSet().addRoot(&biglist);
        churn(20000);
        alloc.minorGC();
        checkList(biglist, big, 5, 2, "S1 cons fallback");
        alloc.getRootSet().removeRoot(&biglist);
        eco_g_list_chunks = saved;
    });
