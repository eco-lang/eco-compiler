// Tests of the region nursery. In it a minor collection never promotes an object: survivors are copied into an extent
// of the nursery, and a separate tenure job promotes them later. A reference that is not moved on to the promoted copy
// would be left pointing into an extent that is later reused.
//
// With the tenure age used here, 1, an ordinary object that stays reachable goes through three minor collections. The
// first copies it out of eden into a survivor extent, which is then Fresh. The second, the hand-over, makes that extent
// Tenuring, and a tenure job copies its live objects to the old generation. At the start of the third, the merge
// rewrites the slots recorded for the job, and the collection then resolves the roots to the promoted copies. Until
// then a root still names the object in the nursery.
//
// Each test that needs a heap makes a new one from `regionConfig`, which sets tenure mode 1, so every job is finished
// inside the pause that hands its extent over. The heap settings in the environment do not change this config.
//
// `minortest::Workload` (MinorWorkload.hpp) is a seeded mutator that keeps replacing the values in a set of rooted
// slots. Its checksum is a bounded hash: it stops below a fixed depth, reads only some elements of a long array or list
// of boxed values, and takes a String by its size alone. Many objects here are boxed Ints, which compiled programs do
// not put in heap slots, so each test opens a `G1SyntheticHeapScope` to turn off the validate checks that reject them.
//
// What the tests establish:
//
// - Configuration: `applyRegionEnv` sets the fields it is given values for, and rejects one bad value; the automatic
//   nursery setting becomes the region nursery, or throws with the reason, for five configs that cannot run it;
//   `validate` rejects two such configs; the extent, stride and slot arithmetic holds for a few configs; and
//   `placeLargeFor` chooses the nursery for an array of 8 KiB and the young large-object space for one of 16 KiB.
// - Geometry: the addresses of the survivor extents and of the current eden, in heaps with one eden and with two; the
//   number of slots; a released slot is the next one acquired, and can grow. With the region nursery off, the slot
//   table is the semi-space one.
// - Equivalence: the workload gives the same checksum and object counters as with the semi-space nursery, with 1 and 4
//   minor workers. A config that asks for the parallel tenure engine gives the same as one that asks for the exact one.
// - Lists: a list of 100,000 cells keeps its sum through hand-over and merge, and at least 95 % of its neighbouring
//   cells end up adjacent in the old generation.
// - References: a root and a slot in a younger object that name one object end up naming the same promoted copy.
// - Contents: the workload's checksum is unchanged by five more minors, after which no slot refers to the nursery.
// - Parallel tenure engine: the workload's checksum is unchanged by each of 40 minors, and a list of 50,000 cells keeps
//   its sum over three.
// - Builders: an array still being filled stays at age 0 in a builder area until its builder bit is cleared, and is
//   then promoted like any other object.
// - Large objects: two large Strings keep their contents. Two arrays above the large-object threshold, one reached from
//   a root and one only through a tuple, are no longer young large objects after three minors and have their contents.
//   The elements of the rooted one have left the nursery.
// - Extent use: over at least 200 minors, no minor ended with more than two survivor extents in use.
// - Major collections: a stop-the-world major between hand-over and merge keeps a list intact; and an old Int that only
//   an object in the Tenuring extent refers to still has its value after a mark cycle was asked for (not on Windows).
//   That the cycle marked the Int is checked only in `ECO_HEAP_VALIDATE` builds.
//
// Among what is not tested: tenure jobs on a collector thread (tenure mode 2); collections with a tenure age above 1,
// for which only the arithmetic is checked; growth of a heap's nursery, which `regionConfig` creates at its largest
// size; closures; and whether the storage of dead large objects is freed.

#include "RegionMinorTest.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>
#include <csignal>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "MinorWorkload.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The test access to the nursery's private state.
using NTA = NurserySpaceTestAccess;

