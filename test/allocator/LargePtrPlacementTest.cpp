// A large object that can hold pointers must be born young. The collector keeps no record of pointers from old objects
// to young ones, so if such an object were born old, the young objects stored in it afterwards could be freed or moved
// while it still referred to them. These tests check where such objects are put, and that they and their children
// survive there.
//
// An object is large from `HeapConfig::large_object_threshold` bytes. One that may hold pointers goes to the nursery
// if it is within a cap, and is then copied like any nursery object. Otherwise it goes to the young large-object space
// (YLOS), whose objects age and die as nursery objects do but never move, not even when they are promoted.
// A large object whose tag is Int, Float, Char, String or ByteBuffer is born old and pinned.
//
// Fixture. Most of the tests run on the heap `smallConfig` describes, with arrays of boxed Ints from
// `makeLargeIntArray`. The configurations are set in the code, because the `ECO_HEAP_CONFIG` file does not reach a
// test's heap. Compiled programs keep Ints raw, and builds with `ECO_HEAP_VALIDATE` check that they do, so each test
// opens a `G1SyntheticHeapScope` to turn those checks off. The nursery is the default one, the region nursery, in
// which a minor hands objects over for promotion and the next minor, or a major, completes it; `tenureMerge` runs that
// next minor.
//
// What the tests establish:
// - `placeLargeFor` chooses by tag, size, divisor and fixed bound as expected for the cases listed.
// - The two settings are read from JSON (not checked on Windows), and one invalid value is refused.
// - An 8 KiB array is born in the nursery, keeps its elements, and is promoted by copying, unpinned.
// - A large region for a group of objects comes from the nursery.
// - A YLOS array keeps its address and its elements over minors and a major, ages from 0 to 1, and is promoted in
//   place, with its elements.
// - An unreachable YLOS array is no longer in the YLOS after the next minor, or after a major with no minor before it.
//   Builds with `ENABLE_GC_STATS` also check that it was counted as freed or retired.
// - A YLOS array survives when only a young tuple refers to it, stays at age 0 while it is a builder, and, in builds
//   with `ENABLE_GC_STATS`, is scanned once in a minor that finds two roots to it.
// - The write census (`P1Census.hpp`) notices writes to a YLOS array that has survived a minor or been promoted. These
//   three tests check nothing unless `P1_CENSUS_COMPILED` is true.
//
// The last test is a benchmark, which checks nothing.
//
// Among what is not tested: large Custom and Closure objects on a heap, as only their placement is computed; an array
// between the largest size class and the divisor's cap on a heap; and the fallback to the YLOS when the nursery has no
// room for an object placed there.

#include "LargePtrPlacementTest.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "P1Census.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The places a large allocation can go.
using LP = ThreadLocalHeap::LargePlacement;

/// Bytes in a kibibyte.
constexpr size_t KiB = 1024;
/// Bytes in a mebibyte.
constexpr size_t MiB = 1024 * 1024;

/// Returns where an object of `size` bytes with `tag` goes, for a nursery of `nursery` bytes. The limit that a heap
/// adds, the old generation's largest size class, is not applied.
LP place(size_t size, uint32_t tag, size_t nursery, const HeapConfig& cfg) {
    return ThreadLocalHeap::placeLargeFor(size, tag, nursery, cfg);
}

/// Returns a configuration with a nursery of four 32 KiB blocks that does not grow, and a large-object threshold of
/// 8 KiB.
///
/// `divisor` is `large_ptr_nursery_divisor`. With 2, a large object that may hold pointers goes to the nursery only if
/// it is exactly 8 KiB, because the old generation's largest size class is 8 KiB here and a heap keeps anything larger
/// out of the nursery. With 0, all of them go to the YLOS.
HeapConfig smallConfig(uint32_t divisor) {
    HeapConfig cfg;
    cfg.alloc_buffer_size         = 32 * 1024;
    cfg.nursery_block_count       = 4;
    cfg.nursery_max_block_count   = 4;
    cfg.initial_old_gen_size      = 256 * 1024;
    cfg.max_heap_size             = 256ULL * 1024 * 1024;
    cfg.large_object_threshold    = 8 * 1024;
    cfg.large_ptr_nursery_divisor = divisor;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode            = 0;
    cfg.validate();
    return cfg;
}

/// Returns the value of the boxed Int at `hp`, which must refer to a heap object, not be an embedded constant. Throws
/// `std::runtime_error` if the object is not an Int.
i64 intValue(HPointer hp) {
    void* obj = Allocator::instance().resolve(hp);
    if (obj == nullptr || getHeader(obj)->tag != Tag_Int) {
        throw std::runtime_error("expected a heap Int");
    }
    return static_cast<ElmInt*>(obj)->value;
}

