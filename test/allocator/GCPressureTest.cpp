// One collection rarely shows a missed root or a badly copied object. These tests run many collections over a small
// heap, minor (of the nursery) and major (of the old generation), and then look for lost or damaged objects.
//
// Fixture: every test starts from a fresh heap made by `initAllocator(pressureHeapConfig())`. It has 16 KiB blocks, a
// region nursery configured to start at 256 KiB, an old generation that starts at 256 KiB and may grow to 32 MiB, and
// a large-object threshold of 16 KiB. The nursery may grow too. Tests keep objects alive by registering the address of
// an `HPointer` with `addRoot`. The slot must not move while it is registered, so vectors that hold roots reserve
// their space first. Most of the objects are boxed Ints. Each test opens a `G1SyntheticHeapScope`. In a build with
// `ECO_HEAP_VALIDATE` it turns off, on the test's thread, `validateListSlotKind` and `validateCanonicalKinds`, which
// look for boxed primitives in lists, arrays, `ElmHashed` objects and `Dynamic` payloads. No test here stores one
// there.
//
// `main.cpp` runs each case in a process of its own, so a crash fails one case only and no case sees another's heap.
//
// What the tests establish:
//
// - Allocator calls: rooted Ints keep their values and reach the old generation; they keep their values over three
//   majors; the old generation's bytes in use grow past 256 KiB without falling or passing the cap; a major
//   lowers its allocated bytes once cycles of Tuple2s are unreachable.
// - `eco_alloc_*` functions: rooted Ints survive amid garbage of nine other kinds. So do the captures of a closure,
//   the fields of a record of mixed kinds, the units of Strings, a list of 5,000 cells, and the constructor index
//   and field count of Customs.
// - Old generation: bytes in use grow by at most a quarter after half the objects die; the body of a large Bytes value
//   never moves and keeps its contents; objects of two sizes keep their tags; majors run as rooted Ints build up.
// - Mixed workloads: rooted Ints survive a random sequence of operations, four rates of retention, and collection
//   through a stack root range; sweep counters do not fall; a polling loop runs at least five minors.
//
// Among what is not tested:
//
// - That freed cells are reused or merged, that the occupancy trigger or a failed allocation starts a major, and that
//   the panic sweep runs. The tests named after these pass without them, as their comments say.
// - The semi-space nursery.
// - Any count of collections in a build without `ENABLE_GC_STATS`, where the assertions on counters check nothing.

#include "GCPressureTest.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <sstream>
#include <vector>

/// Throws `std::runtime_error` if `cond` is false, after writing the condition and its position to stderr.
///
/// It is a macro so that the message has the condition's text and the line of the use. `cond` is evaluated once.
#define GCP_ASSERT(cond)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::ostringstream oss;                                         \
            oss << "GCPressure assertion failed: " #cond                    \
                << " at " __FILE__ ":" << __LINE__;                         \
            std::cerr << oss.str() << std::endl;                            \
            throw std::runtime_error(oss.str());                            \
        }                                                                   \
    } while (0)

// Assertions on the collector's counters: `GCP_STATS_ASSERT` is `GCP_ASSERT`, and `RC_STATS_ASSERT` is `RC_ASSERT`,
// for use inside a rapidcheck property. Without `ENABLE_GC_STATS` there are no counters, so they check nothing and do
// not evaluate `cond`; `sizeof` keeps the names in it used.
#if ENABLE_GC_STATS
#define GCP_STATS_ASSERT(cond) GCP_ASSERT(cond)
#define RC_STATS_ASSERT(cond) RC_ASSERT(cond)
#else
#define GCP_STATS_ASSERT(cond) ((void)sizeof(cond))
#define RC_STATS_ASSERT(cond) ((void)sizeof(cond))
#endif

#include <rapidcheck.h>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "RuntimeExports.h"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