/// Returns a validated config with `nursery_regions` set to `regions` (0 the semi-space nursery, 1 the region nursery),
/// `threads` minor workers and tenure mode `mode` (1 in the pause, 2 on a collector thread).
///
/// Each nursery extent is 1 MiB and cannot grow. The large-object threshold is 8 KiB. The amount of data below which a
/// minor runs on one worker is set to 0, so that small collections may use several.
HeapConfig regionConfig(uint32_t regions, uint32_t threads, uint32_t mode = 1) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 64;
    cfg.nursery_max_block_count    = 64;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 512ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    // The region nursery takes no object above the largest old-generation size class, 8 KiB here. The semi-space
    // nursery is given the same limit, so that both keep the same objects out of the nursery.
    cfg.large_ptr_nursery_max_size = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc       = true;
    cfg.gc_thread_mode             = 0;
    cfg.gc_minor_threads           = threads;
    cfg.minor_lab_bytes            = 4096;
    cfg.minor_parallel_min_bytes   = 0;
    cfg.nursery_regions            = regions;
    cfg.tenure_mode                = mode;
    cfg.tenure_help_threads        = 1;
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap. It is valid until the next `initAllocator`.
ThreadLocalHeap* heapOf(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the calling thread's nursery. It is valid until the next `initAllocator`.
NurserySpace& nurseryOf(Allocator& a) { return heapOf(a)->getNursery(); }
/// Returns the calling thread's old generation. It is valid until the next `initAllocator`.
OldGenSpace& oldgenOf(Allocator& a) { return heapOf(a)->getOldGen(); }

/// What one run of the workload produced, for comparing two configs.
///
/// Only `checksum` is set without `ENABLE_GC_STATS`; the other members stay 0, and comparing them then shows nothing.
struct Counts {
    uint64_t checksum = 0, survived = 0, promoted = 0, minors = 0, grow = 0, cap = 0;
    // `surv_by_tag` and `prom_by_tag` are hashes of the survived and promoted bytes of every tag. `ylos_prom` is not
    // used.
    uint64_t surv_by_tag = 0, prom_by_tag = 0, ylos_prom = 0;
};

/// Runs `steps` steps of the workload seeded with `seed` on a new heap made from `cfg`, then one minor, and returns the
/// checksum and the counters.
///
/// In region mode the last tenure job is merged before the counters are read, because its promotions are counted only
/// at the merge.
Counts workloadCounts(const HeapConfig& cfg, uint64_t seed, size_t steps) {
    auto& a = initAllocator(cfg);
    Counts c;
    {
        minortest::Workload w(a, 128, seed);
        w.run(steps);
        a.minorGC();
        c.checksum = w.checksum();
    }
    if (nurseryOf(a).regionMode()) NTA::tenureFlush(nurseryOf(a), oldgenOf(a));
#if ENABLE_GC_STATS
    const GCStats& st = nurseryOf(a).getStats();
    c.survived = st.objects_survived;
    c.promoted = st.objects_promoted;
    c.minors = st.minor_gc_count;
    c.grow = st.nursery_grow_events;
    c.cap = st.nursery_size_bytes;
    for (int i = 0; i < GCStats::NUM_ALLOC_TAGS; ++i) {
        c.surv_by_tag = c.surv_by_tag * 1000003 + st.survived_bytes_by_tag[i];
        c.prom_by_tag = c.prom_by_tag * 1000003 + st.promoted_bytes_by_tag[i];
    }
#endif
    return c;
}

/// Returns the sum of the list `l`, which must be made of plain cells with boxed Int heads. Neither is checked.
int64_t sumIntList(HPointer l) {
    int64_t s = 0;
    while (l.ptr_ind == 0 && l.ptr != 0) {
        Cons* c = static_cast<Cons*>(AllocatorTestAccess::fromPointer(l));
        s += static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(c->head.p))->value;
        l = c->tail;
    }
    return s;
}

/// Returns whether `hp`, which must name an object, points into the nursery's address range. A young large object is
/// outside it.
bool inRegionNursery(Allocator& a, HPointer hp) {
    return NTA::contains(nurseryOf(a), AllocatorTestAccess::fromPointer(hp));
}

}  // namespace

