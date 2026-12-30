#include "NurserySpaceTest.hpp"
#include <rapidcheck.h>
#include <cmath>
#include "HeapGenerators.hpp"
#include "HeapSnapshot.hpp"
#include "TestHelpers.hpp"
#include "HeapHelpers.hpp"
#include "ThreadLocalHeap.hpp"

// A minor collection of the semi-space nursery moves the live objects in it, so a fault there would lose or corrupt
// values of a running program. These tests check that collection, in which survivors are copied from one half to the
// other and promoted to the old generation at the promotion age. The default nursery is the region nursery, which
// these tests do not cover.
//
// Every heap here comes from `initLegacyAllocator`, which selects the semi-space nursery. Most tests build either a
// random heap graph (`HeapGraphDesc`), whose roots a `HeapSnapshot` checks, or cons lists of raw Ints, built and
// checked by the helpers below. Of the other two, one uses rooted boxed Ints, and the census test uses `Custom`
// objects. In most tests unrooted boxed Ints are allocated as garbage before a collection. Where a test generates a
// number of lists, cells or collections, it uses `rc::sizedRange`, whose upper bound is exclusive and grows with the
// RapidCheck size. When `ECO_TEST_MINOR_THREADS` is a number above 0, the heaps are configured for that many copying
// threads.
//
// `HeapConfig::use_hybrid_dfs` chooses how a list is copied. When it is on, the cells that follow a scanned cell are
// copied one after another, and what their heads refer to is copied after them. When it is off, a cell is treated like
// any other object: scanning it copies its head and the one cell its tail refers to.
//
// What the tests establish:
// - After one minor collection, after several, and after garbage of twice a semi-space, the roots of a random graph
//   pass `HeapSnapshot::verify`. That checks only that a root's tag is below `Tag_Forward` and, if it is a boxed Int,
//   Float or Char, that its value is one the snapshot holds for that tag.
// - One list and several lists keep their Ints, in order, through one collection, with `use_hybrid_dfs` on and off.
// - One list keeps them through several collections, with `use_hybrid_dfs` on and off.
// - After a collection with `use_hybrid_dfs` on, the cells of a list lie close together.
// - Promoted boxed Ints keep their tag and value when the value looks like the header of a free cell.
// - In `ECO_HEAP_VALIDATE` builds, the survivor-write census counts a write into an object that has survived a minor
//   collection, and leaves out builders.
//
// Among what is not tested: in the random graphs, the contents of roots other than boxed Ints, Floats and Chars, and
// of any object below a root; whether a collection ran in the garbage test; and whether `use_hybrid_dfs` makes a list
// any closer than it would be without it.

using namespace Elm;

// ============================================================================
// Lists of raw Ints
// ============================================================================

/// A cons list of raw Ints, and the Ints it should hold.
///
/// `head` is not a root until a test registers its address. The struct must then stay where it is until the root is
/// removed.
struct UnboxedList {
    HPointer head;
    std::vector<i64> values;  ///< In list order, first cell first.
};

/// Builds a list of `length` cells in the nursery, holding the raw Ints from `length - 1` down to 0.
///
/// The unfinished list is not rooted, so the nursery must have room for all of it without a collection. Fails the
/// property if an allocation returns null.
UnboxedList buildUnboxedList(Allocator& alloc, size_t length) {
    UnboxedList result;
    result.head = createNil();
    result.values.reserve(length);

    for (size_t i = 0; i < length; i++) {
        i64 val = static_cast<i64>(i);
        result.values.push_back(val);

        void* cons_obj = alloc.allocate(sizeof(Cons), Tag_Cons);
        if (!cons_obj) RC_FAIL("Failed to allocate cons");

        Cons* cons = static_cast<Cons*>(cons_obj);
        cons->header.unboxed = 1;  // slot kind 1: a raw Int
        cons->head.i = val;
        cons->tail = result.head;

        result.head = AllocatorTestAccess::toPointer(cons_obj);
    }

    // The list was built from its last cell to its first.
    std::reverse(result.values.begin(), result.values.end());

    return result;
}

