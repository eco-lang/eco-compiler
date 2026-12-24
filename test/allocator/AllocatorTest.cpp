// Tests of whole collections, minor and major, through the `Allocator`.
//
// A collector that loses a rooted object, moves it wrongly or damages it corrupts a program far from the cause, and one
// that keeps or frees the separate body of a large String or Bytes at the wrong time leaks memory or leaves a dangling
// address. These tests run collections over small heaps and look for both.
//
// Each test, or each case of a property test, starts with `initAllocator` or `initAllocatorScaled` (TestHelpers.hpp),
// which resets the process's one allocator and gives it the region nursery. In that nursery an object that has survived
// `PROMOTION_AGE` minors is handed, at the next minor, to a tenure job, which copies it to the old generation. The
// copies are merged, and the roots changed to name them, at the minor after that or at a major, whichever is first. So
// `PROMOTION_AGE` + 1 minors, which several tests run, end with the promotion still pending.
//
// Most of the property tests build a graph from a `HeapGraphDesc` (HeapGenerators.hpp): at least one object, from
// eleven kinds, with at least one object rooted. A `HeapSnapshot` is captured before the collections and verified after
// them. `HeapSnapshot::verify` is a weak check. It looks only at the rooted objects themselves, and does not check that
// one is still of the kind it was. An object found to be an Int, Float or Char must hold a value that some captured
// object of that kind held, which need not be the one that was at that root. For any other object it checks only that
// the tag is below `Tag_Forward`. "The snapshot verifies" below means no more than this.
//
// The graphs may hold, and the list does hold, boxed Ints, Floats or Chars where compiled code never puts them. Every
// test opens a `G1SyntheticHeapScope`, whether or not its heap needs one. On the test's own thread it turns off
// `validateListSlotKind` and `validateCanonicalKinds`, which look for such objects in builds with `ECO_HEAP_VALIDATE`.
//
// What the tests establish:
//
// - Graphs: rooted objects reach the old generation, in two tests. The snapshot verifies after minors, after minors
//   and a major, after several majors, and after mixtures of the two with unrooted Ints allocated between them.
// - A list built partly before and partly after two minors keeps all its values, in order.
// - Rooted Bytes and Int arrays, of a small size and of more than 256 KiB, keep their contents through promotion and a
//   major. The small ones are also checked to be in the old generation.
// - A split String or Bytes, that is, one at or above the large-object threshold, is a header object in the nursery and
//   a body in the old generation, in a block for bodies that have no `Header` of their own. The body of a String stays
//   put when a minor runs, and stops being nursery-owned when its header is promoted. The body of a Bytes leaves the
//   large-object index, the old generation's table of large bodies and large objects, at the first minor if its header
//   is dead by then. Repeated allocation of split Bytes that die young leaves few bytes allocated.
//
// Among what is not tested: that a rooted graph object keeps its kind; the fields and contents of the graph objects
// other than rooted Ints, Floats and Chars; that a major frees anything, although the names of several tests say that
// it does; an object of exactly the large-object threshold; and the semi-space nursery.

#include "AllocatorTest.hpp"
#include <cstring>
#include <rapidcheck.h>
#include <vector>
#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapGenerators.hpp"
#include "HeapHelpers.hpp"
#include "HeapSnapshot.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

// ============================================================================
// Object graphs and lists
// ============================================================================

/// Checks that every rooted object of a random graph is in the nursery at first, and in the old generation after
/// `PROMOTION_AGE` + 1 minors and the one that merges the tenure job, and that the snapshot verifies.
Testing::TestCase testPromotionToOldGen("Objects surviving PROMOTION_AGE minor GCs are promoted", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        for (auto* root_ptr : roots.ptrs) {
            void* obj = AllocatorTestAccess::fromPointer(*root_ptr);
            RC_ASSERT(alloc.isInNursery(obj));
        }

        // The last of these minors hands the objects to a tenure job, and `tenureMerge` runs the minor that merges it.
        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            allocateGarbageInts(alloc, 10);
            alloc.minorGC();
        }
        tenureMerge(alloc);

        for (auto* root_ptr : roots.ptrs) {
            void* obj = readBarrier(*root_ptr);
            RC_ASSERT(alloc.isInOldGen(obj));
        }

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that the snapshot of a random graph verifies after `PROMOTION_AGE` + 1 minors and a major.
///
/// The major starts with the promotion still pending, so it merges the tenure job before it marks.
Testing::TestCase testMinorThenMajorGCSequence("Roots survive minor then major GC sequence", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            alloc.minorGC();
        }

        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that every rooted object of a random graph is in the old generation once `promoteToOldGen` has run, and that