Testing::TestCase testRegionConfigValidation(
    "threaded-gc-07: region config parses (JSON, env) and validates",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig c = regionConfig(1, 1);
        TEST_ASSERT(c.nursery_regions == 1 && c.tenure_mode == 1);
        applyRegionEnv(c, "0", "2", "1");
        TEST_ASSERT(c.nursery_regions == 0 && c.tenure_mode == 2 && c.nursery_region_eden_flip == 1);
        applyRegionEnv(c, nullptr, nullptr, "-1");
        TEST_ASSERT(c.nursery_regions == 0 && c.nursery_region_eden_flip == -1);
        bool threw = false;
        try { applyRegionEnv(c, "3", nullptr, nullptr); } catch (const std::invalid_argument&) { threw = true; }
        TEST_ASSERT(threw);
        applyRegionEnv(c, "2", nullptr, nullptr);
        TEST_ASSERT(c.nursery_regions == 2);
        // The automatic setting, 2, never falls back to the semi-space nursery: a config that cannot run the region
        // nursery must ask for the other one with 0.
        TEST_ASSERT(HeapConfig().nursery_regions == 2);
        HeapConfig autoc = regionConfig(1, 1);
        autoc.nursery_regions = 2;
        autoc.resolveNurseryRegions();
        TEST_ASSERT(autoc.nursery_regions == 1);
        // Whether resolving `c` with the automatic setting throws a message that contains `reason` and the remedy.
        auto autoThrows = [](HeapConfig c, const char* reason) {
            c.nursery_regions = 2;
            try { c.resolveNurseryRegions(); } catch (const std::invalid_argument& e) {
                const std::string what = e.what();
                return what.find("nursery_regions = 2 (auto)") != std::string::npos &&
                       what.find(reason) != std::string::npos &&
                       what.find("set nursery_regions = 0") != std::string::npos;
            }
            return false;
        };
        HeapConfig noBitmap = regionConfig(1, 1);
        noBitmap.old_gen_bitmap_alloc = false;
        noBitmap.incremental_mark = false;
        TEST_ASSERT(autoThrows(noBitmap, "old_gen_bitmap_alloc"));
        noBitmap.nursery_regions = 0;
        noBitmap.resolveNurseryRegions();
        TEST_ASSERT(noBitmap.nursery_regions == 0);
        noBitmap.validate();
        HeapConfig bigLot = regionConfig(1, 1);
        bigLot.large_object_threshold = 128 * 1024;
        TEST_ASSERT(autoThrows(bigLot, "large_object_threshold"));
        HeapConfig noSlot = regionConfig(1, 1);
        noSlot.max_heap_size = 16ULL * 1024 * 1024;
        noSlot.nursery_max_block_count = 1024;
        TEST_ASSERT(autoThrows(noSlot, "smaller than one heap slot"));
        HeapConfig aged4 = regionConfig(1, 1);
        aged4.promotion_age = 4;
        TEST_ASSERT(autoThrows(aged4, "promotion_age"));
        // The smallest heap that holds one slot, and one just too small. A nursery of at most four 64 KiB blocks has a
        // stride of two blocks.
        HeapConfig tight;
        tight.alloc_buffer_size = 64 * 1024;
        tight.nursery_block_count = tight.nursery_max_block_count = 4;
        TEST_ASSERT(tight.regionStrideBytes() == 128 * 1024);
        tight.max_heap_size = tight.minRegionHeapBytes();
        TEST_ASSERT(tight.max_heap_size == 2 * tight.regionExtents() * 128 * 1024);
        TEST_ASSERT(tight.regionSlots() == 1 && tight.regionIncompatibility() == nullptr);
        tight.max_heap_size = tight.minRegionHeapBytes(2);
        TEST_ASSERT(tight.regionSlots() == 2);
        tight.max_heap_size = tight.minRegionHeapBytes() - tight.alloc_buffer_size;
        TEST_ASSERT(tight.regionSlots() == 0);
        TEST_ASSERT(autoThrows(tight, "needs max_heap_size >="));
        // The promotion age is the tenure age k. A slot holds k + 2 survivor extents and one eden, or two with the eden
        // flip.
        HeapConfig aged = regionConfig(1, 1);
        aged.promotion_age = 3;
        aged.validate();
        TEST_ASSERT(aged.regionTenureAge() == 3 && aged.regionSurvivorExtents() == 5);
        TEST_ASSERT(aged.regionExtents() == 6u + (aged.regionEdenFlip() ? 1u : 0u));
        // Incremental marking also needs bitmap allocation, so it is turned off to let the region nursery's rule fail.
        HeapConfig bad = regionConfig(1, 1);
        bad.old_gen_bitmap_alloc = false;
        bad.incremental_mark = false;
        threw = false;
        try { bad.validate(); } catch (const std::invalid_argument& e) {
            threw = std::string(e.what()).find("old_gen_bitmap_alloc") != std::string::npos;
        }
        TEST_ASSERT(threw);
        bad = regionConfig(1, 1);
        bad.max_heap_size = 16ULL * 1024 * 1024;   // The nursery region is half of this, 8 MiB.
        bad.nursery_max_block_count = 1024;        // The stride is then 16 MiB, so not even one extent fits.
        threw = false;
        try { bad.validate(); } catch (const std::invalid_argument& e) {
            threw = std::string(e.what()).find("smaller than one heap slot") != std::string::npos;
        }
        TEST_ASSERT(threw);
        // The config's own limit and the region's cap, the last argument, are both 8 KiB here, so these two checks do
        // not tell which one decided.
        TEST_ASSERT(ThreadLocalHeap::placeLargeFor(16 * 1024, Tag_Array, 1 << 20, regionConfig(1, 1), 8192) ==
                    ThreadLocalHeap::LargePlacement::Ylos);
        TEST_ASSERT(ThreadLocalHeap::placeLargeFor(8 * 1024, Tag_Array, 1 << 20, regionConfig(1, 1), 8192) ==
                    ThreadLocalHeap::LargePlacement::Nursery);
    });