/// Checks, with `RC_ASSERT`, that the list at `head` holds exactly the raw Ints `expected`, in order.
///
/// The walk ends at the first word that is not a `Cons`, whatever it is, so the list's end is not checked to be the
/// empty list. The heads are read as raw Ints without a look at their slot kind.
void verifyUnboxedList(HPointer head, const std::vector<i64>& expected) {
    HPointer current = head;
    size_t idx = 0;

    while (current.ptr_ind == 0) {
        void* obj = readBarrier(current);
        if (!obj) break;

        Header* hdr = getHeader(obj);
        if (hdr->tag != Tag_Cons) break;

        Cons* cons = static_cast<Cons*>(obj);

        RC_ASSERT(idx < expected.size());
        RC_ASSERT(cons->head.i == expected[idx]);
        idx++;

        current = cons->tail;
    }

    RC_ASSERT(idx == expected.size());
}

/// Returns the mean distance in bytes, rounded down, between the addresses of consecutive cells of the list at `head`,
/// or 0 for a list of fewer than two cells. The walk ends at the first word that is not a `Cons`.
size_t measureListLocality(HPointer head) {
    std::vector<uintptr_t> addresses;
    HPointer current = head;

    while (current.ptr_ind == 0) {
        void* obj = readBarrier(current);
        if (!obj) break;

        Header* hdr = getHeader(obj);
        if (hdr->tag != Tag_Cons) break;

        addresses.push_back(reinterpret_cast<uintptr_t>(obj));
        Cons* cons = static_cast<Cons*>(obj);
        current = cons->tail;
    }

    if (addresses.size() < 2) return 0;

    size_t total_gap = 0;
    for (size_t i = 1; i < addresses.size(); i++) {
        // The addresses may run in either direction along the list.
        long diff = static_cast<long>(addresses[i]) - static_cast<long>(addresses[i-1]);
        total_gap += static_cast<size_t>(std::abs(diff));
    }

    return total_gap / (addresses.size() - 1);
}

// ============================================================================
// Random heap graphs
// ============================================================================

/// Checks that the roots of a random graph pass `HeapSnapshot::verify` after one minor collection. The objects below
/// the roots are not checked, although the name speaks of all reachable objects.
Testing::TestCase testMinorGCPreservesRoots("Minor GC preserves all reachable objects from roots", []() { G1SyntheticHeapScope g1Synthetic;
        Testing::rcCheck([](const HeapGraphDesc &graph) {
            auto &alloc = initLegacyAllocator();

            std::vector<void *> allocated_objects = allocateHeapGraph(graph.nodes);
            RC_ASSERT(!allocated_objects.empty());

            GraphRoots roots = setupRootsFromGraph(alloc, graph, allocated_objects);
            RC_ASSERT(!roots.empty());

            HeapSnapshot snapshot;
            snapshot.capture(allocated_objects, roots.ptrs);

            alloc.minorGC();

            bool valid = snapshot.verify(roots.ptrs);
            RC_ASSERT(valid);
        });
});

/// Checks that the roots of a random graph pass `HeapSnapshot::verify` after each of several minor collections, with 50
/// garbage Ints allocated before each. The number of collections is 2 to 4 at size 0. At the default promotion age the
/// second one promotes what survived the first.
Testing::TestCase testMultipleMinorGCCycles("Multiple minor GC cycles preserve roots correctly", []() { G1SyntheticHeapScope g1Synthetic;
        Testing::rcCheck([](const HeapGraphDesc &graph) {
            int num_cycles = *rc::sizedRange<int>(2, 5, 0.01);

            auto &alloc = initLegacyAllocator();

            std::vector<void *> allocated_objects = allocateHeapGraph(graph.nodes);
            RC_ASSERT(!allocated_objects.empty());

            GraphRoots roots = setupRootsFromGraph(alloc, graph, allocated_objects);
            RC_ASSERT(!roots.empty());

            HeapSnapshot snapshot;
            snapshot.capture(allocated_objects, roots.ptrs);

            for (int i = 0; i < num_cycles; i++) {
                allocateGarbageInts(alloc, 50);

                alloc.minorGC();

                bool valid = snapshot.verify(roots.ptrs);
                RC_ASSERT(valid);
            }
        });
});