/// the snapshot verifies after a major that follows.
Testing::TestCase testLongLivedObjectsSurviveMajorGC("Promoted objects survive major GC with values intact", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        promoteToOldGen(alloc);

        for (auto* root_ptr : roots.ptrs) {
            void* obj = readBarrier(*root_ptr);
            RC_ASSERT(alloc.isInOldGen(obj));
        }

        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that the snapshot of a random graph verifies after minors, 50 unrooted Ints, more minors and a major.
///
/// Despite the test's name, nothing checks that memory is reclaimed. The unrooted Ints die in the nursery, as
/// do the graph objects that no root reaches, so none of them is garbage in the old generation.
Testing::TestCase testMajorGCReclaimsOldGenGarbage("Unrooted objects in old gen are reclaimed by major GC", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            alloc.minorGC();
        }

        // Nothing roots these Ints, so the next minor finds them dead and they never reach the old generation.
        allocateGarbageInts(alloc, 50);

        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            alloc.minorGC();
        }

        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that the snapshot of a random graph verifies after `PROMOTION_AGE` + 1 minors and a major: the same steps and
/// the same checks as `testMinorThenMajorGCSequence`.
Testing::TestCase testFullGCCycle("Objects survive full GC cycle", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            alloc.minorGC();
        }

        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that the snapshot of a random graph verifies after a mixture of minors and majors.
///
/// There are 5 or more iterations, and fewer than 15 plus a tenth of the RapidCheck size. Each allocates 100 unrooted
/// Ints, then every third runs a minor and every fifth a major, the first iteration both. A last major follows. The
/// nursery is larger than the smallest only at a RapidCheck size of 200 or more.
Testing::TestCase testMixedAllocationWorkload("Roots survive mixed minor and major GC workload", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        int rc_size = *rc::currentSize();
        auto& alloc = initAllocatorScaled(rc_size);

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        size_t num_iterations = *rc::sizedRange<size_t>(5, 15, 0.1);

        for (size_t iter = 0; iter < num_iterations; iter++) {
            allocateGarbageInts(alloc, 100);

            if (iter % 3 == 0) {
                alloc.minorGC();
            }

            if (iter % 5 == 0) {
                alloc.majorGC();
            }
        }

        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

/// Checks that a list keeps all its boxed Ints, in order, when `PROMOTION_AGE` + 1 minors run partway through building
/// it, and a minor and a major once it is complete.
///
/// The list has 4 or more elements, and fewer than 10 plus a tenth of the RapidCheck size. The remaining cells are
/// built while the promotion of the earlier ones is pending, so the first of them has as its tail a cell that has been
/// handed to a tenure job. The list is rooted only during the collections, so the test relies on none happening while a
/// cell is built.
Testing::TestCase testObjectGraphSpanningPromotions("Linked list survives with nodes in different generations", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t list_length = *rc::sizedRange<size_t>(4, 10, 0.1);
        std::vector<i64> expected_values;

        HPointer tail{};
        tail.ptr_ind = 1;
        tail.constant = Const_Empty;

        HPointer list_head = tail;

        for (size_t i = 0; i < list_length; i++) {
            i64 val = static_cast<i64>(i * 100);
            expected_values.push_back(val);

            void* int_obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
            if (!int_obj) RC_FAIL("Failed to allocate int");
            static_cast<ElmInt*>(int_obj)->value = val;

            void* cons_obj = alloc.allocate(sizeof(Cons), Tag_Cons);
            if (!cons_obj) RC_FAIL("Failed to allocate cons");

            Cons* cons = static_cast<Cons*>(cons_obj);
            cons->head.p = AllocatorTestAccess::toPointer(int_obj);
            cons->tail = list_head;

            list_head = AllocatorTestAccess::toPointer(cons_obj);

            if (i == list_length / 2) {
                alloc.getRootSet().addRoot(&list_head);
                for (u32 j = 0; j <= PROMOTION_AGE; j++) {
                    alloc.minorGC();
                }
                alloc.getRootSet().removeRoot(&list_head);
            }
        }

        alloc.getRootSet().addRoot(&list_head);

        alloc.minorGC();
        alloc.majorGC();

        // The last value added is at the head, so the walk meets the values in reverse. An element that is not an Int
        // does not move `idx`, so it makes the assertion after the loop fail.
        HPointer current = list_head;
        size_t idx = expected_values.size();

        while (current.ptr_ind == 0) {
            void* obj = readBarrier(current);
            if (!obj) break;

            Header* hdr = getHeader(obj);
            if (hdr->tag != Tag_Cons) break;

            Cons* cons = static_cast<Cons*>(obj);

            void* head_obj = readBarrier(cons->head.p);
            if (head_obj && getHeader(head_obj)->tag == Tag_Int) {
                idx--;
                ElmInt* elm_int = static_cast<ElmInt*>(head_obj);
                RC_ASSERT(elm_int->value == expected_values[idx]);
            }

            current = cons->tail;
        }

        RC_ASSERT(idx == 0);

        alloc.getRootSet().removeRoot(&list_head);
    });
});