/// Allocates `n` Ints and drops them, so that nursery memory freed earlier may be overwritten. It may run minors.
void churn(size_t n) {
    for (size_t i = 0; i < n; ++i) (void)alloc::allocInt(static_cast<i64>(0x5A5A0000 + i));
}

/// The number of elements that makes an array exactly 8 KiB. In `smallConfig` that is both the large-object threshold
/// and the largest size class, so it is the one size of large array that can be born in the nursery.
constexpr size_t kArrayAtCap = (8 * 1024 - sizeof(ElmArray)) / sizeof(Unboxable);
static_assert((sizeof(ElmArray) + kArrayAtCap * sizeof(Unboxable)) == 8 * 1024,
              "kArrayAtCap must make an 8 KiB array");

/// Returns a new array of `n` boxed Ints, in which element `i` is `i * mul`. It may collect.
///
/// The array is not rooted, so the caller must root it before the next allocation. It is not a builder: the elements
/// are allocated first and rooted while the array is allocated, and nothing is allocated while they are pushed.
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

/// Checks that `arr` has length `n` and the elements `makeLargeIntArray` gives for `mul`. The elements must refer to
/// heap objects, as for `intValue`. Throws `std::runtime_error` if the check fails. The message starts with `what`,
/// except when an element is not a boxed Int.
void checkLargeIntArray(Allocator& alloc, HPointer arr, size_t n, i64 mul, const char* what) {
    ElmArray* a = static_cast<ElmArray*>(alloc.resolve(arr));
    if (a->length != n) throw std::runtime_error(std::string(what) + ": length");
    for (size_t i = 0; i < n; ++i) {
        if (intValue(a->elements[i].p) != static_cast<i64>(i) * mul) {
            throw std::runtime_error(std::string(what) + ": element " + std::to_string(i) +
                                     " lost");
        }
    }
}

}  // namespace

/// Checks the choice for three tags that hold no pointers and three that may, for arrays on both sides of the divisor's
/// cap, and with a divisor of 0 and three fixed bounds. No heap is used. The answers of `Nursery` for more than 8 KiB
/// are not what a heap with the default settings gives, because a heap also applies its largest size class.
Testing::TestCase testPlaceLargeDecisions(
    "threaded-gc-04b: placeLarge picks pointer-free / nursery / YLOS",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg;  // The default divisor is 8.
        cfg.large_ptr_nursery_max_size = 0;
        const size_t nursery = 64 * MiB;  // The divisor makes the cap 8 MiB.

        // Tags that hold no pointers.
        TEST_ASSERT(place(100 * KiB, Tag_String, nursery, cfg) == LP::PointerFree);
        TEST_ASSERT(place(100 * KiB, Tag_ByteBuffer, nursery, cfg) == LP::PointerFree);
        TEST_ASSERT(place(100 * KiB, Tag_Int, nursery, cfg) == LP::PointerFree);
        // Tags that may hold pointers, up to the cap and over it.
        TEST_ASSERT(place(100 * KiB, Tag_Array, nursery, cfg) == LP::Nursery);
        TEST_ASSERT(place(8 * MiB, Tag_Array, nursery, cfg) == LP::Nursery);
        TEST_ASSERT(place(8 * MiB + 8, Tag_Array, nursery, cfg) == LP::Ylos);
        TEST_ASSERT(place(100 * KiB, Tag_Closure, nursery, cfg) == LP::Nursery);
        TEST_ASSERT(place(100 * KiB, Tag_Custom, nursery, cfg) == LP::Nursery);
        // The cap shrinks with the nursery, here to 64 KiB.
        TEST_ASSERT(place(100 * KiB, Tag_Array, 512 * KiB, cfg) == LP::Ylos);

        HeapConfig d0 = cfg;
        d0.large_ptr_nursery_divisor = 0;
        TEST_ASSERT(place(9 * KiB, Tag_Array, nursery, d0) == LP::Ylos);
        TEST_ASSERT(place(9 * KiB, Tag_String, nursery, d0) == LP::PointerFree);

        // A fixed bound below the divisor's wins.
        HeapConfig m128 = cfg;
        m128.large_ptr_nursery_max_size = 128 * KiB;
        TEST_ASSERT(place(100 * KiB, Tag_Array, nursery, m128) == LP::Nursery);
        TEST_ASSERT(place(200 * KiB, Tag_Array, nursery, m128) == LP::Ylos);

        // A fixed bound above the divisor's does not.
        HeapConfig m64 = cfg;
        m64.large_ptr_nursery_max_size = 64 * MiB;
        TEST_ASSERT(place(8 * MiB, Tag_Array, nursery, m64) == LP::Nursery);
        TEST_ASSERT(place(9 * MiB, Tag_Array, nursery, m64) == LP::Ylos);

        // With a fixed bound below the large-object threshold, even the smallest large object is over the cap.
        HeapConfig tiny = cfg;
        tiny.large_ptr_nursery_max_size = 4 * KiB;
        TEST_ASSERT(place(cfg.large_object_threshold, Tag_Array, nursery, tiny) == LP::Ylos);
    });