/// Checks that garbage Ints of twice the size of a semi-space can be allocated, and that the roots of a random graph
/// pass `HeapSnapshot::verify` afterwards.
///
/// That much garbage does not fit in the nursery unless a minor collection runs, since only a collection makes the
/// nursery grow. The test does not itself check that one ran or that space was reused.
Testing::TestCase testContinuousGarbageAllocation("Continuous garbage allocation triggers automatic GC and recycles space", []() { G1SyntheticHeapScope g1Synthetic;
        Testing::rcCheck([](const HeapGraphDesc &graph) {
            // The config is scaled to the RapidCheck size, but the nursery is the same for every size below 200.
            int rc_size = *rc::currentSize();
            auto& alloc = initLegacyAllocator(scaledHeapConfig(rc_size));
            auto *nursery = AllocatorTestAccess::getNursery(alloc);

            if (nursery == nullptr) {
                RC_DISCARD("Nursery not available");
            }

            HeapConfig config = scaledHeapConfig(rc_size);
            // One semi-space: the other half of the nursery is empty between collections.
            size_t nursery_capacity = config.nurserySize() / 2;
            size_t target_allocation = nursery_capacity * 2;

            std::vector<void*> objects = allocateHeapGraph(graph.nodes);
            RC_ASSERT(!objects.empty());

            GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
            RC_ASSERT(!roots.empty());

            HeapSnapshot snapshot;
            snapshot.capture(objects, roots.ptrs);

            size_t total_allocated = 0;
            size_t allocation_count = 0;

            while (total_allocated < target_allocation) {
                size_t obj_size = sizeof(ElmInt);

                void *garbage = alloc.allocate(obj_size, Tag_Int);
                if (garbage == nullptr) {
                    RC_FAIL("Allocation failed - automatic GC should prevent this");
                }

                ElmInt *elm_int = static_cast<ElmInt *>(garbage);
                elm_int->value = allocation_count;

                total_allocated += obj_size;
                allocation_count++;
            }

            bool valid = snapshot.verify(roots.ptrs);
            RC_ASSERT(valid);
        });
});

// ============================================================================
// Copying lists, with `use_hybrid_dfs` on and off
// ============================================================================

/// Checks that a list keeps its Ints, in order, through one minor collection with `use_hybrid_dfs` on. The list has 10
/// to 49 cells at size 0.
Testing::TestCase testListSurvivesGCWithHybridDFS("List survives minor GC with hybrid DFS enabled", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t list_length = *rc::sizedRange<size_t>(10, 50, 0.45);

        HeapConfig config;
        config.use_hybrid_dfs = true;
        auto& alloc = initLegacyAllocator(config);

        UnboxedList list = buildUnboxedList(alloc, list_length);

        alloc.getRootSet().addRoot(&list.head);

        allocateGarbageInts(alloc, 50);

        alloc.minorGC();

        verifyUnboxedList(list.head, list.values);

        alloc.getRootSet().removeRoot(&list.head);
    });
});

/// Checks what `testListSurvivesGCWithHybridDFS` does, with `use_hybrid_dfs` off.
Testing::TestCase testListSurvivesGCWithBFS("List survives minor GC with BFS only (hybrid DFS disabled)", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t list_length = *rc::sizedRange<size_t>(10, 50, 0.45);

        HeapConfig config;
        config.use_hybrid_dfs = false;
        auto& alloc = initLegacyAllocator(config);

        UnboxedList list = buildUnboxedList(alloc, list_length);

        alloc.getRootSet().addRoot(&list.head);

        allocateGarbageInts(alloc, 50);

        alloc.minorGC();

        verifyUnboxedList(list.head, list.values);

        alloc.getRootSet().removeRoot(&list.head);
    });
});