Testing::TestCase testRegionGeometry(
    "threaded-gc-07: region slice sets: n extents at a power-of-two stride; retained commit reused",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (int flip : {0, 1}) {
            HeapConfig cfg = regionConfig(1, 1);
            cfg.nursery_region_eden_flip = flip;
            auto& a = initAllocator(cfg);
            RegionState* R = NTA::region(nurseryOf(a));
            TEST_ASSERT(R != nullptr);
            const unsigned n = flip ? 5u : 4u;
            TEST_ASSERT(R->n_ext == n);
            TEST_ASSERT((size_t{1} << R->stride_log2) == cfg.regionStrideBytes());
            TEST_ASSERT(AllocatorTestAccess::regionSlotCount(a) ==
                        AllocatorTestAccess::liveNurseryRegionBytes(a) / (n * cfg.regionStrideBytes()));
            for (int i = 0; i < 3; ++i) {
                TEST_ASSERT(R->x[i].base == R->set.slot_base + ((size_t)(n - 3 + i) << R->stride_log2));
                TEST_ASSERT(R->x[i].state == region::XState::Free);
            }
            TEST_ASSERT(R->eden_base == R->set.slot_base);
            // The heap holds the first slot, so this acquires the second, and the released slot is taken again.
            NurserySliceSet s2 = AllocatorTestAccess::acquireSliceSet(a, 64 * 1024);
            TEST_ASSERT(s2.capacity == 64 * 1024 && s2.slot != R->set.slot);
            const size_t slot = s2.slot;
            AllocatorTestAccess::releaseSliceSet(a, s2);
            NurserySliceSet s3 = AllocatorTestAccess::acquireSliceSet(a, 32 * 1024);
            TEST_ASSERT(s3.slot == slot);
            TEST_ASSERT(AllocatorTestAccess::growSliceSet(a, s3, 32 * 1024) && s3.capacity == 64 * 1024);
            AllocatorTestAccess::releaseSliceSet(a, s3);
        }
    });

Testing::TestCase testRegionLegacyGeometryUnchanged(
    "threaded-gc-07: with regions off the slot table is the legacy table",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = regionConfig(0, 1);
        auto& a = initAllocator(cfg);
        TEST_ASSERT(!nurseryOf(a).regionMode());
        TEST_ASSERT(AllocatorTestAccess::regionSlotCount(a) == 0);
        TEST_ASSERT(AllocatorTestAccess::sliceBytes(a) == cfg.nurserySliceBytes());
        TEST_ASSERT(AllocatorTestAccess::sliceSlotCount(a) ==
                    (AllocatorTestAccess::liveNurseryRegionBytes(a) / 2) / cfg.nurserySliceBytes());
    });

/// Compares the region nursery with the semi-space one on the same workload. `grow` and `cap` are compared too, but
/// `regionConfig` leaves no room for growth, so that part does not test when the two nurseries grow.
Testing::TestCase testRegionObjectsMatchLegacy(
    "threaded-gc-07: E1 in a unit test: region mode 1 reproduces the legacy object counters (1, 4 workers)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint64_t seed : {21ull, 22ull}) {
            for (uint32_t n : {1u, 4u}) {
                const Counts ref = workloadCounts(regionConfig(0, n), seed, 60000);
                const Counts c = workloadCounts(regionConfig(1, n), seed, 60000);
                if (c.checksum != ref.checksum || c.survived != ref.survived ||
                    c.promoted != ref.promoted || c.minors != ref.minors ||
                    c.surv_by_tag != ref.surv_by_tag || c.prom_by_tag != ref.prom_by_tag ||
                    c.grow != ref.grow || c.cap != ref.cap) {
                    std::fprintf(stderr, "n=%u seed=%llu: survived %llu/%llu promoted %llu/%llu "
                                 "minors %llu/%llu grow %llu/%llu cap %llu/%llu checksum %d tags %d/%d\n",
                                 n, (unsigned long long)seed,
                                 (unsigned long long)c.survived, (unsigned long long)ref.survived,
                                 (unsigned long long)c.promoted, (unsigned long long)ref.promoted,
                                 (unsigned long long)c.minors, (unsigned long long)ref.minors,
                                 (unsigned long long)c.grow, (unsigned long long)ref.grow,
                                 (unsigned long long)c.cap, (unsigned long long)ref.cap,
                                 (int)(c.checksum == ref.checksum), (int)(c.surv_by_tag == ref.surv_by_tag),
                                 (int)(c.prom_by_tag == ref.prom_by_tag));
                    TEST_FAIL("region object counters differ from the legacy nursery");
                }
#if ENABLE_GC_STATS
                TEST_ASSERT(ref.minors > 10);
                TEST_ASSERT(ref.promoted > 0);
#endif
            }
        }
    });