/// Checks that a default configuration has the two default constants, that both settings are read from a JSON file,
/// with the bound given as a string with a unit or as a number, and that `validate` refuses a bound that is not a
/// multiple of 8. The JSON part is left out on Windows.
Testing::TestCase testLargePtrConfigJson(
    "threaded-gc-04b: large_ptr_nursery_* JSON keys and validation",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig def;
        TEST_ASSERT(def.large_ptr_nursery_divisor == LARGE_PTR_NURSERY_DIVISOR);
        TEST_ASSERT(def.large_ptr_nursery_max_size == LARGE_PTR_NURSERY_MAX_SIZE);

#if !defined(_WIN32)
        auto load = [](const char* json, HeapConfig& out) {
            char path[] = "/tmp/eco-gc04b-cfg-XXXXXX";
            int fd = mkstemp(path);
            TEST_ASSERT(fd >= 0);
            TEST_ASSERT(write(fd, json, std::strlen(json)) ==
                        static_cast<ssize_t>(std::strlen(json)));
            close(fd);
            applyHeapConfigJsonFile(out, path);
            unlink(path);
        };

        HeapConfig a;
        load("{\"large_ptr_nursery_divisor\": 4, \"large_ptr_nursery_max_size\": \"1M\"}", a);
        TEST_ASSERT(a.large_ptr_nursery_divisor == 4);
        TEST_ASSERT(a.large_ptr_nursery_max_size == 1 * MiB);
        a.validate();

        HeapConfig b;
        load("{\"large_ptr_nursery_divisor\": 0, \"large_ptr_nursery_max_size\": 131072}", b);
        TEST_ASSERT(b.large_ptr_nursery_divisor == 0);
        TEST_ASSERT(b.large_ptr_nursery_max_size == 128 * KiB);
        b.validate();
#endif

        HeapConfig bad;
        bad.large_ptr_nursery_max_size = 1001;
        bool threw = false;
        try {
            bad.validate();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        TEST_ASSERT(threw);
    });

// ============================================================================
// Large allocations in the nursery
// ============================================================================

/// Checks that an 8 KiB array is born in the nursery and that its elements are right after each of three minors, with
/// garbage allocated before each, and after a major.
Testing::TestCase testLargeArrayInNurseryKeepsChildren(
    "threaded-gc-04b: a nursery-placed large array keeps its children (S2)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(2));
        const size_t n = kArrayAtCap;
        HPointer arr = makeLargeIntArray(alloc, n, 7);
        alloc.getRootSet().addRoot(&arr);
        TEST_ASSERT(alloc.isInNursery(alloc.resolve(arr)));
        for (int k = 0; k < 3; ++k) {
            churn(3000);
            alloc.minorGC();
            checkLargeIntArray(alloc, arr, n, 7, "after minor");
        }
        alloc.majorGC();
        checkLargeIntArray(alloc, arr, n, 7, "after major");
        alloc.getRootSet().removeRoot(&arr);
    });

/// Checks that an 8 KiB array is still in the nursery after one minor, and that once promotion is complete it and its
/// elements are outside the nursery, with the right values, and the array is not pinned.
Testing::TestCase testLargeArrayPromotesByCopy(
    "threaded-gc-04b: a nursery-placed large array promotes by copy, unpinned",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(2));
        const size_t n = kArrayAtCap;
        HPointer arr = makeLargeIntArray(alloc, n, 3);
        alloc.getRootSet().addRoot(&arr);
        alloc.minorGC();
        TEST_ASSERT(alloc.isInNursery(alloc.resolve(arr)));
        alloc.minorGC();                                       // Hands the array over.
        tenureMerge(alloc);
        ElmArray* a = static_cast<ElmArray*>(alloc.resolve(arr));
        TEST_ASSERT(!alloc.isInNursery(a));
        TEST_ASSERT(a->header.pin == 0);
        for (size_t i = 0; i < n; ++i) {
            TEST_ASSERT(!alloc.isInNursery(alloc.resolve(a->elements[i].p)));
        }
        checkLargeIntArray(alloc, arr, n, 3, "promoted");
        alloc.getRootSet().removeRoot(&arr);
    });