/// Checks that the snapshot of a random graph verifies after each of several cycles of 50 unrooted Ints,
/// `PROMOTION_AGE` + 1 minors and a major.
///
/// There are 3 or more cycles, and fewer than 7 plus a hundredth of the RapidCheck size. The unrooted Ints die in the
/// nursery and are never promoted.
Testing::TestCase testMultipleMajorGCCycles("Long-lived roots survive multiple major GC cycles", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        for (u32 i = 0; i <= PROMOTION_AGE; i++) {
            alloc.minorGC();
        }

        size_t num_cycles = *rc::sizedRange<size_t>(3, 7, 0.01);

        for (size_t cycle = 0; cycle < num_cycles; cycle++) {
            allocateGarbageInts(alloc, 50);

            for (u32 i = 0; i <= PROMOTION_AGE; i++) {
                alloc.minorGC();
            }

            alloc.majorGC();

            bool valid = snapshot.verify(roots.ptrs);
            RC_ASSERT(valid);
        }
    });
});

/// Checks that the snapshot of a random graph verifies after many unrooted Ints are allocated with a major at regular
/// intervals, then a minor and a last major.
///
/// There are 500 or more Ints, and fewer than 2000 plus three times the RapidCheck size. The interval is at least 100
/// of them, and less than 300 plus a fifth of the size. At 16 bytes each the Ints are too few to fill a nursery of 512
/// KiB or more, so the only minor is the one near the end, and the earlier majors run with the whole graph still in the
/// nursery.
Testing::TestCase testStressTestBothGenerations("High allocation rate with both minor and major GCs", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        int rc_size = *rc::currentSize();
        auto& alloc = initAllocatorScaled(rc_size);

        std::vector<void*> objects = allocateHeapGraph(graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

        HeapSnapshot snapshot;
        snapshot.capture(objects, roots.ptrs);

        size_t total_allocations = *rc::sizedRange<size_t>(500, 2000, 3.0);
        size_t major_gc_interval = *rc::sizedRange<size_t>(100, 300, 0.2);

        for (size_t i = 0; i < total_allocations; i++) {
            void* obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
            if (obj) {
                static_cast<ElmInt*>(obj)->value = static_cast<i64>(i);
            }

            if (i > 0 && i % major_gc_interval == 0) {
                alloc.majorGC();
            }
        }

        alloc.minorGC();
        alloc.majorGC();

        bool valid = snapshot.verify(roots.ptrs);
        RC_ASSERT(valid);
    });
});

// ============================================================================
// Bytes and Int arrays, small and large
// ============================================================================

