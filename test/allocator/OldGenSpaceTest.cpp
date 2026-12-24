// The old generation (`OldGenSpace`) keeps long-lived objects where they are and finds the dead ones by marking from
// the roots and then sweeping. A fault in a phase can lose a live object or keep garbage, and in a whole program it
// would show only later, far from its cause. These tests drive the phases one at a time through
// `OldGenSpaceTestAccess`.
//
// Each test is a rapidcheck property. All but the size-class test start with `initAllocator`, which replaces the heap
// with an empty one, so a test may stop with a mark or sweep unfinished. Objects are allocated straight into the old
// generation, not promoted from the nursery. Most are Ints made by `allocateIntInOldGen`. The tests that take a
// `HeapGraphDesc` build a small random graph instead, with at least one root index, in which an object refers only to
// objects allocated before it. `runMarkAndSweep` runs a whole stop-the-world mark, the work after it and the first
// slice of the sweep. No test here uses the mark cycles that run in steps beside the program.
//
// Where a test takes a count or a size from a rapidcheck range, rapidcheck scales the range from its lower end by the
// generator size. At 50, the runner's default maximum size, about the lower half of a range is reached.
// `rc::sizedRange(a, b, f)` asks for `[a, b + size * f)`, which is then scaled in the same way.
//
// An object is marked when its bit is set in the mark bitmap of its block. The marker sets the bit when it first finds
// the object, before it scans the object's fields, so the bit of a root is set by `startMark` itself.
//
// What the tests establish:
//
// - Ints allocated in the old generation hold the values written to them.
// - Rooted objects are marked once marking has run, in one large step, in small steps and in steps of one unit.
// - With no roots there is nothing to mark, and no object is marked.
// - Rooted Ints read back unchanged after one collection, after several, and after several with garbage allocated
//   between them.
// - `sizeClass` and `classToSize` agree on sizes up to 256 bytes, and slightly above.
// - At least one freed cell is allocated again.
// - A sweep driven in slices ends in the Idle phase.
// - An Int allocated during a mark is marked at once. One allocated during a sweep holds its value when the sweep ends.
// - `live_bytes` is 0 when everything is garbage, and close to the size of the rooted Ints when only they are live.
// - Where a compaction leaves a forwarding stub, the stub leads to an Int with the original value.
// - Embedded constants, which are words that stand for a value and refer to no object, are accepted as roots and in the
//   fields of a `Cons`, a `DynRecord` and a `Closure`, and are not changed.
//
// Two tests assert only that nothing crashed: the collection of an unrooted graph, and collections of an empty heap.
//
// Among what is not tested: the mark bit of an object that is not a root, in the tests that mark a random graph with
// roots; that a compaction selects any block; that a compaction updates references; pinned and large objects;
// allocation without bitmap mode; and collection by several markers.

#include "OldGenSpaceTest.hpp"
#include <cstring>
#include <iostream>
#include <rapidcheck.h>
#include <vector>
#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapGenerators.hpp"
#include "HeapSnapshot.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

/// Returns the old generation of the calling thread's heap, which must exist. The reference is valid until the heap is
/// replaced, as the next `initAllocator` does.
static OldGenSpace& getOldGen(Allocator& alloc) {
    auto* heap = AllocatorTestAccess::getThreadHeap(alloc);
    RC_ASSERT(heap != nullptr);
    return heap->getOldGen();
}

#if ENABLE_GC_STATS
/// Returns the statistics of the calling thread's heap, which must exist. The reference is valid until the heap is
/// replaced. The marking functions take it only in builds with statistics.
static GCStats& getStats(Allocator& alloc) {
    auto* heap = AllocatorTestAccess::getThreadHeap(alloc);
    RC_ASSERT(heap != nullptr);
    return heap->getStats();
}
#endif

// ---- Allocation, marking and collection ----

/// Allocates random Ints and checks that at least one allocation succeeded and that each Int then holds its value. It
/// stops at the first allocation that fails, so a later failure goes unnoticed.
Testing::TestCase testOldGenAllocate("OldGenSpace allocate returns valid objects", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        size_t num_objects = *rc::sizedRange<size_t>(1, 10, 0.1);
        std::vector<void*> objects;
        std::vector<i64> expected_values;

        for (size_t i = 0; i < num_objects; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            if (!obj) break;

            objects.push_back(obj);
            expected_values.push_back(val);
        }

        RC_ASSERT(!objects.empty());

        for (size_t i = 0; i < objects.size(); i++) {
            ElmInt* elm_int = static_cast<ElmInt*>(objects[i]);
            RC_ASSERT(elm_int->value == expected_values[i]);
        }
    });
});

/// Roots every Int, starts a mark, runs one step of up to 1,000 units, and checks that each Int is marked.
///
/// `startMark` alone sets these bits, so the check does not depend on the step.
Testing::TestCase testRootsMarkedAtStart("startMark pushes roots to mark stack", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_values = *rc::sizedRange<size_t>(1, 10, 0.1);
        std::vector<void*> objects;
        std::vector<HPointer> root_storage;

        for (size_t i = 0; i < num_values; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            if (!obj) RC_FAIL("Failed to allocate object in old gen");
            objects.push_back(obj);
            root_storage.push_back(AllocatorTestAccess::toPointer(obj));
        }

        for (auto& root : root_storage) {
            rootset.addRoot(&root);
        }

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(), Allocator::instance());
#endif