/// Checks that a region over the large-object threshold, from the call that serves groups of closures, lies in the
/// nursery, although one object of that size would not. The region is filled with 700 Ints, and the seven that are
/// rooted are checked after two minors and a major.
Testing::TestCase testLargeRegionInNursery(
    "threaded-gc-04b: a large closure-group region is carved from the nursery",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(8));
        const size_t count = 700;                         // 11,200 bytes in all.
        char* region = static_cast<char*>(alloc.allocateRegionSlow(count * sizeof(ElmInt)));
        TEST_ASSERT(alloc.isInNursery(region));
        std::vector<HPointer> keep;
        for (size_t i = 0; i < count; ++i) {
            ElmInt* e = reinterpret_cast<ElmInt*>(region + i * sizeof(ElmInt));
            std::memset(e, 0, sizeof(ElmInt));
            initHeaderForTag(&e->header, Tag_Int, sizeof(ElmInt));
            e->value = static_cast<i64>(i);
            if (i % 100 == 0) keep.push_back(alloc.wrap(e));
        }
        for (auto& h : keep) alloc.getRootSet().addRoot(&h);
        alloc.minorGC();
        alloc.minorGC();
        alloc.majorGC();
        for (size_t k = 0; k < keep.size(); ++k) {
            TEST_ASSERT(intValue(keep[k]) == static_cast<i64>(k * 100));
            alloc.getRootSet().removeRoot(&keep[k]);
        }
    });

// ============================================================================
// The young large-object space. A divisor of 0 sends every large object that may
// hold pointers there.
// ============================================================================

namespace {

/// Returns the old generation of `alloc`'s heap, which also holds the YLOS. The reference is valid until the allocator
/// is next reset, as `initAllocator` does.
OldGenSpace& oldGen(Allocator& alloc) {
    return AllocatorTestAccess::getThreadHeap(alloc)->getOldGen();
}

#if ENABLE_GC_STATS
/// Returns the old generation's counts for large objects that may hold pointers. The reference is live, and is valid as
/// long as that of `oldGen`.
const LargePtrStats& ogLp(Allocator& alloc) { return oldGen(alloc).getStats().lp; }
/// Returns the nursery's counts for large objects that may hold pointers. The reference is live, and is valid as long
/// as that of `oldGen`.
const LargePtrStats& nurseryLp(Allocator& alloc) {
    return AllocatorTestAccess::getThreadHeap(alloc)->getNursery().getStats().lp;
}
#endif

}  // namespace

/// Checks that a 2000-element array is born in the YLOS, that it has the same address and the right elements after each
/// of three minors, and the right elements after a major. By the major it has been promoted.
Testing::TestCase testYlosChildrenSurviveMinors(
    "threaded-gc-04b: a YLOS array's young children survive minors and a major",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        const size_t n = 2000;
        HPointer arr = makeLargeIntArray(alloc, n, 7);
        alloc.getRootSet().addRoot(&arr);
        void* a0 = alloc.resolve(arr);
        TEST_ASSERT(!alloc.isInNursery(a0));
        TEST_ASSERT(oldGen(alloc).isYoungLarge(a0));
        for (int k = 0; k < 3; ++k) {
            churn(3000);
            alloc.minorGC();
            TEST_ASSERT(alloc.resolve(arr) == a0);
            checkLargeIntArray(alloc, arr, n, 7, "YLOS after minor");
        }
        alloc.majorGC();
        checkLargeIntArray(alloc, arr, n, 7, "YLOS after major");
        alloc.getRootSet().removeRoot(&arr);
    });

/// Checks that a YLOS array has age 0 at birth and age 1, still young, after a minor. Once promotion is complete it is
/// an old, pinned object at the same address, its elements are outside the nursery, and no young large object is left.
/// Statistics builds also check that one promotion in place was counted.
Testing::TestCase testYlosAgesAndPromotesInPlace(
    "threaded-gc-04b: a YLOS object ages 0 -> 1 and promotes in place at minor 2",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        auto& og = oldGen(alloc);
        HPointer arr = makeLargeIntArray(alloc, 1500, 3);
        alloc.getRootSet().addRoot(&arr);
        void* a0 = alloc.resolve(arr);
        TEST_ASSERT(getHeader(a0)->age == 0);
        TEST_ASSERT(og.youngLargeCount() == 1);
#if ENABLE_GC_STATS
        const uint64_t promoted0 = ogLp(alloc).ylos_promoted_in_place;
#endif
        alloc.minorGC();
        TEST_ASSERT(og.isYoungLarge(a0));
        TEST_ASSERT(getHeader(a0)->age == 1);
        // Its elements have survived one minor too, and are not promoted yet.
        ElmArray* a = static_cast<ElmArray*>(a0);
        TEST_ASSERT(alloc.isInNursery(alloc.resolve(a->elements[0].p)));
        alloc.minorGC();
        tenureMerge(alloc);
        TEST_ASSERT(alloc.resolve(arr) == a0);
        TEST_ASSERT(!og.isYoungLarge(a0));
        TEST_ASSERT(og.youngLargeCount() == 0);
        TEST_ASSERT(!og.mayBeYoungLarge(a0));              // The bounding box has been recomputed.
        TEST_ASSERT(getHeader(a0)->pin == 1);
        for (u32 i = 0; i < a->length; ++i) {
            TEST_ASSERT(!alloc.isInNursery(alloc.resolve(a->elements[i].p)));
        }
#if ENABLE_GC_STATS
        TEST_ASSERT(ogLp(alloc).ylos_promoted_in_place == promoted0 + 1);
#endif
        checkLargeIntArray(alloc, arr, 1500, 3, "promoted in place");
        alloc.majorGC();
        checkLargeIntArray(alloc, arr, 1500, 3, "promoted in place, after major");
        alloc.getRootSet().removeRoot(&arr);
    });