/// Checks that several lists of one length, each with its own root, keep their Ints, in order, through one minor
/// collection with `use_hybrid_dfs` on. At size 0 there are 2 to 4 lists of 5 to 19 cells.
Testing::TestCase testMultipleListsSurviveGCWithHybridDFS("Multiple lists survive minor GC with hybrid DFS", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t num_lists = *rc::sizedRange<size_t>(2, 5, 0.015);
        size_t list_length = *rc::sizedRange<size_t>(5, 20, 0.05);

        HeapConfig config;
        config.use_hybrid_dfs = true;
        auto& alloc = initLegacyAllocator(config);

        // The roots are addresses of elements, so they are registered only once the vector is complete.
        std::vector<UnboxedList> lists;
        lists.reserve(num_lists);

        for (size_t i = 0; i < num_lists; i++) {
            lists.push_back(buildUnboxedList(alloc, list_length));
        }

        for (auto& list : lists) {
            alloc.getRootSet().addRoot(&list.head);
        }

        allocateGarbageInts(alloc, 100);

        alloc.minorGC();

        for (size_t i = 0; i < lists.size(); i++) {
            verifyUnboxedList(lists[i].head, lists[i].values);
        }

        for (auto& list : lists) {
            alloc.getRootSet().removeRoot(&list.head);
        }
    });
});

/// Checks what `testMultipleListsSurviveGCWithHybridDFS` does, with `use_hybrid_dfs` off.
Testing::TestCase testMultipleListsSurviveGCWithBFS("Multiple lists survive minor GC with BFS only", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t num_lists = *rc::sizedRange<size_t>(2, 5, 0.015);
        size_t list_length = *rc::sizedRange<size_t>(5, 20, 0.05);

        HeapConfig config;
        config.use_hybrid_dfs = false;
        auto& alloc = initLegacyAllocator(config);

        // The roots are addresses of elements, so they are registered only once the vector is complete.
        std::vector<UnboxedList> lists;
        lists.reserve(num_lists);

        for (size_t i = 0; i < num_lists; i++) {
            lists.push_back(buildUnboxedList(alloc, list_length));
        }

        for (auto& list : lists) {
            alloc.getRootSet().addRoot(&list.head);
        }

        allocateGarbageInts(alloc, 100);

        alloc.minorGC();

        for (size_t i = 0; i < lists.size(); i++) {
            verifyUnboxedList(lists[i].head, lists[i].values);
        }

        for (auto& list : lists) {
            alloc.getRootSet().removeRoot(&list.head);
        }
    });
});

/// Checks that after one minor collection with `use_hybrid_dfs` on, consecutive cells of a 100-cell list are on average
/// at most two cells apart, and that lists copied with it on and off keep their Ints.
///
/// The distance with it off is only logged, so no improvement is checked, whatever the name says. The cells are
/// allocated one after another and their heads hold no references, so the list is compact before the collection too.
Testing::TestCase testListLocalityImprovedByHybridDFS("Hybrid DFS improves list locality after GC", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        const size_t LIST_LENGTH = 100;

        HeapConfig config_dfs;
        config_dfs.use_hybrid_dfs = true;
        auto& alloc_dfs = initLegacyAllocator(config_dfs);

        UnboxedList list_dfs = buildUnboxedList(alloc_dfs, LIST_LENGTH);
        alloc_dfs.getRootSet().addRoot(&list_dfs.head);

        allocateGarbageInts(alloc_dfs, 50);

        alloc_dfs.minorGC();

        size_t gap_dfs = measureListLocality(list_dfs.head);
        verifyUnboxedList(list_dfs.head, list_dfs.values);
        alloc_dfs.getRootSet().removeRoot(&list_dfs.head);

        HeapConfig config_bfs;
        config_bfs.use_hybrid_dfs = false;
        auto& alloc_bfs = initLegacyAllocator(config_bfs);

        UnboxedList list_bfs = buildUnboxedList(alloc_bfs, LIST_LENGTH);
        alloc_bfs.getRootSet().addRoot(&list_bfs.head);

        allocateGarbageInts(alloc_bfs, 50);

        alloc_bfs.minorGC();

        size_t gap_bfs = measureListLocality(list_bfs.head);
        verifyUnboxedList(list_bfs.head, list_bfs.values);
        alloc_bfs.getRootSet().removeRoot(&list_bfs.head);

        RC_LOG() << "List locality - DFS gap: " << gap_dfs << " bytes, BFS gap: " << gap_bfs << " bytes";

        // Cells copied next to each other are one cell size apart. The bound allows twice that.
        size_t cons_size = (sizeof(Cons) + 7) & ~7;
        RC_ASSERT(gap_dfs <= cons_size * 2);
    });
});