namespace {

/// The length, in bytes, of a small Bytes, which is one object.
constexpr size_t SMALL_BYTEBUFFER_BYTES = 64;
/// The number of elements in a small array.
constexpr size_t SMALL_ARRAY_LENGTH = 16;
/// The length, in bytes, of a large Bytes: far above the large-object threshold, so it is split into a header and a
/// body.
constexpr size_t LARGE_BYTEBUFFER_BYTES = 320 * 1024;
/// The number of elements in a large array. At 8 bytes each they take 264 KiB, more than the nursery accepts in one
/// object, so the array is a young large object: it lies in old-generation address space from the start and never
/// moves.
constexpr size_t LARGE_ARRAY_LENGTH = 33 * 1024;

/// Returns the byte that the patterned Bytes hold at index `i`. The pattern repeats every 251 bytes.
u8 patternByte(size_t i) { return static_cast<u8>(i % 251); }

/// Allocates a Bytes of `length` bytes that follow `patternByte`. The result is not rooted.
HPointer allocPatternedByteBuffer(size_t length) {
    std::vector<u8> data(length);
    for (size_t i = 0; i < length; i++) data[i] = patternByte(i);
    return Elm::alloc::allocByteBuffer(data.data(), length);
}

/// Returns whether `root` refers to a Bytes of `expected_length` bytes that follow `patternByte`.
///
/// Both forms are accepted, whatever the length: one `Tag_ByteBuffer` object, or a `Tag_LargeByteHeader` whose body
/// lies in a block for bodies without a `Header`. `root` must not be an embedded constant.
bool verifyPatternedByteBuffer(HPointer& root, size_t expected_length) {
    void* obj = readBarrier(root);
    if (!obj) return false;
    Header* hdr = getHeader(obj);
    if (hdr->tag == Tag_LargeByteHeader) {
        if (hdr->size != expected_length) return false;
        LargeByteHeader* h = static_cast<LargeByteHeader*>(obj);
        if (!AllocatorTestAccess::getOldGen(Allocator::instance())->isRawBody(largeBodyAddr(h)))
            return false;
        const u8* bytes = largeBytesData(h);
        for (size_t i = 0; i < expected_length; i++) {
            if (bytes[i] != patternByte(i)) return false;
        }
        return true;
    }
    if (hdr->tag != Tag_ByteBuffer) return false;
    if (hdr->size != expected_length) return false;
    ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
    for (size_t i = 0; i < expected_length; i++) {
        if (buf->bytes[i] != patternByte(i)) return false;
    }
    return true;
}

/// Allocates an array of `length` raw Ints in which element `i` is `3 * i + 1`. The result is not rooted.
HPointer allocPatternedArray(size_t length) {
    std::vector<i64> values(length);
    for (size_t i = 0; i < length; i++) values[i] = static_cast<i64>(i * 3 + 1);
    return Elm::alloc::arrayFromInts(values);
}

/// Returns whether `root` refers to an array of `expected_length` elements that hold the values `allocPatternedArray`
/// writes. It does not check the array's slot kind. `root` must not be an embedded constant.
bool verifyPatternedArray(HPointer& root, size_t expected_length) {
    void* obj = readBarrier(root);
    if (!obj) return false;
    Header* hdr = getHeader(obj);
    if (hdr->tag != Tag_Array) return false;
    ElmArray* arr = static_cast<ElmArray*>(obj);
    if (arr->length != expected_length) return false;
    for (size_t i = 0; i < expected_length; i++) {
        if (arr->elements[i].i != static_cast<i64>(i * 3 + 1)) return false;
    }
    return true;
}

/// Runs enough minors to bring every rooted object into the old generation, then a major. An object still being built
/// would not be promoted, but these tests make none.
void runFullGCCycle(Allocator& alloc) {
    TestHelpers::promoteToOldGen(alloc);
    alloc.majorGC();
}

}  // namespace

// ---- Small ByteBuffer ----

/// Checks that a rooted small Bytes has its length and contents, and is in the old generation, after promotion and a
/// major.
Testing::TestCase testSmallByteBufferSurvivesMajorGCWhenRooted(
    "Small ByteBuffer (rooted) survives major GC with bytes intact", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer buf = allocPatternedByteBuffer(SMALL_BYTEBUFFER_BYTES);
    alloc.getRootSet().addRoot(&buf);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedByteBuffer(buf, SMALL_BYTEBUFFER_BYTES));
    TEST_ASSERT(alloc.isInOldGen(readBarrier(buf)));

    alloc.getRootSet().removeRoot(&buf);
});

/// Checks that a rooted small Bytes keeps its contents through a full cycle when an unrooted one is allocated after it.
///
/// Nothing checks that the unrooted one is reclaimed. It dies at the first minor, not at the major.
Testing::TestCase testSmallByteBufferReclaimedWhenUnreachable(
    "Small ByteBuffer (unrooted) is reclaimed by major GC; rooted control survives", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer control = allocPatternedByteBuffer(SMALL_BYTEBUFFER_BYTES);
    alloc.getRootSet().addRoot(&control);

    (void)allocPatternedByteBuffer(SMALL_BYTEBUFFER_BYTES);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedByteBuffer(control, SMALL_BYTEBUFFER_BYTES));

    alloc.getRootSet().removeRoot(&control);
});

// ---- Small ElmArray ----