/// Checks that an array nothing refers to is no longer a young large object after one minor, and, in statistics builds,
/// that one was counted as freed. Then a new array of the same size keeps its elements over a minor and a major. That
/// the new array reuses the freed memory is not checked.
Testing::TestCase testYlosUnreachableFreedAtMinor(
    "threaded-gc-04b: an unreachable YLOS object is freed at the next minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        auto& og = oldGen(alloc);
        void* a0 = alloc.resolve(makeLargeIntArray(alloc, 1500, 1));   // Not rooted.
        TEST_ASSERT(og.isYoungLarge(a0));
#if ENABLE_GC_STATS
        const uint64_t freed0 = ogLp(alloc).ylos_freed_minor;
#endif
        alloc.minorGC();
        TEST_ASSERT(!og.isYoungLarge(a0));
        TEST_ASSERT(og.youngLargeCount() == 0);
#if ENABLE_GC_STATS
        TEST_ASSERT(ogLp(alloc).ylos_freed_minor == freed0 + 1);
#endif
        HPointer again = makeLargeIntArray(alloc, 1500, 2);
        alloc.getRootSet().addRoot(&again);
        alloc.minorGC();
        alloc.majorGC();
        checkLargeIntArray(alloc, again, 1500, 2, "after reuse");
        alloc.getRootSet().removeRoot(&again);
    });

/// Checks that a major with no minor before it removes an unreachable array from the YLOS, leaves a rooted one there as
/// the only young large object, and, in statistics builds, counts one retired. The rooted array has the right elements
/// after two more minors.
Testing::TestCase testYlosUnreachableFreedAtMajor(
    "threaded-gc-04b: an unreachable YLOS object is retired by a major with no minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        auto& og = oldGen(alloc);
        HPointer keep = makeLargeIntArray(alloc, 1200, 5);
        alloc.getRootSet().addRoot(&keep);
        void* dead = alloc.resolve(makeLargeIntArray(alloc, 1500, 1));   // Not rooted.
        TEST_ASSERT(og.isYoungLarge(dead));
#if ENABLE_GC_STATS
        const uint64_t retired0 = ogLp(alloc).ylos_retired_major;
#endif
        alloc.majorGC();
        TEST_ASSERT(!og.isYoungLarge(dead));
        TEST_ASSERT(og.isYoungLarge(alloc.resolve(keep)));
        TEST_ASSERT(og.youngLargeCount() == 1);
#if ENABLE_GC_STATS
        TEST_ASSERT(ogLp(alloc).ylos_retired_major == retired0 + 1);
#endif
        alloc.minorGC();
        alloc.minorGC();
        checkLargeIntArray(alloc, keep, 1200, 5, "survivor");
        alloc.getRootSet().removeRoot(&keep);
    });

/// Checks that a YLOS array to which only a rooted tuple refers keeps its address and elements over minors and a major,
/// and ends up old, with the tuple outside the nursery.
Testing::TestCase testYlosReachedOnlyThroughNurseryObject(
    "threaded-gc-04b: a YLOS object reachable only through a young tuple survives",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        auto& og = oldGen(alloc);
        HPointer arr = makeLargeIntArray(alloc, 1500, 9);
        HPointer tup;
        {
            StackRootRangeGuard g(&arr, 1, 1);
            tup = alloc::tuple2(alloc::boxed(arr), alloc::unboxedInt(42), 0x4);   // b: Int
        }
        alloc.getRootSet().addRoot(&tup);
        auto arrOf = [&]() {
            return static_cast<Tuple2*>(alloc.resolve(tup))->a.p;
        };
        // Allocating the tuple or the garbage may itself run a minor, so the array's age at each step is not
        // checked here.
        void* a0 = alloc.resolve(arrOf());
        TEST_ASSERT(!alloc.isInNursery(a0));
        churn(3000);
        alloc.minorGC();
        TEST_ASSERT(alloc.resolve(arrOf()) == a0);
        checkLargeIntArray(alloc, arrOf(), 1500, 9, "through tuple, minor");
        alloc.majorGC();
        checkLargeIntArray(alloc, arrOf(), 1500, 9, "through tuple, major");
        for (int k = 0; k < 3; ++k) {
            churn(3000);
            alloc.minorGC();
        }
        TEST_ASSERT(!og.isYoungLarge(a0));
        TEST_ASSERT(!alloc.isInNursery(alloc.resolve(tup)));
        TEST_ASSERT(alloc.resolve(arrOf()) == a0);
        checkLargeIntArray(alloc, arrOf(), 1500, 9, "through tuple, promoted");
        alloc.getRootSet().removeRoot(&tup);
    });