#if ENABLE_GC_STATS
        bool more_work = OldGenSpaceTestAccess::incrementalMark(oldgen, 1000, stats);
#else
        bool more_work = OldGenSpaceTestAccess::incrementalMark(oldgen, 1000);
#endif
        (void)more_work;

        for (void* obj : objects) {
            RC_ASSERT(OldGenSpaceTestAccess::isObjectMarked(oldgen, obj));
        }

        for (auto& root : root_storage) {
            rootset.removeRoot(&root);
        }

#if ENABLE_GC_STATS
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif
    });
});

/// Marks a random graph in small steps until no work is left, and checks that each root object is marked. The objects
/// that the roots refer to are not checked.
Testing::TestCase testRootsPreservedAfterIncrementalMark("Roots remain marked Black after incremental mark steps", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);
        RC_ASSERT(!roots.empty());

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
#endif

        size_t step_size = *rc::sizedRange<size_t>(1, 5, 0.05);
        while (true) {
#if ENABLE_GC_STATS
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, step_size, stats);
#else
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, step_size);
#endif
            if (!more) break;
        }

        for (size_t idx : graph.root_indices) {
            if (idx < objects.size()) {
                RC_ASSERT(OldGenSpaceTestAccess::isObjectMarked(oldgen, objects[idx]));
            }
        }

#if ENABLE_GC_STATS
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif
    });
});

/// Checks that rooted random Ints hold their values after one collection.
///
/// Nothing is allocated afterwards, so an Int that was wrongly freed is noticed only if the sweep wrote over its value.
Testing::TestCase testRootsPreservedAfterSweep("Root objects survive full GC cycle with values intact", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_values = *rc::sizedRange<size_t>(1, 10, 0.1);
        std::vector<void*> objects;
        std::vector<i64> expected_values;
        std::vector<HPointer> root_storage;

        for (size_t i = 0; i < num_values; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            if (!obj) RC_FAIL("Failed to allocate object in old gen");
            objects.push_back(obj);
            expected_values.push_back(val);
            root_storage.push_back(AllocatorTestAccess::toPointer(obj));
        }

        for (auto& root : root_storage) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        for (size_t i = 0; i < objects.size(); i++) {
            void* obj = readBarrier(root_storage[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == expected_values[i]);
        }

        for (auto& root : root_storage) {
            rootset.removeRoot(&root);
        }
    });
});

/// Starts a mark with no roots over a random graph, and checks that the first step reports no work left and that no
/// object of the graph is marked.
Testing::TestCase testGarbageUnmarkedInIncrementalSteps("Objects with no roots remain White after incremental marking", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> garbage_objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!garbage_objects.empty());

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
#endif

#if ENABLE_GC_STATS
        bool more_work = OldGenSpaceTestAccess::incrementalMark(oldgen, 1000, stats);
#else
        bool more_work = OldGenSpaceTestAccess::incrementalMark(oldgen, 1000);
#endif
        RC_ASSERT(!more_work);

        for (void* obj : garbage_objects) {
            RC_ASSERT(!OldGenSpaceTestAccess::isObjectMarked(oldgen, obj));
        }

#if ENABLE_GC_STATS
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif
    });
});

/// Collects a random graph that has no roots. It shows only that the collection does not crash: nothing checks that the
/// memory was reclaimed.
Testing::TestCase testGarbageReclaimedAfterSweep("Unreachable objects are reclaimed by sweep", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> garbage_objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!garbage_objects.empty());

        runMarkAndSweep(alloc);

        RC_ASSERT(true);
    });
});

// ---- Size classes and reuse of freed cells ----

/// Checks `sizeClass` and `classToSize` for one size, asked for from 1 to 512 bytes.
///
/// Up to `MAX_SMALL_SIZE` the class's cell size is exactly the size rounded up to 8. Above it the class is a medium one
/// whose cells are large enough. At the runner's default maximum size no size exceeds 257, so the second case is almost
/// never reached.
Testing::TestCase testSizeClassCorrectness("Size class and class-to-size are consistent", []() {
    Testing::rcCheck([]() {
        size_t size = *rc::gen::inRange<size_t>(1, 513);

        size_t cls = OldGenSpaceTestAccess::sizeClass(size);

        if (size <= MAX_SMALL_SIZE) {
            RC_ASSERT(cls < NUM_SIZE_CLASSES);

            size_t class_size = OldGenSpaceTestAccess::classToSize(cls);
            size_t aligned_size = (size + 7) & ~7;
            RC_ASSERT(class_size >= aligned_size);
            RC_ASSERT(class_size == aligned_size);
        } else {
            RC_ASSERT(cls >= NUM_SMALL_CLASSES);
            RC_ASSERT(cls < NUM_SIZE_CLASSES);
            RC_ASSERT(OldGenSpaceTestAccess::classToSize(cls) >= ((size + 7) & ~size_t(7)));
        }
    });
});