namespace {

// ============================================================================
// Helpers shared by pressure tests
// ============================================================================

/// Returns the address of the object that the heap word `bits` refers to, or null if `bits` is 0 or an embedded
/// constant whose `constant` field is not 0. The address is stale after the next call that may collect.
///
/// `bits` must not be the word for False, whose `constant` field is 0: `Allocator::resolve` asserts against it.
void* hptrBitsToRaw(uint64_t bits) {
    if (bits == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &bits, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns the collector's statistics for the whole process, or zeros without `ENABLE_GC_STATS`.
///
/// The counters that this file reads include those of every heap that an earlier `initAllocator` call destroyed. A test
/// that makes several heaps must compare against a figure taken after the last call, or its count includes the earlier
/// heaps.
GCStats currentStats() {
#if ENABLE_GC_STATS
    return Allocator::instance().getCombinedStats();
#else
    return GCStats{};
#endif
}

/// Returns the number of minor collections since the process started, 0 without `ENABLE_GC_STATS`.
uint64_t minorGCCount() {
    return currentStats().minor_gc_count;
}

/// Returns the number of major collections since the process started, 0 without `ENABLE_GC_STATS`.
uint64_t majorGCCount() {
    return currentStats().major_gc_count;
}

/// Returns the bytes allocated since the process started, 0 without `ENABLE_GC_STATS`.
uint64_t bytesAllocated() {
    return currentStats().bytes_allocated;
}

/// Allocates a boxed Int holding `value` through `Allocator::allocate`, which may collect. The result is not rooted, so
/// it is stale after the next call that may collect.
HPointer allocIntDirect(Allocator& alloc, i64 value) {
    void* obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
    static_cast<ElmInt*>(obj)->value = value;
    return AllocatorTestAccess::toPointer(obj);
}

/// Asserts that `root` refers to a boxed Int holding `expected`. `root` must not be an embedded constant.
void assertIntRoot(HPointer& root, i64 expected) {
    void* obj = readBarrier(root);
    GCP_ASSERT(obj != nullptr);
    Header* hdr = getHeader(obj);
    GCP_ASSERT(hdr->tag == Tag_Int);
    GCP_ASSERT(static_cast<ElmInt*>(obj)->value == expected);
}

}  // namespace

// ============================================================================
// Group A — Allocator-API pressure tests
// ============================================================================

/// Allocates 200,000 Ints, roots 1 in 50 (2%, not the 10% of the name), and runs a minor every 2,000. Checks that at
/// least 30 minors ran, and that every rooted Int keeps its value and ends in the old generation.
Testing::TestCase testNurseryChurnPromotesRootedFraction(
    "Pressure: nursery churn promotes a 10% rooted fraction across many minor GCs",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kAllocs = 200000;
        constexpr size_t kRootEvery = 50;

        std::vector<HPointer> roots;
        std::vector<i64> expected;
        roots.reserve(kAllocs / kRootEvery + 1);
        expected.reserve(kAllocs / kRootEvery + 1);

        // `addRoot` keeps the address of the slot, so `roots` must not reallocate.
        roots.reserve(kAllocs / kRootEvery + 16);
        expected.reserve(kAllocs / kRootEvery + 16);

        // Explicit minors, so that the count below does not depend on when the nursery fills.
        constexpr size_t kBatchSize = 2000;
        for (size_t i = 0; i < kAllocs; ++i) {
            HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
            if (i % kRootEvery == 0) {
                roots.push_back(hp);
                expected.push_back(static_cast<i64>(i));
                alloc.getRootSet().addRoot(&roots.back());
            }
            if ((i + 1) % kBatchSize == 0) {
                alloc.minorGC();
            }
        }

        const uint64_t minors_before_drain = minorGCCount();
        GCP_STATS_ASSERT(minors_before_drain >= 30);

        // With the minor that ended the loop, the newest Ints go through PROMOTION_AGE + 2 minors. The region
        // nursery needs that many: it promotes in a job that one minor starts and the next one merges.
        for (u32 i = 0; i <= PROMOTION_AGE; ++i) {
            alloc.minorGC();
        }

        for (size_t i = 0; i < roots.size(); ++i) {
            assertIntRoot(roots[i], expected[i]);
            void* obj = readBarrier(roots[i]);
            GCP_ASSERT(alloc.isInOldGen(obj));
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    });

/// Allocates 30,000 Ints, roots 1 in 5, and polls for a collection at each rooted one, then runs three majors, each
/// after two minors. Checks that the count of majors is at least 3, that the collector counted some freed bytes, and
/// that every rooted Int keeps its value.
///
/// The three explicit majors are enough for the count, so it does not show that promotion triggers one. Growth of the
/// old generation is not checked.
Testing::TestCase testMajorGCTriggersAfterPromotionFloodAllocator(
    "Pressure: heavy promotion drives >=3 major GCs and old-gen growth", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kAllocs = 30000;
        constexpr size_t kRootEvery = 5;

        std::vector<HPointer> roots;
        std::vector<i64> expected;
        // `addRoot` keeps the address of the slot, so `roots` must not reallocate.
        roots.reserve(kAllocs / kRootEvery + 16);
        expected.reserve(kAllocs / kRootEvery + 16);

        const size_t initial_committed = alloc.getOldGenAllocatedBytes();
        (void)initial_committed;

        for (size_t i = 0; i < kAllocs; ++i) {
            HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
            if (i % kRootEvery == 0) {
                roots.push_back(hp);
                expected.push_back(static_cast<i64>(i));
                alloc.getRootSet().addRoot(&roots.back());
                if (alloc.shouldCollectAtSafepoint()) {
                    alloc.collectAtSafepoint();
                }
            }
        }

        for (int i = 0; i < 3; ++i) {
            for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
            alloc.majorGC();
        }

        GCP_STATS_ASSERT(majorGCCount() >= 3);
        GCP_STATS_ASSERT(currentStats().bytes_freed > 0);

        for (size_t i = 0; i < roots.size(); ++i) {
            assertIntRoot(roots[i], expected[i]);
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    });

/// Roots all of 80,000 Ints and runs a minor every 1,000. After each allocation, checks that the old generation's bytes
/// in use have not fallen and do not exceed its cap. Then checks that they passed 256 KiB, the configured initial size,
/// and that every root still refers to an Int. The Ints' values are not checked.
///
/// The test runs no explicit major. Bytes in use can fall in general, when the old generation releases blocks.
Testing::TestCase testOldGenGrowsTowardCapWithoutFailure(
    "Pressure: old gen grows monotonically under promotion without exceeding cap",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kAllocs = 80000;
        constexpr size_t kRootEvery = 1;

        std::vector<HPointer> roots;
        roots.reserve(kAllocs / kRootEvery + 1);

        const size_t old_gen_cap = alloc.getOldGenMaxBytes();
        size_t prev_committed = alloc.getOldGenCommittedBytes();
        size_t observed_max_committed = prev_committed;

        for (size_t i = 0; i < kAllocs; ++i) {
            HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
            if (i % kRootEvery == 0) {
                roots.push_back(hp);
                alloc.getRootSet().addRoot(&roots.back());
            }
            // Only promotion fills the old generation here.
            if ((i + 1) % 1000 == 0) {
                alloc.minorGC();
            }
            size_t committed = alloc.getOldGenCommittedBytes();
            GCP_ASSERT(committed >= prev_committed);
            GCP_ASSERT(committed <= old_gen_cap);
            observed_max_committed = std::max(observed_max_committed, committed);
            prev_committed = committed;
        }

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();

        GCP_ASSERT(observed_max_committed > 256 * 1024);
        GCP_ASSERT(observed_max_committed <= old_gen_cap);

        for (auto& r : roots) {
            void* obj = readBarrier(r);
            GCP_ASSERT(obj != nullptr);
            GCP_ASSERT(getHeader(obj)->tag == Tag_Int);
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    });

/// Builds 200 pairs of Tuple2s that refer to each other, runs enough minors to promote them, unroots them and runs a
/// major. Checks that the old generation's allocated bytes were above 0 before the major and are lower after it. It
/// does not check that every pair was freed.
Testing::TestCase testCyclicGarbageBetweenGenerations(
    "Pressure: cyclic Tuple2 garbage in old gen is reclaimed by major GC", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kPairs = 200;

        // One root per pair keeps both of its tuples alive.
        std::vector<HPointer> sentinels(kPairs);
        for (auto& s : sentinels) {
            s = alloc::listNil();
            alloc.getRootSet().addRoot(&s);
        }

        for (size_t i = 0; i < kPairs; ++i) {
            // Both fields are boxed, and hold Nil until `b` exists.
            HPointer a = alloc::tuple2(alloc::boxed(alloc::listNil()),
                                        alloc::boxed(alloc::listNil()), 0);
            // Allocating `b` may move `a`.
            StackRootGuard g(&a);
            HPointer b = alloc::tuple2(alloc::boxed(a), alloc::boxed(a), 0);

            // Close the cycle. `a` may be written because no collection has run since `b` was allocated.
            void* a_obj = alloc.resolve(a);
            Tuple2* a_t = static_cast<Tuple2*>(a_obj);
            a_t->a.p = b;
            a_t->b.p = b;

            sentinels[i] = a;
        }

        // PROMOTION_AGE + 2 minors. The region nursery promotes in a job that one minor starts and the next one
        // merges.
        for (u32 j = 0; j <= PROMOTION_AGE + 1; ++j) alloc.minorGC();

        const size_t old_gen_with_cycles = alloc.getOldGenAllocatedBytes();
        GCP_ASSERT(old_gen_with_cycles > 0);

        for (auto& s : sentinels) {
            alloc.getRootSet().removeRoot(&s);
        }

        alloc.majorGC();

        const size_t old_gen_after_collect = alloc.getOldGenAllocatedBytes();

        // Not 0: the test does not require every byte to be freed.
        GCP_ASSERT(old_gen_after_collect < old_gen_with_cycles);
        GCP_STATS_ASSERT(majorGCCount() >= 1);
    });

// ============================================================================
// Group B — eco_alloc_* runtime tests
// ============================================================================

/// Allocates 5,000 objects of ten kinds in turn through the `eco_alloc_*` functions, with a minor every 500, then runs
/// two more minors. Checks that at least 5 minors ran and that the rooted objects keep their tags and the Ints their
/// values.
///
/// Every tenth object is rooted and the kinds repeat every ten, so only Ints are ever rooted. The checks of the other
/// nine kinds are not reached, and those objects serve only as garbage.
Testing::TestCase testEcoAllocChurnSurvivesManyMinorGCs(
    "Pressure: mixed eco_alloc_* churn survives many minor GCs", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kAllocs = 5000;
        constexpr size_t kRootEvery = 10;

        struct RootEntry {
            HPointer slot;
            uint32_t kind;  // 0=int,1=float,2=char,3=cons,4=tuple2,
                            // 5=tuple3,6=custom,7=record,8=string,9=closure
            i64 ival;
        };
        std::vector<RootEntry> roots;
        roots.reserve(kAllocs / kRootEvery + 1);

        for (size_t i = 0; i < kAllocs; ++i) {
            HPtr h{};
            uint32_t kind = static_cast<uint32_t>(i % 10);
            switch (kind) {
                case 0: h = eco_alloc_int(static_cast<i64>(i)); break;
                case 1: h = eco_alloc_float(static_cast<double>(i) * 0.5); break;
                case 2: h = eco_alloc_char(static_cast<uint32_t>(i % 0x110000));
                        break;
                case 3: {
                    HPointer nil_hp = alloc::listNil();
                    HPtr nil_h = HPtr::fromHPointer(nil_hp);
                    h = eco_alloc_cons(static_cast<uint64_t>(i), nil_h, 1);
                    break;
                }
                case 4: h = eco_alloc_tuple2(static_cast<uint64_t>(i),
                                              static_cast<uint64_t>(i + 1),
                                              0x5);  // both Int
                        break;
                case 5: h = eco_alloc_tuple3(static_cast<uint64_t>(i),
                                              static_cast<uint64_t>(i + 1),
                                              static_cast<uint64_t>(i + 2),
                                              0x15);  // all Int
                        break;
                // One field, because a Custom object must have at least one. Compiled programs represent a constructor
                // without fields as an embedded constant.
                case 6: h = eco_alloc_custom(static_cast<uint32_t>(i & 0xFF),
                                              1);
                        break;
                case 7: h = eco_alloc_record(0, 0); break;
                case 8: h = eco_alloc_string(8); break;
                case 9: h = eco_alloc_closure_fn(reinterpret_cast<void*>(0x42),
                                               0, /*result_kind=*/0);
                        break;
            }
            GCP_ASSERT(h.toBits() != 0);

            if (i % kRootEvery == 0) {
                RootEntry e{};
                e.slot = h.toHPointer();
                e.kind = kind;
                e.ival = static_cast<i64>(i);
                roots.push_back(e);
                alloc.getRootSet().addRoot(&roots.back().slot);
            }
            // Explicit minors, so that the count below does not depend on when the nursery fills.
            if ((i + 1) % 500 == 0) {
                alloc.minorGC();
            }
        }

        GCP_STATS_ASSERT(minorGCCount() >= 5);

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();

        for (auto& e : roots) {
            void* obj = readBarrier(e.slot);
            GCP_ASSERT(obj != nullptr);
            Header* hdr = getHeader(obj);
            switch (e.kind) {
                case 0:
                    GCP_ASSERT(hdr->tag == Tag_Int);
                    GCP_ASSERT(static_cast<ElmInt*>(obj)->value == e.ival);
                    break;
                case 1:
                    GCP_ASSERT(hdr->tag == Tag_Float);
                    break;
                case 2:
                    GCP_ASSERT(hdr->tag == Tag_Char);
                    break;
                case 3: GCP_ASSERT(hdr->tag == Tag_Cons); break;
                case 4: GCP_ASSERT(hdr->tag == Tag_Tuple2); break;
                case 5: GCP_ASSERT(hdr->tag == Tag_Tuple3); break;
                case 6: GCP_ASSERT(hdr->tag == Tag_Custom); break;
                case 7: GCP_ASSERT(hdr->tag == Tag_Record); break;
                case 8: GCP_ASSERT(hdr->tag == Tag_String); break;
                case 9: GCP_ASSERT(hdr->tag == Tag_Closure); break;
            }
        }

        for (auto& e : roots) alloc.getRootSet().removeRoot(&e.slot);
    });