/// Checks that a list keeps its Ints, in order, through each of several minor collections with `use_hybrid_dfs` on. At
/// size 0 the list has 20 to 49 cells and there are 2 to 4 collections. At the default promotion age the second one
/// promotes the list, and later ones find it in the old generation.
Testing::TestCase testListSurvivesMultipleGCCyclesWithHybridDFS("List survives multiple GC cycles with hybrid DFS", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t list_length = *rc::sizedRange<size_t>(20, 50, 0.1);
        int num_cycles = *rc::sizedRange<int>(2, 5, 0.01);

        HeapConfig config;
        config.use_hybrid_dfs = true;
        auto& alloc = initLegacyAllocator(config);

        UnboxedList list = buildUnboxedList(alloc, list_length);
        alloc.getRootSet().addRoot(&list.head);

        for (int i = 0; i < num_cycles; i++) {
            allocateGarbageInts(alloc, 30);

            alloc.minorGC();

            verifyUnboxedList(list.head, list.values);
        }

        alloc.getRootSet().removeRoot(&list.head);
    });
});

/// Checks what `testListSurvivesMultipleGCCyclesWithHybridDFS` does, with `use_hybrid_dfs` off.
Testing::TestCase testListSurvivesMultipleGCCyclesWithBFS("List survives multiple GC cycles with BFS only", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        size_t list_length = *rc::sizedRange<size_t>(20, 50, 0.1);
        int num_cycles = *rc::sizedRange<int>(2, 5, 0.01);

        HeapConfig config;
        config.use_hybrid_dfs = false;
        auto& alloc = initLegacyAllocator(config);

        UnboxedList list = buildUnboxedList(alloc, list_length);
        alloc.getRootSet().addRoot(&list.head);

        for (int i = 0; i < num_cycles; i++) {
            allocateGarbageInts(alloc, 30);

            alloc.minorGC();

            verifyUnboxedList(list.head, list.values);
        }

        alloc.getRootSet().removeRoot(&list.head);
    });
});

/// Checks that a 300-cell list keeps its Ints, in order, through one minor collection with `use_hybrid_dfs` on. Where
/// the cells end up is not checked.
Testing::TestCase testDeepListLocalityCopying("Deep list with two-pass spine copying works correctly", []() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        const size_t LIST_LENGTH = 300;

        HeapConfig config;
        config.use_hybrid_dfs = true;
        auto& alloc = initLegacyAllocator(config);

        UnboxedList list = buildUnboxedList(alloc, LIST_LENGTH);
        alloc.getRootSet().addRoot(&list.head);

        allocateGarbageInts(alloc, 50);

        alloc.minorGC();

        verifyUnboxedList(list.head, list.values);

        alloc.getRootSet().removeRoot(&list.head);
    });
});

// ============================================================================
// Boxed Ints that look like free cells, in the old generation
// ============================================================================

/// Checks that 64 boxed Ints whose value is the number `Tag_Free` are in the old generation, with their tag and value
/// intact, after they are promoted and one more minor collection has run.
///
/// The value is chosen for the walk of the old generation that ends a semi-space minor in `ECO_HEAP_VALIDATE` builds.
/// `Tag_Int` is 0, so a walk that took tag 0 for an empty cell would step from the header of a boxed Int to its value,
/// which reads as the header of a free cell of size 0, and could then loop for ever. This test cannot find that fault:
/// with `HeapConfig::old_gen_bitmap_alloc` on, as it is here, the walk skips a word in these Ints' blocks whose mark
/// bit is not set, and a value word's is not. In other builds the walk is not compiled in.
Testing::UnitTest testPromotedBoxedIntsValidateWalk(
    "Promoted boxed Ints with adversarial values survive the old-gen validate walk", []() {
        auto& alloc = initLegacyAllocator();

        std::vector<i64> values(64, static_cast<i64>(Tag_Free));
        RootedInts ints = createRootedIntsWithValues(alloc, values);
        TEST_ASSERT(ints.size() == values.size());
        ints.registerRoots(alloc);

        promoteToOldGen(alloc);

        // In `ECO_HEAP_VALIDATE` builds this walks the old generation again, with the Ints already in it at the start.
        allocateGarbageInts(alloc, 10);
        alloc.minorGC();

        for (size_t i = 0; i < ints.roots.size(); i++) {
            void* obj = readBarrier(ints.roots[i]);
            TEST_ASSERT(obj != nullptr);
            TEST_ASSERT(alloc.isInOldGen(obj));
            TEST_ASSERT(getHeader(obj)->tag == Tag_Int);
            TEST_ASSERT(static_cast<ElmInt*>(obj)->value == static_cast<i64>(Tag_Free));
        }

        ints.unregisterRoots(alloc);
    });