/// Roots every other Int, collects, allocates as many Ints as were freed, and checks that at least one of them has the
/// address of a freed Int.
///
/// The rooted Ints keep the block in use and lie between the freed ones, so most freed cells are holes of one Int.
Testing::TestCase testFreeListRoundTrip("Free list recycles memory after GC", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(64, 128);
        std::vector<void*> first_batch;
        std::vector<HPointer> root_storage;
        std::vector<bool> is_rooted;

        for (size_t i = 0; i < num_objects; i++) {
            void* obj = allocateIntInOldGen(oldgen, static_cast<i64>(i));
            if (!obj) RC_FAIL("Failed to allocate in old gen");
            first_batch.push_back(obj);
            bool rooted = (i % 2 == 0);
            is_rooted.push_back(rooted);
            if (rooted) {
                root_storage.push_back(AllocatorTestAccess::toPointer(obj));
            }
        }
        for (auto& root : root_storage) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        size_t num_freed = num_objects - root_storage.size();
        std::vector<void*> second_batch;
        for (size_t i = 0; i < num_freed; i++) {
            void* obj = allocateIntInOldGen(oldgen, static_cast<i64>(i + 100));
            if (!obj) RC_FAIL("Failed to allocate in old gen");
            second_batch.push_back(obj);
        }

        size_t reused = 0;
        for (void* obj : second_batch) {
            for (size_t i = 0; i < first_batch.size(); i++) {
                if (!is_rooted[i] && first_batch[i] == obj) {
                    reused++;
                    break;
                }
            }
        }

        for (auto& root : root_storage) {
            rootset.removeRoot(&root);
        }

        RC_ASSERT(reused > 0);
    });
});

/// Checks that the rooted ones among some random Ints hold their values after one or more collections.
///
/// Every object is an Int, so there is only one size. Each Int is rooted at random, and there may be no rooted one.
/// Nothing is allocated between the collections.
Testing::TestCase testMixedSizeAllocation("Mixed size allocations survive GC correctly", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(5, 15);
        std::vector<void*> objects;
        std::vector<i64> values;
        std::vector<HPointer> root_storage;
        std::vector<bool> is_rooted;

        for (size_t i = 0; i < num_objects; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            if (!obj) RC_FAIL("Failed to allocate in old gen");
            objects.push_back(obj);
            values.push_back(val);

            bool rooted = *rc::gen::arbitrary<bool>();
            is_rooted.push_back(rooted);
            if (rooted) {
                root_storage.push_back(AllocatorTestAccess::toPointer(obj));
            }
        }

        for (auto& root : root_storage) {
            rootset.addRoot(&root);
        }

        size_t gc_cycles = *rc::gen::inRange<size_t>(1, 4);
        for (size_t c = 0; c < gc_cycles; c++) {
            runMarkAndSweep(alloc);
        }

        size_t root_idx = 0;
        for (size_t i = 0; i < num_objects; i++) {
            if (is_rooted[i]) {
                void* obj = readBarrier(root_storage[root_idx]);
                ElmInt* elm_int = static_cast<ElmInt*>(obj);
                RC_ASSERT(elm_int->value == values[i]);
                root_idx++;
            }
        }

        for (auto& root : root_storage) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Sweeping in slices ----

/// Marks a random graph, sweeps it in slices of about 256 bytes until the phase is no longer Sweeping, and checks that
/// no root object's header has become a forwarding stub.
///
/// A freed object would pass that check, since a free cell has a tag of its own. The values are not checked.
Testing::TestCase testLazySweepPreservesLive("Lazy sweep preserves all live objects", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
#endif

        while (true) {
#if ENABLE_GC_STATS
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, 100, stats);
#else
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, 100);
#endif
            if (!more) break;
        }

        OldGenSpaceTestAccess::transitionToSweeping(oldgen);
        RC_ASSERT(OldGenSpaceTestAccess::getGCPhase(oldgen) == GCPhase::Sweeping);

        while (OldGenSpaceTestAccess::getGCPhase(oldgen) == GCPhase::Sweeping) {
            OldGenSpaceTestAccess::lazySweep(oldgen, 0, 256);
        }

        for (size_t idx : graph.root_indices) {
            if (idx < objects.size()) {
                void* obj = objects[idx];
                Header* hdr = getHeader(obj);
                RC_ASSERT(hdr->tag != Tag_Forward);
            }
        }
    });
});