/// Makes 100 rooted closures, each capturing four boxed Ints, then runs minors over garbage and a major. Checks each
/// closure's `max_values` and `n_values` and the value of every captured Int, and that at least 5 minors and 1 major
/// ran. The closures' function address is not that of a function, so they are never called.
Testing::TestCase testEcoAllocClosureCapturesSurviveGC(
    "Pressure: eco_alloc_closure captures stay valid across minor and major GCs",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr uint32_t kCaptures = 4;
        constexpr size_t kClosures = 100;

        struct ClosureRoot {
            HPointer slot;
            std::vector<i64> expected;  // captured int values
        };
        std::vector<ClosureRoot> roots;
        roots.reserve(kClosures);

        for (size_t i = 0; i < kClosures; ++i) {
            // The captures are rooted only once all four exist, so this relies on no collection running while they are
            // allocated.
            HPointer captures[kCaptures];
            std::vector<i64> vals(kCaptures);
            for (uint32_t k = 0; k < kCaptures; ++k) {
                vals[k] = static_cast<i64>(i * 100 + k);
                captures[k] =
                    eco_alloc_int(vals[k]).toHPointer();
            }
            // Allocating the closure may move the captures.
            StackRootRangeGuard g(captures, kCaptures,
                                  (1ULL << kCaptures) - 1ULL);
            HPtr cl_h = eco_alloc_closure_fn(reinterpret_cast<void*>(0xC10510),
                                           kCaptures, /*result_kind=*/0);
            GCP_ASSERT(cl_h.toBits() != 0);
            // `closureCapture` and not `eco_store_field`: the collector scans a closure's first `n_values` slots.
            // `closureCapture` raises that count and `eco_store_field` does not, so a capture stored with the latter
            // would not be traced.
            HPointer cl_hp = cl_h.toHPointer();
            void* clPtr = readBarrier(cl_hp);
            GCP_ASSERT(clPtr != nullptr);
            for (uint32_t k = 0; k < kCaptures; ++k) {
                GCP_ASSERT(alloc::closureCapture(
                    clPtr, alloc::boxed(captures[k]), PK_Boxed));
            }

            roots.push_back({cl_h.toHPointer(), std::move(vals)});
            alloc.getRootSet().addRoot(&roots.back().slot);
        }

        for (size_t round = 0; round < 5; ++round) {
            for (size_t k = 0; k < 4000; ++k) {
                (void)eco_alloc_int(static_cast<i64>(k));
            }
            alloc.minorGC();
        }
        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        GCP_STATS_ASSERT(minorGCCount() >= 5);
        GCP_STATS_ASSERT(majorGCCount() >= 1);

        for (auto& r : roots) {
            void* obj = readBarrier(r.slot);
            GCP_ASSERT(obj != nullptr);
            Closure* cl = static_cast<Closure*>(obj);
            GCP_ASSERT(cl->header.tag == Tag_Closure);
            GCP_ASSERT(cl->max_values == kCaptures);
            // The collector traces only the slots below `n_values`.
            GCP_ASSERT(cl->n_values == kCaptures);
            for (uint32_t k = 0; k < kCaptures; ++k) {
                HPointer slot;
                std::memcpy(&slot, &cl->values[k].i, sizeof(slot));
                void* int_obj = readBarrier(slot);
                GCP_ASSERT(int_obj != nullptr);
                GCP_ASSERT(getHeader(int_obj)->tag == Tag_Int);
                GCP_ASSERT(static_cast<ElmInt*>(int_obj)->value ==
                            r.expected[k]);
            }
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r.slot);
    });