/// Checks that a YLOS array that is a builder stays young, at age 0, over the minors run while it is filled in three
/// rounds, and has every element at the end. Once the builder bit is cleared it is still young after one minor, and is
/// then promoted. The elements are checked again after that and after a major.
Testing::TestCase testYlosBuilderNeverAges(
    "threaded-gc-04b: a YLOS builder stays age 0 while filled across minors",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        auto& og = oldGen(alloc);
        const size_t n = 1500;
        HPointer arr = alloc::allocArrayBuilder(n);
        alloc.getRootSet().addRoot(&arr);
        void* a0 = alloc.resolve(arr);
        TEST_ASSERT(og.isYoungLarge(a0));
        TEST_ASSERT(getHeader(a0)->builder == 1);
        // Every element is allocated after the array, so a builder that had been promoted would hold pointers to
        // younger objects.
        for (int round = 0; round < 3; ++round) {
            for (size_t i = round * (n / 3); i < (round + 1) * (n / 3); ++i) {
                HPointer e = alloc::allocInt(static_cast<i64>(i) * 11);
                alloc::arrayPush(static_cast<ElmArray*>(alloc.resolve(arr)), alloc::boxed(e), true);
            }
            churn(3000);
            alloc.minorGC();
            TEST_ASSERT(og.isYoungLarge(a0));
            TEST_ASSERT(getHeader(a0)->age == 0);
        }
        checkLargeIntArray(alloc, arr, n, 11, "builder filled");
        alloc::clear_builder(getHeader(a0));
        alloc.minorGC();
        TEST_ASSERT(og.isYoungLarge(a0));
        alloc.minorGC();                                  // Hands the array over.
        tenureMerge(alloc);
        TEST_ASSERT(!og.isYoungLarge(a0));
        checkLargeIntArray(alloc, arr, n, 11, "builder promoted");
        alloc.majorGC();
        checkLargeIntArray(alloc, arr, n, 11, "builder after major");
        alloc.getRootSet().removeRoot(&arr);
    });

/// Checks that after a minor two roots to one array still agree and its elements are right. That the minor reached the
/// array twice and scanned it once is checked only in statistics builds.
Testing::TestCase testYlosReachedTwiceScannedOnce(
    "threaded-gc-04b: a YLOS object with two roots is scanned once per minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(smallConfig(0));
        HPointer r1 = makeLargeIntArray(alloc, 1500, 4);
        HPointer r2 = r1;
        alloc.getRootSet().addRoot(&r1);
        alloc.getRootSet().addRoot(&r2);
#if ENABLE_GC_STATS
        const uint64_t reach0 = nurseryLp(alloc).ylos_reach_calls;
        const uint64_t scans0 = nurseryLp(alloc).ylos_scans;
#endif
        alloc.minorGC();
#if ENABLE_GC_STATS
        TEST_ASSERT(nurseryLp(alloc).ylos_reach_calls == reach0 + 2);
        TEST_ASSERT(nurseryLp(alloc).ylos_scans == scans0 + 1);
#endif
        TEST_ASSERT(alloc.resolve(r1) == alloc.resolve(r2));
        checkLargeIntArray(alloc, r1, 1500, 4, "two roots");
        alloc.getRootSet().removeRoot(&r2);
        alloc.getRootSet().removeRoot(&r1);
    });

// ============================================================================
// The write census and the YLOS
// ============================================================================

#if P1_CENSUS_COMPILED
namespace {
/// A scope in which the write census runs in mode `m` and samples every promoted object.
///
/// The constructor also clears the counts of all the census's detectors. The destructor clears those of detectors O and
/// W and returns the mode and the sampling rate to what the environment gives. The settings are process-wide.
struct YlosCensusMode {
    /// Sets the mode to `m`: 0 is off, 1 counts violations, and 2 aborts at the first.
    explicit YlosCensusMode(int m) {
        p1::setModeForTesting(m);
        p1::setSampleForTesting(1);
        p1::resetForTesting();
        NurserySpaceTestAccess::resetSurvivorWriteCensus();
    }
    ~YlosCensusMode() {
        p1::resetForTesting();
        p1::setSampleForTesting(0);
        p1::setModeForTesting(-1);
    }
};
}  // namespace
#endif