Testing::TestCase testRegionLongListTenured(
    "threaded-gc-07: a 100,000-cell list is copied, handed over and tenured in spine runs",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t n : {1u, 4u}) {
            auto& a = initAllocator(regionConfig(1, n));
            HPointer l = alloc::listNil();
            a.getRootSet().addRoot(&l);
            int64_t expect = 0;
            for (int64_t i = 0; i < 100000; ++i) {
                const HPointer x = alloc::allocInt(i);
                l = alloc::cons(alloc::boxed(x), l, true);
                expect += i;
            }
            a.minorGC();                    // The head of the list is now in the Fresh extent.
            TEST_ASSERT(sumIntList(l) == expect);
            TEST_ASSERT(inRegionNursery(a, l));
            a.minorGC();                    // Hand-over: the root still names the nursery object.
            TEST_ASSERT(sumIntList(l) == expect);
            a.minorGC();                    // The root now names the promoted copy.
            TEST_ASSERT(sumIntList(l) == expect);
            TEST_ASSERT(!inRegionNursery(a, l));
            size_t pairs = 0, adjacent = 0;
            HPointer p = l;
            while (p.ptr_ind == 0 && p.ptr != 0) {
                Cons* c = static_cast<Cons*>(AllocatorTestAccess::fromPointer(p));
                if (c->tail.ptr_ind == 0 && c->tail.ptr != 0) {
                    ++pairs;
                    const char* nx = static_cast<char*>(AllocatorTestAccess::fromPointer(c->tail));
                    if (nx == reinterpret_cast<char*>(c) + sizeof(Cons)) ++adjacent;
                }
                p = c->tail;
            }
            TEST_ASSERT(pairs == 99999);
            if (adjacent * 100 < pairs * 95) {
                std::fprintf(stderr, "n=%u: adjacent %zu of %zu\n", n, adjacent, pairs);
                TEST_FAIL("tenured spine is not contiguous");
            }
            a.getRootSet().removeRoot(&l);
        }
    });

Testing::TestCase testRegionRootResolve(
    "threaded-gc-07: a root holding a hand-over object ends up at its old copy; heals from Fresh",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(regionConfig(1, 1));
        HPointer old_obj = alloc::allocInt(4242);
        HPointer holder = alloc::listNil();
        a.getRootSet().addRoot(&old_obj);
        a.getRootSet().addRoot(&holder);
        a.minorGC();                                     // `old_obj` moves to the Fresh extent.
        TEST_ASSERT(inRegionNursery(a, old_obj));
        // A younger object that refers to it.
        holder = alloc::tuple2(alloc::boxed(old_obj), alloc::boxed(alloc::allocInt(7)), 0);
        a.minorGC();                                     // `holder` is copied, and `old_obj` is handed over.
        TEST_ASSERT(inRegionNursery(a, old_obj));        // The root still names the original.
        a.minorGC();                                     // The merge rewrites `holder`'s slot; the root is resolved.
        TEST_ASSERT(!inRegionNursery(a, old_obj));
        Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(holder));
        TEST_ASSERT(t->a.p.ptr == old_obj.ptr);          // The slot and the root name one copy.
        TEST_ASSERT(static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(old_obj))->value == 4242);
        a.minorGC();
        TEST_ASSERT(!inRegionNursery(a, holder));
        a.getRootSet().removeRoot(&old_obj);
        a.getRootSet().removeRoot(&holder);
    });

/// Covers the shapes the workload makes, which are not every tag: there are no closures, builders or Bytes among them.
Testing::TestCase testRegionEveryTagTenured(
    "threaded-gc-07: every shape survives fill -> hand-over -> tenured -> old with its contents",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t n : {1u, 4u}) {
            auto& a = initAllocator(regionConfig(1, n));
            minortest::Workload w(a, 64, 7 + n);
            w.run(3000);
            uint64_t sum = w.checksum();
            for (int g = 0; g < 5; ++g) {
                a.minorGC();
                TEST_ASSERT(w.checksum() == sum);
            }
            // Three minors are enough for every value the slots name to leave the nursery.
            size_t young = 0;
            for (const HPointer& s : w.slots)
                if (s.ptr_ind == 0 && s.ptr != 0 && inRegionNursery(a, s)) ++young;
            TEST_ASSERT(young == 0);
        }
    });

Testing::TestCase testRegionBuilderStaysInArea(
    "threaded-gc-07: a builder lives in builder areas at age 0, then ages and tenures once cleared",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(regionConfig(1, 4));
        HPointer b = alloc::allocArrayBuilder(16);
        a.getRootSet().addRoot(&b);
        for (int g = 0; g < 5; ++g) {
            for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
            a.minorGC();
            char* o = static_cast<char*>(AllocatorTestAccess::fromPointer(b));
            RegionState* R = NTA::region(nurseryOf(a));
            bool in_area = false;
            for (int i = 0; i < 3; ++i)
                if (R->x[i].state == region::XState::Young && R->x[i].age == 1 && o >= R->x[i].bld_lo && o < R->x[i].bld_hi) in_area = true;
            TEST_ASSERT(in_area);
            TEST_ASSERT(getHeader(o)->builder == 1 && getHeader(o)->age == 0);
        }
        alloc::clear_builder(getHeader(AllocatorTestAccess::fromPointer(b)));
        a.minorGC();                       // Copied as an ordinary survivor, at age 1.
        TEST_ASSERT(inRegionNursery(a, b));
        TEST_ASSERT(getHeader(AllocatorTestAccess::fromPointer(b))->age == 1);
        a.minorGC();                       // Hand-over.
        a.minorGC();                       // The root is resolved to the promoted copy.
        TEST_ASSERT(!inRegionNursery(a, b));
        a.getRootSet().removeRoot(&b);
    });