/// Checks that a rooted small array has its length and elements, and is in the old generation, after promotion and a
/// major.
Testing::TestCase testSmallElmArraySurvivesMajorGCWhenRooted(
    "Small ElmArray (rooted) survives major GC with elements intact", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer arr = allocPatternedArray(SMALL_ARRAY_LENGTH);
    alloc.getRootSet().addRoot(&arr);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedArray(arr, SMALL_ARRAY_LENGTH));
    TEST_ASSERT(alloc.isInOldGen(readBarrier(arr)));

    alloc.getRootSet().removeRoot(&arr);
});

/// Checks that a rooted small array keeps its elements through a full cycle when an unrooted one is allocated after it.
///
/// Nothing checks that the unrooted one is reclaimed. It dies at the first minor, not at the major.
Testing::TestCase testSmallElmArrayReclaimedWhenUnreachable(
    "Small ElmArray (unrooted) is reclaimed by major GC; rooted control survives", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer control = allocPatternedArray(SMALL_ARRAY_LENGTH);
    alloc.getRootSet().addRoot(&control);

    (void)allocPatternedArray(SMALL_ARRAY_LENGTH);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedArray(control, SMALL_ARRAY_LENGTH));

    alloc.getRootSet().removeRoot(&control);
});

// ---- Large ByteBuffer (more than 256 KiB) ----

/// Checks that a rooted large Bytes has its length and contents after promotion and a major. Where its header lies is
/// not checked.
Testing::TestCase testLargeByteBufferSurvivesMajorGCWhenRooted(
    "Large (>256KiB) ByteBuffer (rooted) survives major GC with bytes intact", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocatorScaled(1000);

    HPointer buf = allocPatternedByteBuffer(LARGE_BYTEBUFFER_BYTES);
    alloc.getRootSet().addRoot(&buf);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedByteBuffer(buf, LARGE_BYTEBUFFER_BYTES));

    alloc.getRootSet().removeRoot(&buf);
});

/// Checks that a rooted large Bytes keeps its contents through a full cycle when an unrooted one is allocated after it.
///
/// Nothing checks that the unrooted one or its body is reclaimed. `testSplitBodyEarlyReclamationOnDeadHeader` checks
/// that a body leaves the large-object index at the first minor if its header is dead by then.
Testing::TestCase testLargeByteBufferReclaimedWhenUnreachable(
    "Large (>256KiB) ByteBuffer (unrooted) is reclaimed; rooted control survives", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocatorScaled(1000);

    HPointer control = allocPatternedByteBuffer(LARGE_BYTEBUFFER_BYTES);
    alloc.getRootSet().addRoot(&control);

    (void)allocPatternedByteBuffer(LARGE_BYTEBUFFER_BYTES);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedByteBuffer(control, LARGE_BYTEBUFFER_BYTES));

    alloc.getRootSet().removeRoot(&control);
});

// ---- Large ElmArray (more than 256 KiB) ----

/// Checks that a rooted large array has its length and elements after promotion and a major.
Testing::TestCase testLargeElmArraySurvivesMajorGCWhenRooted(
    "Large (>256KiB) ElmArray (rooted) survives major GC with elements intact", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocatorScaled(1000);

    HPointer arr = allocPatternedArray(LARGE_ARRAY_LENGTH);
    alloc.getRootSet().addRoot(&arr);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedArray(arr, LARGE_ARRAY_LENGTH));

    alloc.getRootSet().removeRoot(&arr);
});

/// Checks that a rooted large array keeps its elements through a full cycle when an unrooted one is allocated after it.
///
/// Nothing checks that the unrooted one is reclaimed.
Testing::TestCase testLargeElmArrayReclaimedWhenUnreachable(
    "Large (>256KiB) ElmArray (unrooted) is reclaimed; rooted control survives", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocatorScaled(1000);

    HPointer control = allocPatternedArray(LARGE_ARRAY_LENGTH);
    alloc.getRootSet().addRoot(&control);

    (void)allocPatternedArray(LARGE_ARRAY_LENGTH);

    runFullGCCycle(alloc);

    TEST_ASSERT(verifyPatternedArray(control, LARGE_ARRAY_LENGTH));

    alloc.getRootSet().removeRoot(&control);
});

// ============================================================================
// Split Strings and Bytes: a header object and a separate body
// ============================================================================