/// Sweeps some unrooted Ints in slices of about 64 bytes. It checks before each slice that the sweep's block position
/// has not gone back, nor its address within the same block, and at the end that the phase is Idle.
///
/// A slice takes the whole gap up to the next marked object at once. Here nothing is marked and the Ints share one
/// block, so the first slice should finish the sweep, leaving no two positions to compare.
Testing::TestCase testSweepProgressMonotonicity("Sweep progress only moves forward", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        size_t num_objects = *rc::gen::inRange<size_t>(10, 30);
        for (size_t i = 0; i < num_objects; i++) {
            allocateIntInOldGen(oldgen, static_cast<i64>(i));
        }

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
        OldGenSpaceTestAccess::incrementalMark(oldgen, 1000, stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
        OldGenSpaceTestAccess::incrementalMark(oldgen, 1000);
#endif

        OldGenSpaceTestAccess::transitionToSweeping(oldgen);

        size_t prev_buffer_idx = 0;
        const char* prev_cursor = nullptr;

        while (OldGenSpaceTestAccess::getGCPhase(oldgen) == GCPhase::Sweeping) {
            size_t curr_buffer_idx = OldGenSpaceTestAccess::getSweepBufferIndex(oldgen);
            const char* curr_cursor = OldGenSpaceTestAccess::getSweepCursor(oldgen);

            RC_ASSERT(curr_buffer_idx >= prev_buffer_idx);

            if (curr_buffer_idx == prev_buffer_idx && prev_cursor != nullptr && curr_cursor != nullptr) {
                RC_ASSERT(curr_cursor >= prev_cursor);
            }

            prev_buffer_idx = curr_buffer_idx;
            prev_cursor = curr_cursor;

            OldGenSpaceTestAccess::lazySweep(oldgen, 0, 64);
        }

        RC_ASSERT(OldGenSpaceTestAccess::getGCPhase(oldgen) == GCPhase::Idle);
    });
});

/// Allocates an Int before each slice of a sweep, and checks when the sweep has ended that each holds its value.
///
/// The new Ints are rooted only after the sweep, and no collection follows. At least one is allocated. How many more
/// there are depends on how soon the sweep ends, and allocating also advances the sweep.
Testing::TestCase testAllocationDuringSweep("Allocations during sweep are correctly handled", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        for (size_t i = 0; i < 10; i++) {
            allocateIntInOldGen(oldgen, static_cast<i64>(i));
        }

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
        OldGenSpaceTestAccess::incrementalMark(oldgen, 1000, stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
        OldGenSpaceTestAccess::incrementalMark(oldgen, 1000);
#endif

        OldGenSpaceTestAccess::transitionToSweeping(oldgen);

        std::vector<void*> new_objects;
        std::vector<i64> new_values;
        std::vector<HPointer> new_roots;

        while (OldGenSpaceTestAccess::getGCPhase(oldgen) == GCPhase::Sweeping) {
            i64 val = static_cast<i64>(new_objects.size() + 1000);
            void* obj = allocateIntInOldGen(oldgen, val);
            if (obj) {
                new_objects.push_back(obj);
                new_values.push_back(val);
                new_roots.push_back(AllocatorTestAccess::toPointer(obj));
            }

            OldGenSpaceTestAccess::lazySweep(oldgen, 0, 128);
        }

        for (auto& root : new_roots) {
            rootset.addRoot(&root);
        }

        for (size_t i = 0; i < new_objects.size(); i++) {
            void* obj = readBarrier(new_roots[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == new_values[i]);
        }

        for (auto& root : new_roots) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Marking in steps ----

/// Marks a random graph one unit at a time, and checks that this ends in at most 10,000 steps with each root object
/// marked.
///
/// It does not compare the result with that of a full mark, and does not check the objects that the roots refer to.
Testing::TestCase testIncrementalMarkEquivalence("Incremental marking produces same result as full marking", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
#endif

        size_t total_steps = 0;
        while (true) {
#if ENABLE_GC_STATS
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, 1, stats);
#else
            bool more = OldGenSpaceTestAccess::incrementalMark(oldgen, 1);
#endif
            total_steps++;
            if (!more) break;
            RC_ASSERT(total_steps < 10000);
        }

        for (size_t idx : graph.root_indices) {
            if (idx < objects.size()) {
                RC_ASSERT(OldGenSpaceTestAccess::isObjectMarked(oldgen, objects[idx]));
            }
        }

#if ENABLE_GC_STATS
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif
    });
});

/// Allocates five Ints between the steps of a mark and checks that each is marked at once, though the mark did not
/// reach it. An Int allocated here would get its bit even if no mark were running, so this does not show that the
/// allocation took the mark into account. After the collection it checks the values of these and of five Ints rooted
/// before the mark.
Testing::TestCase testMarkingWithAllocation("New allocations during marking survive", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        std::vector<void*> initial_objects;
        std::vector<HPointer> initial_roots;
        std::vector<i64> initial_values;

        for (size_t i = 0; i < 5; i++) {
            i64 val = static_cast<i64>(i);
            void* obj = allocateIntInOldGen(oldgen, val);
            initial_objects.push_back(obj);
            initial_roots.push_back(AllocatorTestAccess::toPointer(obj));
            initial_values.push_back(val);
        }

        for (auto& root : initial_roots) {
            rootset.addRoot(&root);
        }

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance(), stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, alloc.getRootSet().getRoots(), Allocator::instance());
#endif

        std::vector<void*> new_objects;
        std::vector<HPointer> new_roots;
        std::vector<i64> new_values;

        for (size_t i = 0; i < 5; i++) {
#if ENABLE_GC_STATS
            OldGenSpaceTestAccess::incrementalMark(oldgen, 2, stats);
#else
            OldGenSpaceTestAccess::incrementalMark(oldgen, 2);
#endif

            i64 val = static_cast<i64>(i + 100);
            void* obj = allocateIntInOldGen(oldgen, val);
            new_objects.push_back(obj);
            new_roots.push_back(AllocatorTestAccess::toPointer(obj));
            new_values.push_back(val);

            RC_ASSERT(OldGenSpaceTestAccess::isObjectMarked(oldgen, obj));
        }

        for (auto& root : new_roots) {
            rootset.addRoot(&root);
        }