namespace {
/// Returns the text of the String `hp`, which must be flat, with its characters in the object or in a separate large
/// body. Throws if it is neither.
std::u16string readU16R(HPointer hp) {
    void* o = AllocatorTestAccess::fromPointer(hp);
    Header* h = getHeader(o);
    TEST_ASSERT(h->tag == Tag_String || h->tag == Tag_LargeStringHeader);
    return std::u16string(reinterpret_cast<const char16_t*>(flatStringChars(o)), h->size);
}
}  // namespace

/// Checks the contents of two rooted large Strings after each of six minors. A large String is a small header object in
/// the nursery and a body stored apart from it. A third String is dropped along the way, but nothing checks that its
/// body is freed.
Testing::TestCase testRegionLargeBodies(
    "threaded-gc-07: split-header bodies follow their headers through hand-over and tenure",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t n : {1u, 4u}) {
            auto& a = initAllocator(regionConfig(1, n));
            std::u16string big(40000, u'x');
            for (size_t i = 0; i < big.size(); i += 97) big[i] = static_cast<char16_t>(u'a' + (i % 26));
            HPointer s1 = alloc::allocString(big);
            HPointer s2 = alloc::allocString(big + u"y");
            HPointer dead = alloc::allocString(big + u"z");
            a.getRootSet().addRoot(&s1);
            a.getRootSet().addRoot(&s2);
            a.getRootSet().addRoot(&dead);
            const uint32_t tag0 = getHeader(AllocatorTestAccess::fromPointer(s1))->tag;
            TEST_ASSERT(tag0 == Tag_LargeStringHeader);
            for (int g = 0; g < 6; ++g) {
                for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
                if (g == 1) dead = alloc::listNil();   // Its header dies after it has survived one minor.
                a.minorGC();
                TEST_ASSERT(readU16R(s1) == big);
                TEST_ASSERT(readU16R(s2) == big + u"y");
            }
            TEST_ASSERT(!inRegionNursery(a, s1));
            a.getRootSet().removeRoot(&s1);
            a.getRootSet().removeRoot(&s2);
            a.getRootSet().removeRoot(&dead);
        }
    });

/// Uses arrays above the large-object threshold. Such an array is a young large object (YLOS): it is allocated outside
/// the nursery, and it is promoted where it is instead of being copied.
///
/// The array that is no longer reachable is only shown to have stopped being a young large object, which a promoted one
/// would have done too.
Testing::TestCase testRegionYlosGenerations(
    "threaded-gc-07: YLOS generations: reached from a root, only through a tenuring object, or not at all",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(regionConfig(1, 1));
        OldGenSpace& og = oldgenOf(a);
        // Makes an array of `len` boxed Ints counting up from `base`. The result is not rooted.
        auto makeArray = [&](size_t len, i64 base) {
            std::vector<HPointer> elems(len, alloc::listNil());
            HPointer arr = alloc::listNil();
            StackRootRangeGuard guard(elems.data(), elems.size(), ~uint64_t{0});
            for (size_t i = 0; i < len; ++i) elems[i] = alloc::allocInt(base + static_cast<i64>(i));
            arr = alloc::arrayFromPointers(elems);
            return arr;
        };
        auto checkArray = [&](HPointer arr, size_t len, i64 base) {
            ElmArray* ar = static_cast<ElmArray*>(AllocatorTestAccess::fromPointer(arr));
            TEST_ASSERT(ar->length == len);
            for (u32 i = 0; i < len; ++i)
                TEST_ASSERT(static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(ar->elements[i].p))->value ==
                            base + static_cast<i64>(i));
        };
        HPointer ra = makeArray(3000, 0);          // (a) reached from a root
        a.getRootSet().addRoot(&ra);
        HPointer holder = alloc::listNil();
        a.getRootSet().addRoot(&holder);
        {
            HPointer rb = makeArray(3000, 100000);  // (b) reached only through a tuple
            holder = alloc::tuple2(alloc::boxed(rb), alloc::boxed(alloc::allocInt(9)), 0);
        }
        HPointer rc = makeArray(3000, 200000);     // (c) reachable at the first minor only
        a.getRootSet().addRoot(&rc);
        void* pa = AllocatorTestAccess::fromPointer(ra);
        void* pc = AllocatorTestAccess::fromPointer(rc);
        TEST_ASSERT(og.isYoungLarge(pa) && og.isYoungLarge(pc));
        a.minorGC();                                // All three join the Fresh extent's generation.
        a.getRootSet().removeRoot(&rc);
        rc = alloc::listNil();
        a.minorGC();                                // Hand-over: the pause reaches (a), the job (b).
        TEST_ASSERT(og.isYoungLarge(pa));
        a.minorGC();                                // The merge promotes (a) and (b); (c) is freed.
        TEST_ASSERT(!og.isYoungLarge(pa));
        TEST_ASSERT(!og.isYoungLarge(pc));
        checkArray(ra, 3000, 0);
        Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(holder));
        TEST_ASSERT(!og.isYoungLarge(AllocatorTestAccess::fromPointer(t->a.p)));
        checkArray(t->a.p, 3000, 100000);
        // The merge also moved the promoted array's slots on to the promoted elements.
        ElmArray* ar = static_cast<ElmArray*>(pa);
        for (u32 i = 0; i < ar->length; ++i) TEST_ASSERT(!inRegionNursery(a, ar->elements[i].p));
        for (int g = 0; g < 3; ++g) a.minorGC();
        checkArray(ra, 3000, 0);
        a.getRootSet().removeRoot(&ra);
        a.getRootSet().removeRoot(&holder);
    });