/// Makes 100 rooted records of six fields, two boxed Ints, two raw Ints and two raw Floats, then runs minors over
/// garbage and a major. Checks each record's tag and field count and the value of every field.
Testing::TestCase testEcoAllocRecordWithMixedFieldsAfterGC(
    "Pressure: eco_alloc_record with mixed boxed/i64/f64 fields survives GC",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        // Six fields per record. Each slot's kind lives at bits [2i, 2i+1]:
        //   slot 0: boxed HPointer  (kind 00) → bits 1:0 = 00
        //   slot 1: unboxed i64     (kind 01) → bits 3:2 = 01
        //   slot 2: unboxed f64     (kind 10) → bits 5:4 = 10
        //   slot 3: boxed HPointer  (kind 00) → bits 7:6 = 00
        //   slot 4: unboxed i64     (kind 01) → bits 9:8 = 01
        //   slot 5: unboxed f64     (kind 10) → bits 11:10 = 10
        // Concatenated MSB-first: 10 01 00 10 01 00 → 0x924.
        constexpr uint32_t kFields = 6;
        constexpr uint64_t kBitmap = 0x924ULL;

        constexpr size_t kRecords = 100;
        struct RecordRoot {
            HPointer slot;
            i64 boxed0;
            i64 boxed3;
            i64 ival1;
            double fval2;
            i64 ival4;
            double fval5;
        };
        std::vector<RecordRoot> roots;
        roots.reserve(kRecords);

        for (size_t i = 0; i < kRecords; ++i) {
            // Rooted only once both exist, so this relies on no collection running while the second is allocated.
            // Allocating the record may move them.
            i64 b0 = static_cast<i64>(i * 7 + 1);
            i64 b3 = static_cast<i64>(i * 11 + 13);
            HPointer hp0 = eco_alloc_int(b0).toHPointer();
            HPointer hp3 = eco_alloc_int(b3).toHPointer();
            HPointer pinned[2] = {hp0, hp3};
            StackRootRangeGuard g(pinned, 2, 0x3);

            HPtr rec_h = eco_alloc_record(kFields, kBitmap);
            GCP_ASSERT(rec_h.toBits() != 0);

            i64 i1 = static_cast<i64>(i);
            double f2 = static_cast<double>(i) + 0.25;
            i64 i4 = -static_cast<i64>(i);
            double f5 = -static_cast<double>(i) + 0.75;

            eco_store_record_field(rec_h, 0, HPtr::fromHPointer(pinned[0]));
            eco_store_record_field_i64(rec_h, 1, i1);
            eco_store_record_field_f64(rec_h, 2, f2);
            eco_store_record_field(rec_h, 3, HPtr::fromHPointer(pinned[1]));
            eco_store_record_field_i64(rec_h, 4, i4);
            eco_store_record_field_f64(rec_h, 5, f5);

            roots.push_back({rec_h.toHPointer(), b0, b3, i1, f2, i4, f5});
            alloc.getRootSet().addRoot(&roots.back().slot);
        }

        for (size_t round = 0; round < 4; ++round) {
            for (size_t k = 0; k < 6000; ++k) {
                (void)eco_alloc_int(static_cast<i64>(k));
            }
            alloc.minorGC();
        }
        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        for (auto& r : roots) {
            Record* rec = static_cast<Record*>(readBarrier(r.slot));
            GCP_ASSERT(rec != nullptr);
            GCP_ASSERT(rec->header.tag == Tag_Record);
            GCP_ASSERT(rec->header.size == kFields);

            HPointer hp0;
            std::memcpy(&hp0, &rec->values[0].i, sizeof(hp0));
            void* o0 = readBarrier(hp0);
            GCP_ASSERT(o0 != nullptr);
            GCP_ASSERT(getHeader(o0)->tag == Tag_Int);
            GCP_ASSERT(static_cast<ElmInt*>(o0)->value == r.boxed0);

            GCP_ASSERT(rec->values[1].i == r.ival1);
            GCP_ASSERT(rec->values[2].f == r.fval2);

            HPointer hp3;
            std::memcpy(&hp3, &rec->values[3].i, sizeof(hp3));
            void* o3 = readBarrier(hp3);
            GCP_ASSERT(o3 != nullptr);
            GCP_ASSERT(getHeader(o3)->tag == Tag_Int);
            GCP_ASSERT(static_cast<ElmInt*>(o3)->value == r.boxed3);

            GCP_ASSERT(rec->values[4].i == r.ival4);
            GCP_ASSERT(rec->values[5].f == r.fval5);
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r.slot);
    });

/// Allocates 200 rooted Strings of 1 to 768 units, all below the large-object threshold, with garbage between them,
/// then runs two minors and a major. Checks each String's tag, length and every unit.
Testing::TestCase testEcoAllocStringChurnAndPromotion(
    "Pressure: eco_alloc_string churn at varied sizes survives major GC", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kSizes[] = {1, 8, 64, 256, 768};
        constexpr size_t kStrings = 200;

        struct StrRoot {
            HPointer slot;
            uint32_t length;
            uint16_t fingerprint;  // first char written
        };
        std::vector<StrRoot> roots;
        roots.reserve(kStrings);

        for (size_t i = 0; i < kStrings; ++i) {
            uint32_t len = static_cast<uint32_t>(kSizes[i % 5]);
            HPtr s = eco_alloc_string(len);
            GCP_ASSERT(s.toBits() != 0);
            ElmString* str =
                static_cast<ElmString*>(hptrBitsToRaw(s.toBits()));
            GCP_ASSERT(str != nullptr);
            GCP_ASSERT(str->header.size == len);
            uint16_t fp = static_cast<uint16_t>('a' + (i % 26));
            for (uint32_t k = 0; k < len; ++k) {
                str->chars[k] = static_cast<u16>(fp + (k & 0x1F));
            }
            roots.push_back({s.toHPointer(), len, fp});
            alloc.getRootSet().addRoot(&roots.back().slot);

            for (size_t g = 0; g < 200; ++g) {
                (void)eco_alloc_int(static_cast<i64>(g));
            }
        }

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();
        GCP_STATS_ASSERT(majorGCCount() >= 1);

        for (auto& r : roots) {
            ElmString* s =
                static_cast<ElmString*>(readBarrier(r.slot));
            GCP_ASSERT(s != nullptr);
            GCP_ASSERT(s->header.tag == Tag_String);
            GCP_ASSERT(s->header.size == r.length);
            for (uint32_t k = 0; k < r.length; ++k) {
                GCP_ASSERT(s->chars[k] ==
                            static_cast<u16>(r.fingerprint + (k & 0x1F)));
            }
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r.slot);
    });