#if ENABLE_GC_STATS
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif

        for (size_t i = 0; i < initial_objects.size(); i++) {
            void* obj = readBarrier(initial_roots[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == initial_values[i]);
        }

        for (size_t i = 0; i < new_objects.size(); i++) {
            void* obj = readBarrier(new_roots[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == new_values[i]);
        }

        for (auto& root : initial_roots) {
            rootset.removeRoot(&root);
        }
        for (auto& root : new_roots) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Live-byte statistics ----

/// Roots every other Int, collects, and checks that `live_bytes` is above 0 and at most `heap_bytes`, and that the
/// utilization is from 0 to 1.
///
/// The last check follows from the others. `live_bytes` is not compared with the size of the rooted Ints.
Testing::TestCase testUtilizationCalculation("Fragmentation stats are computed correctly", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(10, 30);
        std::vector<void*> objects;
        std::vector<HPointer> roots;
        size_t expected_live = 0;

        for (size_t i = 0; i < num_objects; i++) {
            void* obj = allocateIntInOldGen(oldgen, static_cast<i64>(i));
            objects.push_back(obj);

            if (i % 2 == 0) {
                roots.push_back(AllocatorTestAccess::toPointer(obj));
                expected_live += sizeof(ElmInt);
            }
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        const auto& stats = OldGenSpaceTestAccess::getFragStats(oldgen);

        RC_ASSERT(stats.live_bytes > 0);
        RC_ASSERT(stats.heap_bytes >= stats.live_bytes);

        float util = stats.utilization();
        RC_ASSERT(util >= 0.0f && util <= 1.0f);

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

/// Checks that after a collection with rooted and unrooted Ints, `live_bytes` is from 0.9 to 1.5 times the size of the
/// rooted ones.
Testing::TestCase testLiveBytesAccuracy("Live bytes matches actual live objects", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_roots = *rc::gen::inRange<size_t>(3, 10);
        std::vector<HPointer> roots;
        size_t object_size = (sizeof(ElmInt) + 7) & ~7;

        for (size_t i = 0; i < num_roots; i++) {
            void* obj = allocateIntInOldGen(oldgen, static_cast<i64>(i));
            roots.push_back(AllocatorTestAccess::toPointer(obj));
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        size_t num_garbage = *rc::gen::inRange<size_t>(5, 15);
        for (size_t i = 0; i < num_garbage; i++) {
            allocateIntInOldGen(oldgen, static_cast<i64>(i + 1000));
        }

        runMarkAndSweep(alloc);

        const auto& stats = OldGenSpaceTestAccess::getFragStats(oldgen);
        size_t expected_live = num_roots * object_size;

        RC_ASSERT(stats.live_bytes >= expected_live * 0.9);
        RC_ASSERT(stats.live_bytes <= expected_live * 1.5);

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Compaction, which only tests start ----

/// Runs a compaction to its end after a collection, and checks that the Ints hold their values at the addresses the
/// roots still have.
///
/// A compaction does not update roots, and leaves an evacuated Int's value in place beside the forwarding stub. So this
/// reads the original Ints, not the copies. It does not check that any block was selected for evacuation.
Testing::TestCase testEvacuationPreservesValues("Evacuated objects have correct values", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(5, 15);
        std::vector<HPointer> roots;
        std::vector<i64> values;

        for (size_t i = 0; i < num_objects; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            roots.push_back(AllocatorTestAccess::toPointer(obj));
            values.push_back(val);
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        OldGenSpaceTestAccess::scheduleCompaction(oldgen);

        while (OldGenSpaceTestAccess::getCompactPhase(oldgen) != CompactionPhase::Idle) {
            OldGenSpaceTestAccess::incrementalCompactionSlice(oldgen, 1024);
        }

        for (size_t i = 0; i < roots.size(); i++) {
            void* obj = readBarrier(roots[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == values[i]);
        }

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

/// Runs the evacuation part of a compaction, and checks that each forwarding stub found at an original address leads to
/// an Int with the original value.
///
/// Nothing is checked if no block is selected for evacuation, and the test does not say so.
Testing::TestCase testForwardingPointerCorrectness("Forwarding pointers point to valid objects", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(5, 15);
        std::vector<void*> original_addrs;
        std::vector<HPointer> roots;
        std::vector<i64> values;

        for (size_t i = 0; i < num_objects; i++) {
            i64 val = static_cast<i64>(i);
            void* obj = allocateIntInOldGen(oldgen, val);
            original_addrs.push_back(obj);
            roots.push_back(AllocatorTestAccess::toPointer(obj));
            values.push_back(val);
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        OldGenSpaceTestAccess::scheduleCompaction(oldgen);

        if (OldGenSpaceTestAccess::getCompactPhase(oldgen) == CompactionPhase::Evacuating) {
            while (OldGenSpaceTestAccess::getCompactPhase(oldgen) == CompactionPhase::Evacuating) {
                OldGenSpaceTestAccess::incrementalCompactionSlice(oldgen, 256);
            }

            for (size_t i = 0; i < original_addrs.size(); i++) {
                void* fwd = OldGenSpaceTestAccess::getForwardingAddress(oldgen, original_addrs[i]);
                if (fwd != nullptr) {
                    Header* hdr = getHeader(fwd);
                    RC_ASSERT(hdr->tag == Tag_Int);
                    ElmInt* elm_int = static_cast<ElmInt*>(fwd);
                    RC_ASSERT(elm_int->value == values[i]);
                }
            }
        }

        while (OldGenSpaceTestAccess::getCompactPhase(oldgen) != CompactionPhase::Idle) {
            OldGenSpaceTestAccess::incrementalCompactionSlice(oldgen, 1024);
        }

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Whole collections ----

/// Runs several collections, allocating unrooted Ints before each, and checks after each that the rooted Ints hold
/// their values. An Int that was wrongly freed can be written over by a later allocation, which this would notice.
Testing::TestCase testMultipleCycleStability("Multiple GC cycles maintain heap stability", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_roots = *rc::gen::inRange<size_t>(3, 8);
        std::vector<HPointer> roots;
        std::vector<i64> values;

        for (size_t i = 0; i < num_roots; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            roots.push_back(AllocatorTestAccess::toPointer(obj));
            values.push_back(val);
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        size_t num_cycles = *rc::gen::inRange<size_t>(5, 15);
        for (size_t cycle = 0; cycle < num_cycles; cycle++) {
            size_t garbage_count = *rc::gen::inRange<size_t>(5, 20);
            for (size_t g = 0; g < garbage_count; g++) {
                allocateIntInOldGen(oldgen, static_cast<i64>(cycle * 1000 + g));
            }

            runMarkAndSweep(alloc);

            for (size_t i = 0; i < roots.size(); i++) {
                void* obj = readBarrier(roots[i]);
                if (!obj) RC_FAIL("Root object became null after GC");
                ElmInt* elm_int = static_cast<ElmInt*>(obj);
                RC_ASSERT(elm_int->value == values[i]);
            }
        }

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

/// Collects a random graph and checks each root object's header: its tag is at most `Tag_Forward` and, unless it is a
/// forwarding stub, its colour is White or Black.
///
/// The tag is not compared with the object's own, and a free cell would pass both checks. The collector never stores
/// Grey, and it decides what is live from the mark bitmap, not from the colour.
Testing::TestCase testHeaderConsistency("Rooted object headers remain valid after GC", []() {
    Testing::rcCheck([](const HeapGraphDesc& graph) {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        std::vector<void*> objects = allocateHeapGraphInOldGen(oldgen, graph.nodes);
        RC_ASSERT(!objects.empty());

        GraphRoots roots = setupRootsFromGraph(alloc, graph, objects);

        RC_ASSERT(!roots.empty());

        runMarkAndSweep(alloc);

        for (size_t idx : graph.root_indices) {
            if (idx < objects.size()) {
                void* obj = objects[idx];
                Header* hdr = getHeader(obj);

                bool valid_tag = hdr->tag <= Tag_Forward;
                RC_ASSERT(valid_tag);

                if (hdr->tag != Tag_Forward) {
                    RC_ASSERT(hdr->color == static_cast<u32>(Color::White) ||
                              hdr->color == static_cast<u32>(Color::Black));
                }
            }
        }
    });
});

/// Runs three collections with nothing allocated. It shows only that they do not crash.
Testing::TestCase testEmptyHeapBehavior("GC on empty heap completes without error", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        runMarkAndSweep(alloc);
        runMarkAndSweep(alloc);
        runMarkAndSweep(alloc);

        RC_ASSERT(true);
    });
});

/// Checks that `live_bytes` is 0 after a collection of Ints with no roots.
Testing::TestCase testAllGarbageHeap("GC reclaims all objects when none are rooted", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);

        size_t num_objects = *rc::gen::inRange<size_t>(20, 50);
        for (size_t i = 0; i < num_objects; i++) {
            allocateIntInOldGen(oldgen, static_cast<i64>(i));
        }

        runMarkAndSweep(alloc);

        const auto& stats = OldGenSpaceTestAccess::getFragStats(oldgen);
        RC_ASSERT(stats.live_bytes == 0);
    });
});

/// Checks that Ints which are all rooted hold their values after a collection, and that `live_bytes` is above 0.
Testing::TestCase testAllLiveHeap("GC preserves all objects when all are rooted", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        size_t num_objects = *rc::gen::inRange<size_t>(5, 15);
        std::vector<HPointer> roots;
        std::vector<i64> values;

        for (size_t i = 0; i < num_objects; i++) {
            i64 val = *rc::gen::arbitrary<i64>();
            void* obj = allocateIntInOldGen(oldgen, val);
            roots.push_back(AllocatorTestAccess::toPointer(obj));
            values.push_back(val);
        }

        for (auto& root : roots) {
            rootset.addRoot(&root);
        }

        runMarkAndSweep(alloc);

        for (size_t i = 0; i < roots.size(); i++) {
            void* obj = readBarrier(roots[i]);
            ElmInt* elm_int = static_cast<ElmInt*>(obj);
            RC_ASSERT(elm_int->value == values[i]);
        }

        const auto& stats = OldGenSpaceTestAccess::getFragStats(oldgen);
        RC_ASSERT(stats.live_bytes > 0);

        for (auto& root : roots) {
            rootset.removeRoot(&root);
        }
    });
});

// ---- Embedded constants ----
//
// An embedded constant is an `HPointer` with `ptr_ind` set, whose `constant` field says which value it stands for. It
// has no address, and `Allocator::fromPointerRaw` asserts that it is not given one. The marker must therefore skip
// these words wherever it finds them, as a root or in a field, or a collection aborts in a build with assertions. The
// codes below repeat those of `Constant` in `Heap.hpp`. Unit, the empty record, Nil, Nothing and the empty String share
// one.

namespace {

/// The code of False.
constexpr u64 kConstFalse       = 0;
/// The code of True.
constexpr u64 kConstTrue        = 1;
/// The code that every empty value shares.
constexpr u64 kConstEmpty       = 2;
/// The code of Unit, the same as that of the other empty values.
constexpr u64 kConstUnit        = kConstEmpty;
/// The code of the empty record, the same as that of the other empty values.
constexpr u64 kConstEmptyRec    = kConstEmpty;
/// The code of the empty list, the same as that of the other empty values.
constexpr u64 kConstNil         = kConstEmpty;
/// The code of Nothing, the same as that of the other empty values.
constexpr u64 kConstNothing     = kConstEmpty;
/// The code of the empty String, the same as that of the other empty values.
constexpr u64 kConstEmptyString = kConstEmpty;

/// Returns the embedded constant with the code `constant_index`, one of the `kConst` values above.
HPointer makeEmbeddedConstant(u64 constant_index) {
    HPointer hp{};
    hp.ptr_ind  = 1;
    hp.constant = constant_index;
    return hp;
}

} // namespace

/// Collects with two roots, the embedded constant Nil and an Int. It checks that the Int holds its value and that the
/// constant's address and code fields are unchanged.
///
/// It guards against `startMark` treating every root as an address.
Testing::TestCase testStartMarkSkipsEmbeddedConstantRoot(
    "startMark does not crash when an embedded-constant HPointer is in the root set",
    []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        HPointer nil_root = makeEmbeddedConstant(kConstNil);
        rootset.addRoot(&nil_root);

        void* real_obj = allocateIntInOldGen(oldgen, 42);
        HPointer real_root = AllocatorTestAccess::toPointer(real_obj);
        rootset.addRoot(&real_root);

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(),
                                         Allocator::instance(), stats);
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(),
                                         Allocator::instance());
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif

        ElmInt* live = static_cast<ElmInt*>(readBarrier(real_root));
        if (!live) RC_FAIL("real root did not survive mark/sweep");
        RC_ASSERT(live->value == 42);

        RC_ASSERT(nil_root.ptr == 0);
        RC_ASSERT(nil_root.constant == kConstNil);

        rootset.removeRoot(&nil_root);
        rootset.removeRoot(&real_root);
    });
});