Testing::TestCase testRegionRetentionBound(
    "threaded-gc-07: at most two survivor extents are in use between minors (200+ minors)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(regionConfig(1, 4));
        {
            minortest::Workload w(a, 256, 99);
            w.run(200000);
            const uint64_t sum = w.checksum();
            a.minorGC();
            TEST_ASSERT(w.checksum() == sum);
        }
        RegionState* R = NTA::region(nurseryOf(a));
        TEST_ASSERT(R->rs.minors >= 200);
        TEST_ASSERT(R->rs.max_nonfree == 2);
        TEST_ASSERT(R->rs.tenured > 0 && R->rs.merges + 1 >= R->rs.jobs);
    });

Testing::TestCase testRegionStwMajorBetweenMinors(
    "threaded-gc-07: a STW major between minors merges the job and keeps the tenured copies",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg = regionConfig(1, 1);
        cfg.incremental_mark = false;
        auto& a = initAllocator(cfg);
        HPointer l = alloc::listNil();
        a.getRootSet().addRoot(&l);
        int64_t expect = 0;
        for (int64_t i = 0; i < 20000; ++i) {
            const HPointer x = alloc::allocInt(i);
            l = alloc::cons(alloc::boxed(x), l, true);
            expect += i;
        }
        a.minorGC();
        a.minorGC();                     // Hand-over: the job has run, but is not merged.
        TEST_ASSERT(inRegionNursery(a, l));
        a.majorGC();                     // Merges the job, then marks the promoted copies.
        TEST_ASSERT(sumIntList(l) == expect);
        for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
        a.minorGC();                     // The root is resolved to a copy, which the major kept.
        TEST_ASSERT(!inRegionNursery(a, l));
        TEST_ASSERT(sumIntList(l) == expect);
        a.majorGC();
        TEST_ASSERT(sumIntList(l) == expect);
        a.getRootSet().removeRoot(&l);
    });

/// Compares the two engines used in tenure mode 1: the exact one, which uses one thread, and the parallel one, here on
/// several. The workload runs with a config for each, with two seeds. For one seed the parallel engine is also compared
/// with the semi-space nursery, by checksum, survivors and promotions.
///
/// Which engine ran is not checked. With the config for the exact engine, a job for which the old generation cannot
/// reserve enough space runs on the parallel one.
Testing::TestCase testParallelTenureObjectsEqualExact(
    "threaded-gc-07: the parallel tenure engine (sync, 4 threads) matches the exact engine's objects",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint64_t seed : {23ull, 24ull}) {
            HeapConfig ex = regionConfig(1, 4);
            HeapConfig par = regionConfig(1, 4);
            par.tenure_sync_threads = 4;
            par.validate();
            const Counts a = workloadCounts(ex, seed, 60000);
            const Counts b = workloadCounts(par, seed, 60000);
            if (a.checksum != b.checksum || a.survived != b.survived || a.promoted != b.promoted ||
                a.minors != b.minors || a.surv_by_tag != b.surv_by_tag || a.prom_by_tag != b.prom_by_tag) {
                std::fprintf(stderr, "seed %llu: promoted %llu/%llu survived %llu/%llu minors %llu/%llu\n",
                             (unsigned long long)seed, (unsigned long long)b.promoted,
                             (unsigned long long)a.promoted, (unsigned long long)b.survived,
                             (unsigned long long)a.survived, (unsigned long long)b.minors,
                             (unsigned long long)a.minors);
                TEST_FAIL("parallel tenure engine object counters differ from the exact engine");
            }
        }
        const Counts ref = workloadCounts(regionConfig(0, 4), 23, 60000);
        HeapConfig par = regionConfig(1, 4);
        par.tenure_sync_threads = 0;   // 0 means as many threads as the minor has workers.
        par.validate();
        const Counts c = workloadCounts(par, 23, 60000);
        TEST_ASSERT(c.checksum == ref.checksum && c.promoted == ref.promoted && c.survived == ref.survived);
    });