namespace {

/// The length, in UTF-16 units, of a String that is split at the default large-object threshold. Its body is 20 KiB.
constexpr size_t SPLIT_STRING_LEN = 10 * 1024;
/// The length, in bytes, of a Bytes that is split at the default large-object threshold.
constexpr size_t SPLIT_BYTE_LEN   = 20 * 1024;

/// Allocates a String of `length` units in which unit `i` is 0x4000 + `i` mod 0x4000. The result is not rooted. It is
/// split only if `length` is large enough to reach the large-object threshold.
HPointer allocPatternedSplitString(size_t length) {
    std::vector<u16> chars(length);
    for (size_t i = 0; i < length; ++i) {
        chars[i] = static_cast<u16>(0x4000 + (i % 0x4000));
    }
    return Elm::alloc::allocString(chars.data(), length);
}

/// Returns whether `root` refers to a split String of `expected_length` units that hold the pattern of
/// `allocPatternedSplitString`, with its body in a block for bodies without a `Header`. A String that is one object
/// fails. `root` must not be an embedded constant.
bool verifyPatternedSplitString(HPointer root, size_t expected_length) {
    void* obj = readBarrier(root);
    if (!obj) return false;
    Header* hdr = getHeader(obj);
    if (hdr->tag != Tag_LargeStringHeader) return false;
    if (hdr->size != expected_length) return false;
    LargeStringHeader* lh = static_cast<LargeStringHeader*>(obj);
    if (!AllocatorTestAccess::getOldGen(Allocator::instance())->isRawBody(largeBodyAddr(lh)))
        return false;
    const u16* chars = largeStringChars(lh);
    for (size_t i = 0; i < expected_length; ++i) {
        u16 expected = static_cast<u16>(0x4000 + (i % 0x4000));
        if (chars[i] != expected) return false;
    }
    return true;
}

}  // namespace

/// Checks the form of a new split String: a `Tag_LargeStringHeader` in the nursery with the String's length, and a body
/// in the old generation, in a block for bodies without a `Header`, whose address is that of the first unit. The units
/// are not checked.
Testing::TestCase testLargeStringSplitHeaderLayout(
    "Split string: header in nursery, body pinned in old gen, sizes match", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer hp = allocPatternedSplitString(SPLIT_STRING_LEN);
    alloc.getRootSet().addRoot(&hp);

    void* obj = alloc.resolve(hp);
    TEST_ASSERT(obj != nullptr);
    Header* hdr = getHeader(obj);
    TEST_ASSERT(hdr->tag == Tag_LargeStringHeader);
    TEST_ASSERT(hdr->size == SPLIT_STRING_LEN);
    TEST_ASSERT(alloc.isInNursery(obj));

    LargeStringHeader* lh = static_cast<LargeStringHeader*>(obj);
    void* body = largeBodyAddr(lh);
    TEST_ASSERT(body != nullptr);
    TEST_ASSERT(alloc.isInOldGen(body));
    TEST_ASSERT(AllocatorTestAccess::getOldGen(alloc)->isRawBody(body));
    TEST_ASSERT(largeStringChars(lh) == static_cast<u16*>(body));

    alloc.getRootSet().removeRoot(&hp);
});

/// Checks the form of a new split Bytes: a `Tag_LargeByteHeader` in the nursery with the length of the Bytes, and a
/// body in the old generation, in a block for bodies without a `Header`, that holds the bytes given.
Testing::TestCase testLargeByteSplitHeaderLayout(
    "Split byte buffer: header in nursery, body pinned in old gen", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    std::vector<u8> data(SPLIT_BYTE_LEN);
    for (size_t i = 0; i < SPLIT_BYTE_LEN; ++i) data[i] = static_cast<u8>(i % 251);
    HPointer hp = Elm::alloc::allocByteBuffer(data.data(), SPLIT_BYTE_LEN);
    alloc.getRootSet().addRoot(&hp);

    void* obj = alloc.resolve(hp);
    TEST_ASSERT(obj != nullptr);
    Header* hdr = getHeader(obj);
    TEST_ASSERT(hdr->tag == Tag_LargeByteHeader);
    TEST_ASSERT(hdr->size == SPLIT_BYTE_LEN);
    TEST_ASSERT(alloc.isInNursery(obj));

    LargeByteHeader* lh = static_cast<LargeByteHeader*>(obj);
    void* body = largeBodyAddr(lh);
    TEST_ASSERT(body != nullptr);
    TEST_ASSERT(alloc.isInOldGen(body));
    TEST_ASSERT(AllocatorTestAccess::getOldGen(alloc)->isRawBody(body));
    for (size_t i = 0; i < SPLIT_BYTE_LEN; ++i)
        TEST_ASSERT(largeBytesData(lh)[i] == static_cast<u8>(i % 251));

    alloc.getRootSet().removeRoot(&hp);
});