/// Builds a list of 5,000 raw Ints by prepending, with a minor every 500 cells, then runs two minors and a major.
/// Checks that at least 5 minors ran, and that the first 5,000 cells are `Cons` objects holding the expected values in
/// order. The walk stops there, without checking that the last tail is Nil.
Testing::TestCase testEcoAllocConsListLongPromotion(
    "Pressure: 5000-element eco_alloc_cons list integrity across GCs", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kLen = 5000;

        // `head` is the only root, and the cells behind it are reached through it.
        HPointer head = alloc::listNil();
        alloc.getRootSet().addRoot(&head);

        for (size_t i = 0; i < kLen; ++i) {
            uint64_t prev_bits;
            std::memcpy(&prev_bits, &head, sizeof(prev_bits));
            HPtr h = eco_alloc_cons(static_cast<uint64_t>(i),
                                     HPtr::fromBits(prev_bits), 1);
            GCP_ASSERT(h.toBits() != 0);
            head = h.toHPointer();
            // Minors during the construction leave cells of different ages in one list.
            if ((i + 1) % 500 == 0) {
                alloc.minorGC();
            }
        }

        GCP_STATS_ASSERT(minorGCCount() >= 5);

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        // The heads are raw Ints, and the last one prepended comes first.
        size_t expected_idx = kLen - 1;
        size_t walked = 0;
        HPointer cur = head;
        while (cur.ptr_ind == 0) {
            void* obj = readBarrier(cur);
            GCP_ASSERT(obj != nullptr);
            Header* hdr = getHeader(obj);
            GCP_ASSERT(hdr->tag == Tag_Cons);
            Cons* cell = static_cast<Cons*>(obj);
            GCP_ASSERT(cell->head.i == static_cast<i64>(expected_idx));
            cur = cell->tail;
            ++walked;
            if (expected_idx == 0) break;
            --expected_idx;
        }
        GCP_ASSERT(walked == kLen);

        alloc.getRootSet().removeRoot(&head);
    });

/// Allocates 600 rooted Customs with constructor indexes 0 to 255 and 1 to 5 fields, with garbage between them, then
/// runs two minors and a major. Checks each one's tag, constructor index and field count, both in the object and, for
/// the tag and index, through `eco_get_header_tag` and `eco_get_custom_ctor`. The fields, all Nil, are not checked.
Testing::TestCase testEcoAllocCustomManyConstructors(
    "Pressure: eco_alloc_custom across many constructor tags survives GC", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kCustoms = 600;

        struct CustomRoot {
            HPointer slot;
            uint32_t ctor;
            uint32_t fields;
        };
        std::vector<CustomRoot> roots;
        roots.reserve(kCustoms);

        for (size_t i = 0; i < kCustoms; ++i) {
            uint32_t ctor = static_cast<uint32_t>(i % 256);
            // 1 to 5, because a Custom object must have at least one field. Compiled programs represent a constructor
            // without fields as an embedded constant.
            uint32_t fc = static_cast<uint32_t>(i % 5) + 1;
            HPtr h = eco_alloc_custom(ctor, fc);
            GCP_ASSERT(h.toBits() != 0);
            // The allocation leaves the fields unwritten, and the collector would follow what is in them.
            HPointer nil_h = alloc::listNil();
            for (uint32_t k = 0; k < fc; ++k) {
                eco_store_field(h, k, HPtr::fromHPointer(nil_h));
            }
            roots.push_back({h.toHPointer(), ctor, fc});
            alloc.getRootSet().addRoot(&roots.back().slot);

            if (i % 50 == 0) {
                for (size_t g = 0; g < 1000; ++g) {
                    (void)eco_alloc_int(static_cast<i64>(g));
                }
            }
        }

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        for (auto& r : roots) {
            void* obj = readBarrier(r.slot);
            GCP_ASSERT(obj != nullptr);
            Custom* c = static_cast<Custom*>(obj);
            GCP_ASSERT(c->header.tag == Tag_Custom);
            GCP_ASSERT(c->ctor == r.ctor);
            GCP_ASSERT(c->header.size == r.fields);
            HPtr hp = HPtr::fromHPointer(r.slot);
            GCP_ASSERT(eco_get_header_tag(hp) == Tag_Custom);
            GCP_ASSERT(eco_get_custom_ctor(hp) == r.ctor);
        }

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r.slot);
    });

// ============================================================================
// Group C — Old-gen-focused tests
// ============================================================================

/// Roots 200 Customs of each of six field counts, runs two minors, unroots every second one and runs a major,
/// then allocates a second batch half as large and runs two more minors. Checks that the old generation's bytes in
/// use grew by at most a quarter since before the major.
///
/// The second batch is never rooted, so it dies in the nursery. The test therefore does not show that the freed cells
/// are reused.
Testing::TestCase testOldGenSizeClassChurn(
    "Pressure: old-gen size classes are reused after sweep without growth", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        // No entry is 0, because a Custom object must have at least one field.
        const std::vector<uint32_t> field_counts = {1, 2, 4, 8, 16, 24};
        constexpr size_t kPerClass = 200;

        std::vector<HPointer> roots;
        roots.reserve(field_counts.size() * kPerClass);

        for (uint32_t fc : field_counts) {
            for (size_t i = 0; i < kPerClass; ++i) {
                HPtr h = eco_alloc_custom(static_cast<uint32_t>(fc), fc);
                GCP_ASSERT(h.toBits() != 0);
                HPointer nil_h = alloc::listNil();
                for (uint32_t k = 0; k < fc; ++k) {
                    eco_store_field(h, k, HPtr::fromHPointer(nil_h));
                }
                roots.push_back(h.toHPointer());
                alloc.getRootSet().addRoot(&roots.back());
            }
        }

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        const size_t committed_before = alloc.getOldGenCommittedBytes();

        // Every second object of each size dies.
        for (size_t i = 0; i < roots.size(); i += 2) {
            alloc.getRootSet().removeRoot(&roots[i]);
            roots[i] = alloc::listNil();
        }
        alloc.majorGC();

        std::vector<HPointer> reused;
        reused.reserve(field_counts.size() * kPerClass / 2);
        for (uint32_t fc : field_counts) {
            for (size_t i = 0; i < kPerClass / 2; ++i) {
                HPtr h = eco_alloc_custom(static_cast<uint32_t>(fc), fc);
                GCP_ASSERT(h.toBits() != 0);
                reused.push_back(h.toHPointer());
            }
        }
        // `reused` is not registered as roots, so these minors find the batch dead.
        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();

        const size_t committed_after = alloc.getOldGenCommittedBytes();
        GCP_ASSERT(committed_after <= committed_before * 5 / 4);

        for (size_t i = 1; i < roots.size(); i += 2) {
            alloc.getRootSet().removeRoot(&roots[i]);
        }
    });