/// Runs the workload, with a checksum around each of 40 minors, and a list of 50,000 cells on the parallel tenure
/// engine. It has no root, young-large-object or large-body script of its own. That the parallel engine ran is checked
/// only with `ENABLE_GC_STATS`.
Testing::TestCase testRegionParallelSuite(
    "threaded-gc-07: the long-list, root, YLOS and body scripts with the parallel tenure engine",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (uint32_t sync : {0u, 4u}) {
            HeapConfig cfg = regionConfig(1, 4);
            cfg.tenure_sync_threads = sync;
            cfg.validate();
            auto& a = initAllocator(cfg);
            minortest::Workload w(a, 128, 5 + sync);
            for (int g = 0; g < 40; ++g) {
                w.run(3000);
                const uint64_t s = w.checksum();
                a.minorGC();
                TEST_ASSERT(w.checksum() == s);
            }
            HPointer l = alloc::listNil();
            a.getRootSet().addRoot(&l);
            int64_t expect = 0;
            for (int64_t i = 0; i < 50000; ++i) {
                const HPointer x = alloc::allocInt(i);
                l = alloc::cons(alloc::boxed(x), l, true);
                expect += i;
            }
            for (int g = 0; g < 3; ++g) {
                a.minorGC();
                TEST_ASSERT(sumIntList(l) == expect);
            }
            TEST_ASSERT(!inRegionNursery(a, l));
            a.getRootSet().removeRoot(&l);
#if ENABLE_GC_STATS
            TEST_ASSERT(nurseryOf(a).getStats().rg.sync_parallel_jobs > 0);
#endif
        }
    });

namespace {
/// Starts a mark cycle when an old Int, 4242, is referred to only by an object in the Tenuring extent, runs more
/// minors, and returns the Int as read through that object's promoted copy.
///
/// The cycle takes its snapshot (t0) before the tenure job copies the object, so the old Int is marked only if the
/// snapshot walks the Tenuring extent. `skip_young_walk` leaves out the walk of the nursery, and the Int is then not
/// marked. That the cycle started and ended is not checked. Throws if the Int is not old when the script needs it.
[[maybe_unused]] i64 t0CoversTenuringScript(bool skip_young_walk) {
    HeapConfig cfg = regionConfig(1, 1);
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = 4;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.conc_mark = 1;
    cfg.validate();
    auto& a = initAllocator(cfg);
    ThreadLocalHeap* h = heapOf(a);
    HPointer o = alloc::allocInt(4242);
    a.getRootSet().addRoot(&o);
    for (int g = 0; g < 3; ++g) a.minorGC();          // `o` is now in the old generation.
    TEST_ASSERT(!inRegionNursery(a, o));
    HPointer y = alloc::tuple2(alloc::boxed(o), alloc::boxed(alloc::allocInt(1)), 0);
    a.getRootSet().addRoot(&y);
    a.getRootSet().removeRoot(&o);
    o = alloc::listNil();
    a.minorGC();                                       // `y` is now in the Fresh extent.
    h->test_snapshot_skip_young_walk_ = skip_young_walk;
    h->test_force_major_trigger_ = true;
    a.minorGC();                                       // The cycle starts at the end of this minor, with `y` Tenuring.
    h->test_snapshot_skip_young_walk_ = false;
    for (int g = 0; g < 12 && h->getOldGen().cycleActive(); ++g) {
        for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
    }
    for (int g = 0; g < 3; ++g) {
        for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
    }
    Tuple2* t = static_cast<Tuple2*>(AllocatorTestAccess::fromPointer(y));
    const i64 v = static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(t->a.p))->value;
    a.getRootSet().removeRoot(&y);
    return v;
}
}  // namespace

/// Does nothing on Windows. Without `ECO_HEAP_VALIDATE`, the only check on the Int after the cycle was asked for is
/// that it still reads 4242, which it may do even if it was freed. With it, the heap aborts at the end of a cycle if an
/// old object that was reachable at t0 is not marked, and the test also runs the script without the walk, in a forked
/// child, which must die of SIGABRT.
Testing::TestCase testRegionT0CoversTenuring(
    "threaded-gc-07: the t0 young walk covers the Tenuring extent (an old object reachable only from it survives)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        TEST_ASSERT(t0CoversTenuringScript(false) == 4242);
#if ECO_HEAP_VALIDATE
        const pid_t pid = fork();
        if (pid == 0) {
            (void)t0CoversTenuringScript(true);
            _exit(0);
        }
        int status = 0;
        TEST_ASSERT(waitpid(pid, &status, 0) == pid);
        TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
#endif
#endif
    });