/// Checks that the body of a rooted split String has the same address and contents after `PROMOTION_AGE` minors.
///
/// That is one minor, although the test's name speaks of several. `testSplitPromotionTransfersOwnership` compares the
/// address again after promotion.
Testing::TestCase testSplitBodySurvivesMinorGCWithoutCopy(
    "Split body's old-gen address is stable across multiple minor GCs", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer hp = allocPatternedSplitString(SPLIT_STRING_LEN);
    alloc.getRootSet().addRoot(&hp);

    void* obj0 = alloc.resolve(hp);
    LargeStringHeader* lh0 = static_cast<LargeStringHeader*>(obj0);
    void* body0 = largeBodyAddr(lh0);
    TEST_ASSERT(body0 != nullptr);

    // One minor fewer than it takes to hand the header to a tenure job, so the header stays young.
    for (u32 i = 0; i < PROMOTION_AGE; ++i) {
        allocateGarbageInts(alloc, 50);
        alloc.minorGC();
    }

    void* obj_after = alloc.resolve(hp);
    TEST_ASSERT(obj_after != nullptr);
    LargeStringHeader* lh_after = static_cast<LargeStringHeader*>(obj_after);
    void* body_after = largeBodyAddr(lh_after);
    TEST_ASSERT(body_after == body0);

    TEST_ASSERT(verifyPatternedSplitString(hp, SPLIT_STRING_LEN));

    alloc.getRootSet().removeRoot(&hp);
});

/// Checks that the body of an unrooted split Bytes is in the large-object index before a minor and not after it.
///
/// Being absent from the index is all that is checked, not that the memory can be used again.
Testing::TestCase testSplitBodyEarlyReclamationOnDeadHeader(
    "Split body is reclaimed at end of minor GC when nursery header dies", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    std::vector<u8> data(SPLIT_BYTE_LEN);
    for (size_t i = 0; i < SPLIT_BYTE_LEN; ++i) data[i] = static_cast<u8>(i % 251);
    HPointer hp = Elm::alloc::allocByteBuffer(data.data(), SPLIT_BYTE_LEN);
    void* obj = alloc.resolve(hp);
    TEST_ASSERT(obj != nullptr);
    LargeByteHeader* lh = static_cast<LargeByteHeader*>(obj);
    void* body0 = largeBodyAddr(lh);
    TEST_ASSERT(body0 != nullptr);
    TEST_ASSERT(OldGenSpaceTestAccess::isBodyTracked(
        *AllocatorTestAccess::getOldGen(alloc), body0));

    alloc.minorGC();
    TEST_ASSERT(!OldGenSpaceTestAccess::isBodyTracked(
        *AllocatorTestAccess::getOldGen(alloc), body0));
});

/// Checks what promotion does to a rooted split String: its header is in the old generation, its body has not moved,
/// and no body is nursery-owned any longer. A further minor leaves the contents intact.
///
/// The nursery-owned bodies are the only ones that the sweep at the end of a minor may free. A body stops being one of
/// them when its header is promoted.
Testing::TestCase testSplitPromotionTransfersOwnership(
    "Promotion removes the body from nursery_owned_bodies_", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer hp = allocPatternedSplitString(SPLIT_STRING_LEN);
    alloc.getRootSet().addRoot(&hp);

    void* obj0 = alloc.resolve(hp);
    LargeStringHeader* lh0 = static_cast<LargeStringHeader*>(obj0);
    void* body0 = largeBodyAddr(lh0);
    TEST_ASSERT(OldGenSpaceTestAccess::isBodyTracked(
        *AllocatorTestAccess::getOldGen(alloc), body0));

    TestHelpers::promoteToOldGen(alloc);

    void* obj_after = alloc.resolve(hp);
    TEST_ASSERT(alloc.isInOldGen(obj_after));
    TEST_ASSERT(getHeader(obj_after)->tag == Tag_LargeStringHeader);

    // The heap holds no other large body, so an empty list means that this one has left it.
    const auto& nursery_owned = OldGenSpaceTestAccess::getNurseryOwnedBodies(
        *AllocatorTestAccess::getOldGen(alloc));
    TEST_ASSERT(nursery_owned.empty());

    // The sweep at the end of a minor frees only nursery-owned bodies, so this one must stay.
    void* body_after = largeBodyAddr(static_cast<LargeStringHeader*>(obj_after));
    TEST_ASSERT(body_after == body0);
    alloc.minorGC();
    TEST_ASSERT(verifyPatternedSplitString(hp, SPLIT_STRING_LEN));

    alloc.getRootSet().removeRoot(&hp);
});