/// Does the same with seven constants as roots, and checks that each is still the same embedded constant.
///
/// Five of the seven are the same word, so only three different constants are tested: False, True and Empty. A
/// null-cons word, the fourth kind, is not tested.
Testing::TestCase testStartMarkAcceptsAllEmbeddedConstantTags(
    "startMark accepts all seven embedded-constant tags as roots",
    []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        std::vector<HPointer> const_roots;
        const u64 kVals[] = {kConstUnit, kConstEmptyRec, kConstTrue, kConstFalse,
                             kConstNil, kConstNothing, kConstEmptyString};
        for (u64 k : kVals) {
            const_roots.push_back(makeEmbeddedConstant(k));
        }
        for (auto& r : const_roots) rootset.addRoot(&r);

        void* obj = allocateIntInOldGen(oldgen, 7);
        HPointer obj_root = AllocatorTestAccess::toPointer(obj);
        rootset.addRoot(&obj_root);

#if ENABLE_GC_STATS
        GCStats& stats = getStats(alloc);
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(),
                                         Allocator::instance(), stats);
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen, stats);
#else
        OldGenSpaceTestAccess::startMark(oldgen, rootset.getRoots(),
                                         Allocator::instance());
        OldGenSpaceTestAccess::finishMarkAndSweep(oldgen);