#if ECO_HEAP_VALIDATE
// ============================================================================
// The survivor-write census
// ============================================================================

/// Checks the survivor-write census, which hashes the survivors of a minor collection and hashes them again at the
/// start of the next, to find writes into objects that have already survived one.
///
/// An untouched survivor is checked and not counted as changed. One write into a survivor is counted once, under its
/// tag, its constructor and the index of the changed word. A builder, which may be written after it has survived, is
/// skipped, and a write into it is not counted.
Testing::TestCase testSurvivorWriteCensus("threaded-gc-00: survivor-write census counts writes into survived objects", []() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initLegacyAllocator();
    auto* heap = AllocatorTestAccess::getThreadHeap(alloc);
    NurserySpace& nursery = heap->getNursery();
    NurserySpaceTestAccess::setSurvivorWriteCensus(nursery, true);
    NurserySpaceTestAccess::resetSurvivorWriteCensus();

    const u64 kTwoInts = 0b0101;   // slots 0 and 1 are raw Ints, at two bits of kind a slot
    Unboxable v1; v1.i = 1;
    Unboxable v2; v2.i = 2;

    // Negative control: nothing writes into the object.
    HPointer untouched = Elm::alloc::custom(7, {v1, v2}, kTwoInts);
    alloc.getRootSet().addRoot(&untouched);
    alloc.minorGC();            // the object survives and is recorded
    alloc.minorGC();            // the object is checked
    auto c0 = NurserySpaceTestAccess::survivorWriteCensusCounts();
    if (c0.mismatched != 0) throw std::runtime_error("census: false positive on untouched survivor");
    if (c0.checked == 0) throw std::runtime_error("census: nothing was checked");
    alloc.getRootSet().removeRoot(&untouched);

    // A write after survival. `values[1]` is word 3: the header is word 0, the constructor and kinds are word 1, and
    // `values[0]` is word 2.
    NurserySpaceTestAccess::resetSurvivorWriteCensus();
    HPointer written = Elm::alloc::custom(7, {v1, v2}, kTwoInts);
    alloc.getRootSet().addRoot(&written);
    alloc.minorGC();
    Custom* obj = static_cast<Custom*>(alloc.resolve(written));
    obj->values[1].i = 99;
    alloc.minorGC();
    auto c1 = NurserySpaceTestAccess::survivorWriteCensusCounts();
    if (c1.mismatched != 1) throw std::runtime_error("census: write after survival not counted exactly once");
    if (NurserySpaceTestAccess::survivorWriteCensusHits(Tag_Custom, 7, 3) != 1)
        throw std::runtime_error("census: hit not keyed (Tag_Custom, ctor 7, word 3)");
    alloc.getRootSet().removeRoot(&written);

    // A builder, written after survival.
    NurserySpaceTestAccess::resetSurvivorWriteCensus();
    HPointer builder = Elm::alloc::custom(9, {v1, v2}, kTwoInts);
    Elm::alloc::mark_as_builder(getHeader(alloc.resolve(builder)));
    alloc.getRootSet().addRoot(&builder);
    alloc.minorGC();
    static_cast<Custom*>(alloc.resolve(builder))->values[0].i = 42;
    alloc.minorGC();
    auto c2 = NurserySpaceTestAccess::survivorWriteCensusCounts();
    if (c2.skipped_builder == 0) throw std::runtime_error("census: builder object not skipped");
    if (c2.mismatched != 0) throw std::runtime_error("census: builder write counted as a violation");
    Elm::alloc::clear_builder(getHeader(alloc.resolve(builder)));
    alloc.getRootSet().removeRoot(&builder);

    NurserySpaceTestAccess::setSurvivorWriteCensus(nursery, false);
});
#endif