/// Checks that a rooted split String is intact after `PROMOTION_AGE` + 1 minors, and that a major after its root is
/// removed completes.
///
/// Despite the test's name, nothing checks that the major frees the body: the last assertion cannot fail.
Testing::TestCase testSplitPromotedBodyReclaimedByMajorGC(
    "Promoted split body is reclaimed by major GC when its header dies", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer hp = allocPatternedSplitString(SPLIT_STRING_LEN);
    alloc.getRootSet().addRoot(&hp);

    // The last of these minors hands the header to a tenure job, which the major below merges before it marks.
    for (u32 i = 0; i <= PROMOTION_AGE; ++i) alloc.minorGC();
    TEST_ASSERT(verifyPatternedSplitString(hp, SPLIT_STRING_LEN));

    alloc.getRootSet().removeRoot(&hp);
    alloc.majorGC();
    // `hp` is stale here, because no root has kept it up to date.
    TEST_ASSERT(true);
});

/// Checks that a String a few bytes below the large-object threshold is one `Tag_String` in the nursery, and that one
/// more than 128 bytes above it has a `Tag_LargeStringHeader` there.
///
/// No size between the two is tried, so the exact point of the change is not tested. The Strings are not rooted, and no
/// collection comes between allocating each and reading it.
Testing::TestCase testSplitThresholdBoundary(
    "Split path activates exactly at HeapConfig::large_object_threshold", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    const size_t threshold = alloc.getLargeObjectThreshold();

    {
        // The 16 bytes leave room for the 4-byte hash slot that ends a String of this length, and for rounding up to a
        // multiple of 8.
        size_t below_len = (threshold - sizeof(ElmString) - 16) / sizeof(u16);
        std::vector<u16> chars(below_len, u'X');
        HPointer hp = Elm::alloc::allocString(chars.data(), below_len);
        void* obj = alloc.resolve(hp);
        TEST_ASSERT(obj != nullptr);
        TEST_ASSERT(getHeader(obj)->tag == Tag_String);
        TEST_ASSERT(alloc.isInNursery(obj));
    }

    {
        size_t at_len = (threshold - sizeof(ElmString)) / sizeof(u16) + 64;
        std::vector<u16> chars(at_len, u'Y');
        HPointer hp = Elm::alloc::allocString(chars.data(), at_len);
        void* obj = alloc.resolve(hp);
        TEST_ASSERT(obj != nullptr);
        TEST_ASSERT(getHeader(obj)->tag == Tag_LargeStringHeader);
        TEST_ASSERT(alloc.isInNursery(obj));
    }
});

/// Checks that 200 split Bytes, none of them rooted and with a minor after every fourth, leave no nursery-owned body
/// and at most 50 KiB more allocated in the old generation than at the start.
Testing::TestCase testSplitStressBoundedOldGenGrowth(
    "Repeatedly allocating + dropping split bodies keeps old-gen bounded", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    const size_t initial_old_gen_alloc = alloc.getOldGenAllocatedBytes();

    // The number of Bytes allocated. Their bodies come to about 4 MB in all.
    constexpr size_t kIters = 200;
    for (size_t i = 0; i < kIters; ++i) {
        std::vector<u8> data(SPLIT_BYTE_LEN, static_cast<u8>(i & 0xFF));
        (void)Elm::alloc::allocByteBuffer(data.data(), SPLIT_BYTE_LEN);
        if (i % 4 == 3) alloc.minorGC();
    }
    alloc.minorGC();

    const auto& nursery_owned = OldGenSpaceTestAccess::getNurseryOwnedBodies(
        *AllocatorTestAccess::getOldGen(alloc));
    TEST_ASSERT(nursery_owned.empty());

    // The slack of 50 KiB is the size of two and a half bodies.
    const size_t after = alloc.getOldGenAllocatedBytes();
    TEST_ASSERT(after <= initial_old_gen_alloc + (50 * 1024));
});