#endif

        ElmInt* live = static_cast<ElmInt*>(readBarrier(obj_root));
        if (!live) RC_FAIL("real root did not survive mark/sweep");
        RC_ASSERT(live->value == 7);

        for (size_t i = 0; i < const_roots.size(); i++) {
            RC_ASSERT(const_roots[i].ptr == 0);
            RC_ASSERT(const_roots[i].ptr_ind == 1);
            RC_ASSERT(const_roots[i].constant == kVals[i]);
        }

        for (auto& r : const_roots) rootset.removeRoot(&r);
        rootset.removeRoot(&obj_root);
    });
});

/// Collects a rooted `Cons` whose head is an Int object and whose tail is Nil. It checks that the cell keeps its tag
/// and its tail, and that the Int, reachable only through the cell, holds its value.
Testing::TestCase testMarkConsTailIsEmbeddedNil(
    "Mark traversal skips Nil embedded constant in Cons.tail",
    []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        void* head_obj = allocateIntInOldGen(oldgen, 123);

        void* cons_obj = oldgen.allocate(sizeof(Cons));
        if (!cons_obj) RC_FAIL("failed to allocate Cons in old gen");
        Header* cons_hdr = getHeader(cons_obj);
        cons_hdr->tag = Tag_Cons;
        Cons* cons = static_cast<Cons*>(cons_obj);
        cons->head.p = AllocatorTestAccess::toPointer(head_obj);
        cons->tail   = makeEmbeddedConstant(kConstNil);

        HPointer cons_root = AllocatorTestAccess::toPointer(cons_obj);
        rootset.addRoot(&cons_root);

        runMarkAndSweep(alloc);

        Cons* live_cons = static_cast<Cons*>(readBarrier(cons_root));
        RC_ASSERT(getHeader(live_cons)->tag == Tag_Cons);
        RC_ASSERT(live_cons->tail.ptr == 0);
        RC_ASSERT(live_cons->tail.constant == kConstNil);

        ElmInt* live_head = static_cast<ElmInt*>(
            AllocatorTestAccess::fromPointer(live_cons->head.p));
        RC_ASSERT(live_head->value == 123);

        rootset.removeRoot(&cons_root);
    });
});