/// Checks detector W, which judges the writes of some heap helpers, `arrayPush` among them. A push into a YLOS array
/// that is not a builder is no violation before the array's first minor, and is counted as one violation after it.
/// Empty unless the census is compiled.
Testing::TestCase testYlosCensusWriteSiteCaught(
    "threaded-gc-04b: detector W judges a YLOS object like a nursery object",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        YlosCensusMode cm(1);
        auto& alloc = initAllocator(smallConfig(0));
        const size_t n = 1500;
        HPointer arr = alloc::allocArray(n);              // Not a builder.
        alloc.getRootSet().addRoot(&arr);
        TEST_ASSERT(oldGen(alloc).isYoungLarge(alloc.resolve(arr)));
        HPointer e = alloc::allocInt(1);
        alloc::arrayPush(static_cast<ElmArray*>(alloc.resolve(arr)), alloc::boxed(e), true);
        TEST_ASSERT(p1::countsForTesting().w_violations == 0);
        alloc.minorGC();
        TEST_ASSERT(oldGen(alloc).isYoungLarge(alloc.resolve(arr)));
        e = alloc::allocInt(2);
        alloc::arrayPush(static_cast<ElmArray*>(alloc.resolve(arr)), alloc::boxed(e), true);
        TEST_ASSERT(p1::countsForTesting().w_violations == 1);
        alloc.getRootSet().removeRoot(&arr);
#endif
    });

/// Checks detector O, which hashes promoted objects and compares them later. A direct write to an array that was
/// promoted in place is reported as at least one mismatch by the next major. The check that the count of recorded
/// objects rose does not show that the array was recorded, because its elements are promoted and recorded too; the
/// mismatch does. Empty unless the census is compiled.
Testing::TestCase testYlosCensusPromotedInPlaceRecorded(
    "threaded-gc-04b: detector O watches a YLOS object promoted in place",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        YlosCensusMode cm(1);
        auto& alloc = initAllocator(smallConfig(0));
        HPointer arr = makeLargeIntArray(alloc, 1500, 1);
        alloc.getRootSet().addRoot(&arr);
        alloc.minorGC();
        const uint64_t rec0 = p1::countsForTesting().o_recorded;
        alloc.minorGC();                                  // Hands the array over.
        tenureMerge(alloc);
        void* a0 = alloc.resolve(arr);
        TEST_ASSERT(!oldGen(alloc).isYoungLarge(a0));
        TEST_ASSERT(p1::countsForTesting().o_recorded > rec0);
        // Written directly, because detector W would see a push.
        static_cast<ElmArray*>(a0)->elements[7].p = static_cast<ElmArray*>(a0)->elements[8].p;
        alloc.majorGC();
        TEST_ASSERT(p1::countsForTesting().o_mismatched >= 1);
        alloc.getRootSet().removeRoot(&arr);
#endif
    });

/// Checks detector N, which hashes the survivors of a minor and compares them later, here at the next minor. With no
/// write, at least one young large object is compared and nothing differs. On a second heap, a direct write to an array
/// that has survived one minor gives at least one mismatch. Empty unless the census is compiled.
Testing::TestCase testYlosCensusSurvivorChecked(
    "threaded-gc-04b: detector N re-hashes YLOS survivors at the next minor",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if P1_CENSUS_COMPILED
        YlosCensusMode cm(1);
        auto& alloc = initAllocator(smallConfig(0));
        auto& nursery = AllocatorTestAccess::getThreadHeap(alloc)->getNursery();
        NurserySpaceTestAccess::setSurvivorWriteCensus(nursery, true);
        // In the region nursery the comparison is made only when a tenure job is finished, here by the next minor, and
        // a minor starts a job only if it has survivors of an earlier one to hand over. `warm` survives this first
        // minor, so the next one starts a job and the one after that compares.
        HPointer warm = alloc::listNil();
        alloc.getRootSet().addRoot(&warm);
        if (alloc.getConfig().nursery_regions == 1) { warm = alloc::allocInt(1); alloc.minorGC(); }
        HPointer arr = makeLargeIntArray(alloc, 1500, 1);
        alloc.getRootSet().addRoot(&arr);
        alloc.minorGC();                                  // Records the array.
        alloc.minorGC();                                  // Compares it.
        auto c1 = NurserySpaceTestAccess::survivorWriteCensusCounts();
        TEST_ASSERT(c1.ylos_checked >= 1);
        TEST_ASSERT(c1.mismatched == 0);
        NurserySpaceTestAccess::setSurvivorWriteCensus(nursery, false);
        alloc.getRootSet().removeRoot(&arr);
        alloc.getRootSet().removeRoot(&warm);

        auto& alloc2 = initAllocator(smallConfig(0));
        auto& nursery2 = AllocatorTestAccess::getThreadHeap(alloc2)->getNursery();
        NurserySpaceTestAccess::resetSurvivorWriteCensus();
        NurserySpaceTestAccess::setSurvivorWriteCensus(nursery2, true);
        HPointer warm2 = alloc::listNil();
        alloc2.getRootSet().addRoot(&warm2);
        if (alloc2.getConfig().nursery_regions == 1) { warm2 = alloc::allocInt(2); alloc2.minorGC(); }
        HPointer arr2 = makeLargeIntArray(alloc2, 1500, 1);
        alloc2.getRootSet().addRoot(&arr2);
        alloc2.minorGC();                                 // Records the array.
        ElmArray* a = static_cast<ElmArray*>(alloc2.resolve(arr2));
        TEST_ASSERT(oldGen(alloc2).isYoungLarge(a));
        a->elements[3].p = a->elements[4].p;
        alloc2.minorGC();
        auto c2 = NurserySpaceTestAccess::survivorWriteCensusCounts();
        TEST_ASSERT(c2.ylos_checked >= 1);
        TEST_ASSERT(c2.mismatched >= 1);
        NurserySpaceTestAccess::setSurvivorWriteCensus(nursery2, false);
        alloc2.getRootSet().removeRoot(&arr2);
        alloc2.getRootSet().removeRoot(&warm2);
#endif
    });