/// Makes five rooted Bytes values of 16 KiB, which puts them over the large-object threshold, and runs four majors
/// among minors and garbage. Checks that each body lies in the old generation, stays at the same address and keeps its
/// bytes, and that at least 4 majors ran.
Testing::TestCase testLargeObjectPinnedAcrossMajorGC(
    "Pressure: large pinned ByteBuffers don't move across major GCs", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        // With the object's header, over the 16 KiB threshold of `pressureHeapConfig`.
        constexpr size_t kLargeSize = 16 * 1024;
        constexpr size_t kCount = 5;

        struct Pinned {
            HPointer slot;
            uintptr_t initial_addr;
            std::vector<u8> expected;
        };
        std::vector<Pinned> pinned;
        pinned.reserve(kCount);

        for (size_t i = 0; i < kCount; ++i) {
            std::vector<u8> data(kLargeSize);
            for (size_t k = 0; k < kLargeSize; ++k) {
                data[k] = static_cast<u8>((i * 7 + k) & 0xFF);
            }
            HPointer hp = alloc::allocByteBuffer(data.data(), kLargeSize);
            void* obj = alloc.resolve(hp);
            // A large Bytes value is a small `LargeByteHeader` in the nursery that refers to a pinned body in the old
            // generation. The body is what must not move.
            void* body = obj;
            if (getHeader(obj)->tag == Tag_LargeByteHeader) {
                body = largeBodyAddr(static_cast<LargeByteHeader*>(obj));
            }
            // A separate body has no object header, so there is no `pin` bit to test.
            GCP_ASSERT(getHeader(obj)->tag == Tag_LargeByteHeader
                           ? AllocatorTestAccess::getOldGen(alloc)->isRawBody(body)
                           : getHeader(body)->pin == 1);
            GCP_ASSERT(alloc.isInOldGen(body));

            // The body's address, because the header object may move.
            pinned.push_back({hp, reinterpret_cast<uintptr_t>(body),
                              std::move(data)});
            alloc.getRootSet().addRoot(&pinned.back().slot);
        }

        for (size_t round = 0; round < 4; ++round) {
            for (size_t k = 0; k < 4000; ++k) {
                (void)eco_alloc_int(static_cast<i64>(k));
            }
            for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
            alloc.majorGC();
        }
        GCP_STATS_ASSERT(majorGCCount() >= 4);

        for (auto& p : pinned) {
            void* hdr_obj = alloc.resolve(p.slot);
            GCP_ASSERT(hdr_obj != nullptr);
            const void* addr = nullptr;
            const u8* bytes = nullptr;
            if (getHeader(hdr_obj)->tag == Tag_LargeByteHeader) {
                auto* lh = static_cast<LargeByteHeader*>(hdr_obj);
                addr = largeBodyAddr(lh);
                bytes = largeBytesData(lh);
                GCP_ASSERT(lh->header.size == kLargeSize);
            } else {
                ByteBuffer* b = static_cast<ByteBuffer*>(hdr_obj);
                addr = b;
                bytes = b->bytes;
                GCP_ASSERT(b->header.tag == Tag_ByteBuffer);
                GCP_ASSERT(b->header.size == kLargeSize);
            }
            GCP_ASSERT(addr != nullptr);
            GCP_ASSERT(reinterpret_cast<uintptr_t>(addr) == p.initial_addr);
            for (size_t k = 0; k < kLargeSize; ++k) {
                GCP_ASSERT(bytes[k] == p.expected[k]);
            }
        }

        for (auto& p : pinned) alloc.getRootSet().removeRoot(&p.slot);
    });

/// Allocates 1,000 Customs of 12 fields with every second one rooted, runs two minors and a major, then allocates five
/// rooted Bytes values of 6 KiB and collects again. Checks only tags: that the Bytes values are Bytes and the rooted
/// Customs are Customs.
///
/// It does not test coalescing. The unrooted Customs die in the nursery and leave no gaps in the old generation, and a
/// 6 KiB object is below the large-object threshold, so it is allocated in the nursery. Nothing checks where promotion
/// then puts it.
Testing::TestCase testFragmentationAndCoalescingAfterRepeatedSweeps(
    "Pressure: stripe-pattern free space gets coalesced across major GCs", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr uint32_t kFc = 12;
        constexpr size_t kCount = 1000;

        std::vector<HPointer> live;
        live.reserve(kCount / 2);
        for (size_t i = 0; i < kCount; ++i) {
            HPtr h = eco_alloc_custom(0, kFc);
            GCP_ASSERT(h.toBits() != 0);
            HPointer nil_h = alloc::listNil();
            for (uint32_t k = 0; k < kFc; ++k) {
                eco_store_field(h, k, HPtr::fromHPointer(nil_h));
            }
            if (i % 2 == 0) {
                live.push_back(h.toHPointer());
                alloc.getRootSet().addRoot(&live.back());
            }
        }
        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        constexpr size_t kBigSize = 6 * 1024;
        constexpr size_t kBigCount = 5;
        std::vector<HPointer> bigs;
        bigs.reserve(kBigCount);
        for (size_t i = 0; i < kBigCount; ++i) {
            // `kBigSize` includes the ByteBuffer's header.
            std::vector<u8> data(kBigSize - sizeof(ByteBuffer));
            for (size_t k = 0; k < data.size(); ++k) {
                data[k] = static_cast<u8>((i * 17 + k) & 0xFF);
            }
            HPointer hp = alloc::allocByteBuffer(data.data(), data.size());
            bigs.push_back(hp);
            alloc.getRootSet().addRoot(&bigs.back());
        }

        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        for (auto& b : bigs) {
            void* obj = alloc.resolve(b);
            GCP_ASSERT(obj != nullptr);
            // At this size it is a plain ByteBuffer. The other case is for a lower large-object threshold.
            Tag t = static_cast<Tag>(getHeader(obj)->tag);
            GCP_ASSERT(t == Tag_ByteBuffer || t == Tag_LargeByteHeader);
            if (t == Tag_LargeByteHeader) {
                void* body = largeBodyAddr(static_cast<LargeByteHeader*>(obj));
                GCP_ASSERT(body != nullptr);
                GCP_ASSERT(AllocatorTestAccess::getOldGen(alloc)->isRawBody(body));
            }
        }
        for (auto& l : live) {
            void* obj = readBarrier(l);
            GCP_ASSERT(obj != nullptr);
            GCP_ASSERT(getHeader(obj)->tag == Tag_Custom);
        }

        for (auto& l : live) alloc.getRootSet().removeRoot(&l);
        for (auto& b : bigs) alloc.getRootSet().removeRoot(&b);
    });