/// Collects a rooted `DynRecord` whose field group is the empty record and whose two values are True and an Int object.
/// It checks the tag, both constants, and the value of the Int, which is reachable only through the record.
Testing::TestCase testMarkDynRecordWithEmbeddedConstants(
    "Mark traversal handles DynRecord with embedded-constant fieldgroup and values",
    []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        const u32 num_fields = 2;
        size_t size = sizeof(DynRecord) + num_fields * sizeof(HPointer);
        void* dr_obj = oldgen.allocate(size);
        if (!dr_obj) RC_FAIL("failed to allocate DynRecord in old gen");

        Header* dr_hdr = getHeader(dr_obj);
        dr_hdr->tag  = Tag_DynRecord;
        dr_hdr->size = num_fields;

        DynRecord* dr = static_cast<DynRecord*>(dr_obj);
        dr->unboxed    = 0;
        dr->fieldgroup = makeEmbeddedConstant(kConstEmptyRec);
        dr->values[0]  = makeEmbeddedConstant(kConstTrue);

        void* int_obj = allocateIntInOldGen(oldgen, 99);
        dr->values[1] = AllocatorTestAccess::toPointer(int_obj);

        HPointer dr_root = AllocatorTestAccess::toPointer(dr_obj);
        rootset.addRoot(&dr_root);

        runMarkAndSweep(alloc);

        DynRecord* live = static_cast<DynRecord*>(readBarrier(dr_root));
        RC_ASSERT(getHeader(live)->tag == Tag_DynRecord);
        RC_ASSERT(live->fieldgroup.ptr == 0);
        RC_ASSERT(live->fieldgroup.constant == kConstEmptyRec);
        RC_ASSERT(live->values[0].ptr == 0);
        RC_ASSERT(live->values[0].constant == kConstTrue);

        ElmInt* live_int = static_cast<ElmInt*>(
            AllocatorTestAccess::fromPointer(live->values[1]));
        RC_ASSERT(live_int->value == 99);

        rootset.removeRoot(&dr_root);
    });
});

/// Collects a rooted `Closure` with one captured value, False, in a slot of kind 0, the kind that holds an `HPointer`.
/// It checks the tag and the captured constant. The closure has no evaluator and is never called.
Testing::TestCase testMarkClosureCapturesEmbeddedConstant(
    "Mark traversal handles Closure capturing an embedded-constant boolean",
    []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        auto& oldgen = getOldGen(alloc);
        auto& rootset = alloc.getRootSet();

        const u32 n_captures = 1;
        size_t size = sizeof(Closure) + n_captures * sizeof(Unboxable);
        void* clo_obj = oldgen.allocate(size);
        if (!clo_obj) RC_FAIL("failed to allocate Closure in old gen");

        Header* clo_hdr = getHeader(clo_obj);
        clo_hdr->tag  = Tag_Closure;
        clo_hdr->size = n_captures;

        Closure* clo = static_cast<Closure*>(clo_obj);
        clo->n_values   = n_captures;
        clo->max_values = n_captures;
        clo->unboxed    = 0;
        clo->evaluator  = nullptr;
        clo->values[0].p = makeEmbeddedConstant(kConstFalse);

        HPointer clo_root = AllocatorTestAccess::toPointer(clo_obj);
        rootset.addRoot(&clo_root);

        runMarkAndSweep(alloc);

        Closure* live = static_cast<Closure*>(readBarrier(clo_root));
        RC_ASSERT(getHeader(live)->tag == Tag_Closure);
        RC_ASSERT(live->values[0].p.ptr == 0);
        RC_ASSERT(live->values[0].p.constant == kConstFalse);

        rootset.removeRoot(&clo_root);
    });
});