// ============================================================================
// Benchmark
// ============================================================================

/// Prints to stderr, for five values of `large_ptr_nursery_max_size` and three array sizes, the time taken and the
/// collector's counts when 24,000,000 boxed Ints are built into arrays, the last four of which are kept alive.
///
/// It checks nothing. It does nothing unless `ECO_E1_BENCH` starts with `1`, and is empty in builds without
/// `ENABLE_GC_STATS`. The smallest array is about 80 KB, and a heap with the default threshold puts no single object
/// over 8 KiB in the nursery, so all five settings put the arrays in the YLOS.
Testing::TestCase testE1LargeArrayPlacementBench(
    "threaded-gc-04b: E1 large-array placement bench (ECO_E1_BENCH=1 to run)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        const char* on = std::getenv("ECO_E1_BENCH");
        if (on == nullptr || on[0] != '1') return;
        const size_t arms[] = {0, 4 * MiB, 1 * MiB, 128 * KiB, 16 * KiB};
        const char* armName[] = {"A 0", "B 4M", "C 1M", "D 128K", "E 16K"};
        const size_t sizes[] = {10000, 100000, 1000000};
        const size_t kTotalElems = 24000000;   // For each setting and size.
        const size_t kLive = 4;                // Arrays kept alive.
        std::fprintf(stderr, "E1 arm     elems   wall_ms  minor_n minor_ms  minor_max_ms major_n major_ms "
                             "promoted_MB survived_MB nursery_n ylos_n ylos_promo ylos_reach\n");
        for (size_t s : sizes) {
            for (size_t a = 0; a < sizeof(arms) / sizeof(arms[0]); ++a) {
                HeapConfig cfg;
                cfg.large_ptr_nursery_max_size = arms[a];
                cfg.gc_thread_mode = 0;
                cfg.validate();
                auto& alloc = initAllocator(cfg);
                std::vector<HPointer> ring(kLive, alloc::listNil());
                StackRootRangeGuard ring_guard(ring.data(), ring.size(), ~uint64_t{0});
                const auto t0 = std::chrono::steady_clock::now();
                const size_t rounds = kTotalElems / s;
                for (size_t r = 0; r < rounds; ++r) {
                    HPointer arr = alloc::allocArrayBuilder(s);
                    StackRootRangeGuard g(&arr, 1, 1);
                    for (size_t i = 0; i < s; ++i) {
                        HPointer e = alloc::allocInt(static_cast<i64>(i));
                        alloc::arrayPush(static_cast<ElmArray*>(alloc.resolve(arr)),
                                         alloc::boxed(e), true);
                    }
                    alloc::clear_builder(getHeader(alloc.resolve(arr)));
                    ring[r % kLive] = arr;
                }
                const double wall_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(alloc);
                GCStats st;
                st.combine(h->getNursery().getStats());
                st.combine(h->getOldGen().getStats());
                st.combine(h->getStats());
                uint64_t prom = 0, surv = 0;
                for (int t = 0; t < GCStats::NUM_ALLOC_TAGS; ++t) {
                    prom += st.promoted_bytes_by_tag[t];
                    surv += st.survived_bytes_by_tag[t];
                }
                std::fprintf(stderr,
                    "E1 %-6s %8zu %9.1f %8llu %8.1f %12.2f %7llu %8.1f %11.1f %11.1f %9llu %6llu %10llu %10llu\n",
                    armName[a], s, wall_ms,
                    (unsigned long long)st.minor_gc_count, st.total_minor_gc_time_ns / 1e6,
                    st.max_minor_gc_time_ns / 1e6,
                    (unsigned long long)st.major_gc_count, st.total_major_gc_time_ns / 1e6,
                    prom / 1e6, surv / 1e6,
                    (unsigned long long)st.lp.nursery_allocs, (unsigned long long)st.lp.ylos_allocs,
                    (unsigned long long)st.lp.ylos_promoted_in_place,
                    (unsigned long long)st.lp.ylos_reach_calls);
            }
        }
#endif
    });