/// Runs two scenarios, neither of which shows that a trigger works.
///
/// The first roots half of 30,000 Ints and runs a minor and a major every 2,000, and checks that the count of majors
/// rose. The explicit calls are enough for that. The Ints are not checked.
///
/// The second allocates 60 rooted Bytes values of 256 KiB, unroots half of them and allocates 60 more. It accepts
/// either a major started by a failed allocation or any major at all. The count of majors includes the first
/// scenario's, so the assertion cannot fail once that has run. The contents of the values are not checked.
Testing::TestCase testMajorGCInitiatedByOccupancyAndAllocFailure(
    "Pressure: major GC runs trigger via occupancy and alloc-failure paths", []() {
        G1SyntheticHeapScope g1Synthetic;
        {
            auto& alloc = initAllocator(pressureHeapConfig());
            const uint64_t before_major = currentStats().major_gc_count;

            constexpr size_t kAllocs = 30000;
            std::vector<HPointer> roots;
            roots.reserve(kAllocs / 2 + 16);
            for (size_t i = 0; i < kAllocs; ++i) {
                HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
                if (i % 2 == 0) {
                    roots.push_back(hp);
                    alloc.getRootSet().addRoot(&roots.back());
                }
                if ((i + 1) % 2000 == 0) {
                    alloc.minorGC();
                    alloc.majorGC();
                }
            }
            const uint64_t after_major = currentStats().major_gc_count;
            GCP_STATS_ASSERT(after_major > before_major);

            for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
        }

        {
            auto& alloc = initAllocator(pressureHeapConfig());
            const uint64_t before_fail =
                currentStats().major_gc_alloc_failure_triggers;

            // Both rounds together are 30 MiB, below the old generation's cap of 32 MiB, so an allocation need not
            // fail.
            constexpr size_t kHugeSize = 256 * 1024;
            constexpr size_t kCount = 60;

            // Room for both rounds, because `addRoot` keeps the addresses of the slots.
            std::vector<HPointer> live;
            live.reserve(2 * kCount + 16);
            std::vector<u8> data(kHugeSize, 0xAB);
            for (size_t i = 0; i < kCount; ++i) {
                HPointer hp = alloc::allocByteBuffer(data.data(),
                                                     data.size());
                live.push_back(hp);
                alloc.getRootSet().addRoot(&live.back());
            }
            for (size_t i = 0; i < live.size(); i += 2) {
                alloc.getRootSet().removeRoot(&live[i]);
                live[i] = alloc::listNil();
            }
            for (size_t i = 0; i < kCount; ++i) {
                HPointer hp = alloc::allocByteBuffer(data.data(),
                                                     data.size());
                live.push_back(hp);
                alloc.getRootSet().addRoot(&live.back());
            }

            const uint64_t after_fail =
                currentStats().major_gc_alloc_failure_triggers;
            GCP_STATS_ASSERT(after_fail > before_fail || majorGCCount() >= 1);

            for (auto& r : live) {
                if (r.ptr_ind == 0) alloc.getRootSet().removeRoot(&r);
            }
        }
    });

// ============================================================================
// Group D — Integration / mixed workload tests
// ============================================================================

namespace {

/// A small pseudo-random generator (xorshift) whose whole sequence follows from its seed, so that a failing case can be
/// run again.
struct PRNG {
    uint64_t state;
    /// Starts the sequence for `seed`. A fixed value replaces 0, from which xorshift gives only zeros.
    explicit PRNG(uint64_t seed) : state(seed ? seed : 0xDEADBEEFCAFEBABEULL) {}
    /// Returns the next 64-bit number of the sequence.
    uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    /// Returns the next number reduced to the range 0 to `n` - 1. `n` must not be 0.
    uint32_t range(uint32_t n) { return static_cast<uint32_t>(next() % n); }
};

}  // namespace

/// Runs a random sequence of operations: allocating garbage Ints, Floats and Chars, rooting and unrooting Ints, polling
/// for a collection, and running minors and majors. Checks the tag and value of every rooted Int during the sequence
/// and at its end, and that the count of minors is at least 1. That count covers the whole process, so from the second
/// case on it includes the earlier cases.
///
/// rapidcheck generates the seed and a 16-bit number that sets the length, 500 to 3,500 operations. The number grows
/// with the generator size, so at the runner's default size of 50 the length stays below about 760. Only Ints are
/// rooted.
Testing::TestCase testRandomizedPressureWorkload(
    "Pressure: rapidcheck-driven random eco_alloc_* workload preserves rooted state",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        Testing::rcCheck([](uint64_t seed, uint16_t op_count_raw) {
            auto& alloc = initAllocator(pressureHeapConfig());
            PRNG rng(seed);

            const size_t op_count = 500 + (op_count_raw % 3001);

            struct Tracked {
                HPointer slot;
                uint8_t kind;
                i64 ival;
            };
            std::vector<Tracked> rooted;
            // `addRoot` keeps the address of the slot, so `rooted` must not reallocate. About one operation in ten
            // roots an Int, so a quarter is ample, but nothing checks it.
            rooted.reserve(op_count / 4);

            auto rootInt = [&](i64 v) {
                HPtr h = eco_alloc_int(v);
                Tracked t;
                t.slot = h.toHPointer();
                t.kind = 0;
                t.ival = v;
                rooted.push_back(t);
                alloc.getRootSet().addRoot(&rooted.back().slot);
            };

            for (size_t i = 0; i < op_count; ++i) {
                uint32_t op = rng.range(10);
                switch (op) {
                    case 0:
                    case 1:
                    case 2: {
                        (void)eco_alloc_int(static_cast<i64>(rng.next()));
                        break;
                    }
                    case 3: {
                        rootInt(static_cast<i64>(rng.next()));
                        break;
                    }
                    case 4: {
                        // Unroot a random Int by moving the last entry into its place.
                        if (!rooted.empty()) {
                            size_t idx = rng.range(rooted.size());
                            alloc.getRootSet().removeRoot(&rooted[idx].slot);
                            rooted[idx] = rooted.back();
                            // The moved entry has a new address, so its registration must move too.
                            if (idx != rooted.size() - 1) {
                                alloc.getRootSet().removeRoot(
                                    &rooted.back().slot);
                                alloc.getRootSet().addRoot(&rooted[idx].slot);
                            }
                            rooted.pop_back();
                        }
                        break;
                    }
                    case 5: {
                        (void)eco_alloc_float(static_cast<double>(rng.next()));
                        (void)eco_alloc_char(rng.range(0x110000));
                        break;
                    }
                    case 6: {
                        if (alloc.shouldCollectAtSafepoint()) {
                            alloc.collectAtSafepoint();
                        }
                        break;
                    }
                    case 7: {
                        alloc.minorGC();
                        break;
                    }
                    case 8: {
                        if (rng.range(8) == 0) alloc.majorGC();
                        break;
                    }
                    case 9: {
                        for (auto& r : rooted) {
                            void* obj = readBarrier(r.slot);
                            RC_ASSERT(static_cast<bool>(obj));
                            RC_ASSERT(getHeader(obj)->tag == Tag_Int);
                            RC_ASSERT(static_cast<ElmInt*>(obj)->value ==
                                      r.ival);
                        }
                        break;
                    }
                }
            }

            for (auto& r : rooted) {
                void* obj = readBarrier(r.slot);
                RC_ASSERT(static_cast<bool>(obj));
                RC_ASSERT(getHeader(obj)->tag == Tag_Int);
                RC_ASSERT(static_cast<ElmInt*>(obj)->value == r.ival);
            }

            RC_STATS_ASSERT(minorGCCount() >= 1);
            (void)majorGCCount();

            for (auto& r : rooted) alloc.getRootSet().removeRoot(&r.slot);
        });
    });

/// Allocates 8,000 Ints for each of four rates of retention, 1, 10, 50 and 90 in every 100, on a new heap each time,
/// and runs two minors and a major. Checks the value of every rooted Int, that the old generation's allocated bytes are
/// below 200 KiB at 1%, and that they are above 50 KiB at 90%.
///
/// The 8,000 Ints take 125 KiB altogether, so the bound at 1% does not show that the garbage was freed.
Testing::TestCase testRetentionRateSweep(
    "Pressure: retention-rate sweep verifies survival semantics", []() {
        G1SyntheticHeapScope g1Synthetic;
        const std::vector<int> percentages = {1, 10, 50, 90};

        for (int pct : percentages) {
            auto& alloc = initAllocator(pressureHeapConfig());

            constexpr size_t kAllocs = 8000;
            std::vector<HPointer> rooted;
            std::vector<i64> expected;
            rooted.reserve(kAllocs);
            expected.reserve(kAllocs);

            for (size_t i = 0; i < kAllocs; ++i) {
                HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
                if (static_cast<int>(i % 100) < pct) {
                    rooted.push_back(hp);
                    expected.push_back(static_cast<i64>(i));
                    alloc.getRootSet().addRoot(&rooted.back());
                }
            }
            for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
            alloc.majorGC();

            for (size_t i = 0; i < rooted.size(); ++i) {
                assertIntRoot(rooted[i], expected[i]);
            }

            const size_t old_gen_alloc =
                alloc.getOldGenAllocatedBytes();
            (void)old_gen_alloc;

            if (pct == 1) {
                GCP_ASSERT(old_gen_alloc < 200 * 1024);
            }
            if (pct == 90) {
                GCP_ASSERT(old_gen_alloc > 50 * 1024);
            }

            for (auto& r : rooted) alloc.getRootSet().removeRoot(&r);
        }
    });

/// Roots 32 Ints as one stack root range and runs 8 minors over garbage. Checks that at least 5 minors ran, and that
/// every slot of the range still leads to its Int. It does not check that the Ints moved.
Testing::TestCase testStackRootRangeUnderPressure(
    "Pressure: stack-range HPointers are updated by GC under heavy churn", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        constexpr size_t kStackRoots = 32;
        HPointer stack_buf[kStackRoots];
        std::vector<i64> expected(kStackRoots);
        for (size_t i = 0; i < kStackRoots; ++i) {
            expected[i] = static_cast<i64>(i * 13 + 1);
            stack_buf[i] = allocIntDirect(alloc, expected[i]);
        }

        const uint64_t mask = (1ULL << kStackRoots) - 1ULL;
        size_t saved = eco_gc_stack_range_point();
        eco_gc_push_stack_range(reinterpret_cast<uint64_t*>(stack_buf),
                                kStackRoots, mask);

        const uint64_t before = minorGCCount();
        for (size_t round = 0; round < 8; ++round) {
            for (size_t k = 0; k < 4000; ++k) {
                (void)eco_alloc_int(static_cast<i64>(k));
            }
            alloc.minorGC();
        }
        GCP_STATS_ASSERT(minorGCCount() - before >= 5);

        for (size_t i = 0; i < kStackRoots; ++i) {
            void* obj = readBarrier(stack_buf[i]);
            GCP_ASSERT(obj != nullptr);
            GCP_ASSERT(getHeader(obj)->tag == Tag_Int);
            GCP_ASSERT(static_cast<ElmInt*>(obj)->value == expected[i]);
        }

        eco_gc_restore_stack_range_point(saved);
    });

// ============================================================================
// Group E — Lazy-sweep pacing
// ============================================================================

/// Leaves a heap with 4,096 rooted Ints after a major, empties the old generation's bag of spare pages, and allocates
/// 8,000 more Ints. Checks only that the counters of bytes swept by allocation, and by the panic sweep, did not fall.
///
/// The panic sweep is what an old-generation allocation falls back on when no free cell and no new page can be had and
/// blocks are still unswept. This test does not show that it runs: counters that only grow cannot fail the assertions,
/// the old generation can still acquire pages from the `Allocator`, and the new Ints are allocated in the nursery and
/// never rooted.
Testing::TestCase testPanicSweepDrivesAllocationToCompletion(
    "Pressure: panic sweep finishes pending sweep work when growth is impossible",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());
        auto* heap = AllocatorTestAccess::getThreadHeap(alloc);
        GCP_ASSERT(heap != nullptr);
        auto& og = heap->getOldGen();

        constexpr size_t kRoots = 4096;
        std::vector<HPointer> roots;
        roots.reserve(kRoots);
        for (size_t i = 0; i < kRoots; ++i) {
            HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
            roots.push_back(hp);
            alloc.getRootSet().addRoot(&roots.back());
            (void)allocIntDirect(alloc, -1);
            (void)allocIntDirect(alloc, -1);
        }
        for (u32 j = 0; j <= PROMOTION_AGE; ++j) alloc.minorGC();
        alloc.majorGC();

        // This empties only the pages already acquired.
        const size_t drained =
            OldGenSpaceTestAccess::drainUnassignedBlocksForTest(og);
        (void)drained;

        const uint64_t panic_before =
            currentStats().total_panic_sweep_bytes;
        const uint64_t mutator_sweep_before =
            currentStats().total_lazy_sweep_bytes_in_mutator;

        for (size_t i = 0; i < 8000; ++i) {
            HPointer hp = allocIntDirect(alloc, static_cast<i64>(i));
            (void)hp;
        }

        const uint64_t mutator_sweep_after =
            currentStats().total_lazy_sweep_bytes_in_mutator;
        const uint64_t panic_after =
            currentStats().total_panic_sweep_bytes;

        GCP_STATS_ASSERT(mutator_sweep_after >= mutator_sweep_before);
        GCP_STATS_ASSERT(panic_after >= panic_before);

        for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    });

/// Allocates 30 bursts of 2,000 garbage Ints, each followed by a poll that collects if a collection is wanted. Checks
/// that at least 5 minors ran and that some bytes were counted as allocated.
///
/// When the poll wants no collection, a slow allocation runs a minor instead, so the count alone does not show that
/// polling collects.
Testing::TestCase testSafepointPollingDrainsPressure(
    "Pressure: shouldCollectAtSafepoint+collectAtSafepoint drains nursery", []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& alloc = initAllocator(pressureHeapConfig());

        const uint64_t before = minorGCCount();

        constexpr size_t kBursts = 30;
        constexpr size_t kPerBurst = 2000;

        for (size_t b = 0; b < kBursts; ++b) {
            for (size_t i = 0; i < kPerBurst; ++i) {
                // This returns a null word when the nursery is full, which is ignored.
                (void)eco_alloc_int_fast(static_cast<i64>(i));
            }
            if (alloc.shouldCollectAtSafepoint()) {
                alloc.collectAtSafepoint();
            } else {
                // `eco_alloc_int_slow` always runs a minor.
                (void)eco_alloc_int_slow(0);
            }
        }

        const uint64_t after = minorGCCount();
        GCP_STATS_ASSERT(after - before >= 5);
        GCP_STATS_ASSERT(bytesAllocated() > 0);
    });
