// These tests exist because an old generation could keep every block it ever used, give back so many that it falls
// below its minimum size, or fail to reuse what it freed, and a program would still compute the right results.
//
// The figure they watch is `Allocator::getOldGenCommittedBytes`. Despite its name it is the bytes of blocks in use
// (acquired and not yet released), not the memory committed. The *floor* is the size below which a major collection
// does not take the old generation: the larger of `initial_old_gen_size` and `alloc_buffer_size`.
//
// Fixture: `capacityHeapConfig` gives a small heap of 64 KiB blocks whose floor is four blocks. Most tests fill it with
// byte buffers of `LARGE_PAYLOAD` bytes. Each is a large object, placed directly in the old generation, and fills one
// block that the old generation has set aside for large objects (a large-object block).
//
// What the tests establish:
// - `testCapacityShrinksAfterMajorGC`: once 12 large objects are dead, two major collections lower the bytes in use,
//   but not below the floor.
// - `testLargeBlockReuseSameAddress`: a new large object gets the address of a dead one of the same size.
// - `testEmptyPageConvertedToLarge`: a large byte buffer goes in a large-object block, and allocating it leaves the
//   bytes in use unchanged if some block was empty.
// - `testShrinkHysteresisGuard`: the bytes in use do not grow when a quarter of 16 large objects die.
// - `testShrinkHonorsFloor` and `testUnassignedBlocksShrink`: the bytes in use stay at or above the floor after two
//   major collections, of dead large objects and of dead small ones. The second also checks that they do not grow.
// - `testDecommitFlagPathExercised`: the floor holds, and a large object can be allocated afterwards, with
//   `decommit_on_oldgen_release` off and on.
// - `testReusedExtentTailIsReleased`: the `Allocator` splits a released extent that is larger than a request, and
//   counts exactly the bytes handed out.
//
// Among what is not tested: which of the old generation's ways of giving blocks back released them, whether a
// collection holds back near the target utilization, whether the pages of a released block are really discarded, and
// the contents of any object after a collection.

#include "OldGenCapacityTest.hpp"

#include <cstring>
#include <vector>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

namespace {

/// Builds the configuration of these tests: a 64 MiB heap with 64 KiB blocks, a nursery that cannot grow and whose
/// `nursery_block_count` is 8, and an old generation that starts with, and does not shrink below, four blocks.
///
/// An object of `alloc_buffer_size` bytes also reaches `large_object_threshold`, so a buffer that fills a block is a
/// large object.
HeapConfig capacityHeapConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size       = 64 * 1024;
    cfg.nursery_block_count     = 8;
    // Fixed at the initial size: with the default growth limit the extents of one region nursery would not fit in the
    // half of this small heap that nurseries get. The size itself must leave each side (half the blocks) at least three
    // times the largest object below `large_object_threshold`, or `validate` throws.
    cfg.nursery_max_block_count = 8;
    cfg.initial_old_gen_size    = 256 * 1024;
    cfg.max_heap_size           = 64ULL * 1024 * 1024;
    cfg.large_object_threshold  = 64 * 1024;
    cfg.major_gc_initiating_occupancy = 0.75f;
    cfg.major_gc_target_utilization   = 0.50f;
    cfg.decommit_on_oldgen_release    = true;
    cfg.validate();
    return cfg;
}

/// The payload, in bytes, of a `ByteBuffer` whose total size is exactly one block of `capacityHeapConfig`. It is the
/// largest that still shares the large-object blocks' allocator; a bigger object would get a block of its own.
constexpr size_t LARGE_PAYLOAD = 64 * 1024 - sizeof(Header);

/// Allocates a `ByteBuffer` of `payload_bytes` bytes, each 0xAB, and returns its heap word, which is not rooted.
///
/// A large allocation that cannot be served ends the process, so for one the null check cannot fail.
HPointer allocLargeByteBuffer(Allocator& alloc, size_t payload_bytes) {
    void* obj = alloc.allocate(sizeof(ByteBuffer) + payload_bytes, Tag_ByteBuffer);
    TEST_ASSERT(obj != nullptr);
    ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
    // `Allocator::allocate` leaves the total size here for this tag, where a `ByteBuffer` keeps its length.
    buf->header.size = static_cast<u32>(payload_bytes);
    std::memset(buf->bytes, 0xAB, payload_bytes);
    return AllocatorTestAccess::toPointer(obj);
}

/// Returns how many of the old generation's blocks are swept and have no live bytes, leaving out blocks that hold a
/// single large object of their own. Empty large-object blocks are counted; pages not yet made into blocks are not.
size_t countFullyFreePages(const OldGenSpace& og) {
    size_t n = 0;
    const auto& meta = OldGenSpaceTestAccess::getBufferMeta(og);
    const auto& blocks = OldGenSpaceTestAccess::getBlocks(og);
    for (size_t i = 0; i < meta.size() && i < blocks.size(); ++i) {
        if (meta[i].fully_swept && meta[i].live_bytes == 0
            && !blocks[i].is_large) {
            ++n;
        }
    }
    return n;
}

}  // namespace

/// Checks that the bytes in use fall after 12 large objects die, that they stay at or above the floor, and that another
/// large object can then be allocated.
Testing::TestCase testCapacityShrinksAfterMajorGC(
    "Old-gen committed shrinks after major GC reclaims most live data", []() {
    auto cfg = capacityHeapConfig();
    auto& alloc = initAllocator(cfg);

    // Eight blocks more than the heap starts with, so there is something to give back.
    std::vector<HPointer> roots;
    for (int i = 0; i < 12; ++i) {
        roots.push_back(allocLargeByteBuffer(alloc, LARGE_PAYLOAD));
    }
    for (auto& r : roots) alloc.getRootSet().addRoot(&r);

    const size_t committed_after_alloc = alloc.getOldGenCommittedBytes();
    TEST_ASSERT(committed_after_alloc >= cfg.initial_old_gen_size);

    for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    roots.clear();

    alloc.majorGC();
    alloc.majorGC();

    const size_t committed_after_gc = alloc.getOldGenCommittedBytes();
    TEST_ASSERT(committed_after_gc < committed_after_alloc);

    const size_t min_heap = std::max(cfg.initial_old_gen_size, cfg.alloc_buffer_size);
    TEST_ASSERT(committed_after_gc >= min_heap);

    // A large allocation that cannot be served ends the process, so getting past this call is the check. The assertion
    // below holds for any address.
    HPointer extra = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
    alloc.getRootSet().addRoot(&extra);
    TEST_ASSERT(extra.ptr_ind == 0 || extra.ptr != 0);
    alloc.getRootSet().removeRoot(&extra);
});

/// Checks that a large object allocated after another of the same size has died gets the dead one's address.
///
/// The block is reused inside the old generation. It is not released to the `Allocator` in between.
Testing::TestCase testLargeBlockReuseSameAddress(
    "Released large block is reused at the same address by the next allocation", []() {
    auto cfg = capacityHeapConfig();
    cfg.decommit_on_oldgen_release = false;
    auto& alloc = initAllocator(cfg);

    // `pad` stays live and fills a block of its own, so the block of `first` is the only empty large-object block.
    HPointer pad = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
    alloc.getRootSet().addRoot(&pad);

    HPointer first = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
    void* first_addr = AllocatorTestAccess::fromPointer(first);

    // `first` was never rooted, so the first of these already frees it.
    alloc.majorGC();
    alloc.majorGC();

    HPointer second = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
    void* second_addr = AllocatorTestAccess::fromPointer(second);

    TEST_ASSERT(first_addr == second_addr);

    alloc.getRootSet().removeRoot(&pad);
});

/// Checks that a large byte buffer is placed in a large-object block, and that allocating it leaves the bytes in use
/// unchanged when `countFullyFreePages` finds an empty block. If it finds none, the bytes in use are not checked.
///
/// Despite the test's name, no empty block is converted: a new large-object block is made from a page the old
/// generation holds but has not made into a block, or from one acquired from the `Allocator` if it holds none.
Testing::TestCase testEmptyPageConvertedToLarge(
    "Large allocations take an LOS block without growing committed while pages are free", []() {
    auto cfg = capacityHeapConfig();
    cfg.decommit_on_oldgen_release = false;
    auto& alloc = initAllocator(cfg);
    auto* heap = AllocatorTestAccess::getThreadHeap(alloc);
    auto& og = heap->getOldGen();

    // Boxed Ints are promoted into ordinary blocks and then dropped, so the major collection finds those empty.
    std::vector<i64> values(64);
    for (size_t i = 0; i < values.size(); ++i) values[i] = static_cast<i64>(i);
    auto rooted = createRootedIntsWithValues(alloc, values);
    rooted.registerRoots(alloc);
    promoteToOldGen(alloc);
    rooted.unregisterRoots(alloc);

    alloc.majorGC();

    const size_t free_pages_before = countFullyFreePages(og);

    const size_t committed_before = alloc.getOldGenCommittedBytes();
    HPointer big = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
    alloc.getRootSet().addRoot(&big);
    const size_t committed_after = alloc.getOldGenCommittedBytes();

    TEST_ASSERT(og.isLosBlock(OldGenSpaceTestAccess::blockIdFor(og, AllocatorTestAccess::fromPointer(big))));
    if (free_pages_before > 0) {
        TEST_ASSERT(committed_after == committed_before);
    }

    alloc.getRootSet().removeRoot(&big);
});

/// Checks that the bytes in use do not grow over a major collection that finds a quarter of 16 large objects dead.
///
/// It does not check what the test's name says. The assertion accepts any decrease, and the collection may release
/// empty large-object blocks whatever the utilization.
Testing::TestCase testShrinkHysteresisGuard(
    "Shrink does not fire inside the hysteresis band (occupancy ~ target)", []() {
    auto cfg = capacityHeapConfig();
    auto& alloc = initAllocator(cfg);

    std::vector<HPointer> roots;
    for (int i = 0; i < 16; ++i) {
        roots.push_back(allocLargeByteBuffer(alloc, LARGE_PAYLOAD));
    }
    for (auto& r : roots) alloc.getRootSet().addRoot(&r);

    // Everything is live and fills the old generation, so this collection grows it. The figure read below, which the
    // final assertion uses as its limit, includes that growth.
    alloc.majorGC();

    const size_t committed_high_live = alloc.getOldGenCommittedBytes();

    for (size_t i = 0; i < roots.size() / 4; ++i) {
        alloc.getRootSet().removeRoot(&roots[i]);
    }

    alloc.majorGC();

    const size_t committed_after = alloc.getOldGenCommittedBytes();
    TEST_ASSERT(committed_after <= committed_high_live);

    for (size_t i = roots.size() / 4; i < roots.size(); ++i) {
        alloc.getRootSet().removeRoot(&roots[i]);
    }
});

/// Checks that the bytes in use are at or above the floor after 12 large objects die. It does not check that they fell;
/// `testCapacityShrinksAfterMajorGC` does.
Testing::TestCase testShrinkHonorsFloor(
    "Shrink never drops committed below max(initial_old_gen_size, alloc_buffer_size)", []() {
    auto cfg = capacityHeapConfig();
    auto& alloc = initAllocator(cfg);

    std::vector<HPointer> roots;
    for (int i = 0; i < 12; ++i) {
        roots.push_back(allocLargeByteBuffer(alloc, LARGE_PAYLOAD));
    }
    for (auto& r : roots) alloc.getRootSet().addRoot(&r);

    for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
    roots.clear();

    alloc.majorGC();
    alloc.majorGC();

    const size_t min_heap = std::max(cfg.initial_old_gen_size, cfg.alloc_buffer_size);
    const size_t committed = alloc.getOldGenCommittedBytes();
    TEST_ASSERT(committed >= min_heap);
});

/// Checks that two major collections of a heap holding only a few dead Ints neither raise the bytes in use nor take
/// them below the floor.
///
/// The heap starts at its floor, with its four blocks' worth of pages not yet made into blocks, so there may be nothing
/// to release, and the test does not check that anything was.
Testing::TestCase testUnassignedBlocksShrink(
    "Unassigned bag pages stay above the floor across major GCs", []() {
    auto cfg = capacityHeapConfig();
    auto& alloc = initAllocator(cfg);

    std::vector<i64> values(8);
    for (size_t i = 0; i < values.size(); ++i) values[i] = static_cast<i64>(i);
    auto rooted = createRootedIntsWithValues(alloc, values);
    rooted.registerRoots(alloc);
    promoteToOldGen(alloc);
    rooted.unregisterRoots(alloc);

    const size_t committed_before = alloc.getOldGenCommittedBytes();

    alloc.majorGC();
    alloc.majorGC();

    const size_t committed_after = alloc.getOldGenCommittedBytes();
    TEST_ASSERT(committed_after <= committed_before);
    const size_t min_heap = std::max(cfg.initial_old_gen_size,
                                     cfg.alloc_buffer_size);
    TEST_ASSERT(committed_after >= min_heap);
});

/// Checks, with `decommit_on_oldgen_release` off and then on, that the bytes in use are at or above the floor after 8
/// large objects die, and that a large object can be allocated afterwards.
///
/// It checks neither that a block was released nor that a released block's pages were discarded.
Testing::TestCase testDecommitFlagPathExercised(
    "decommit_on_oldgen_release flag exercises both paths cleanly", []() {
    for (bool decommit : {false, true}) {
        auto cfg = capacityHeapConfig();
        cfg.decommit_on_oldgen_release = decommit;
        auto& alloc = initAllocator(cfg);

        std::vector<HPointer> roots;
        for (int i = 0; i < 8; ++i) {
            roots.push_back(allocLargeByteBuffer(alloc, LARGE_PAYLOAD));
        }
        for (auto& r : roots) alloc.getRootSet().addRoot(&r);
        for (auto& r : roots) alloc.getRootSet().removeRoot(&r);
        roots.clear();

        alloc.majorGC();
        alloc.majorGC();

        const size_t min_heap = std::max(cfg.initial_old_gen_size,
                                         cfg.alloc_buffer_size);
        TEST_ASSERT(alloc.getOldGenCommittedBytes() >= min_heap);

        HPointer reuse = allocLargeByteBuffer(alloc, LARGE_PAYLOAD);
        alloc.getRootSet().addRoot(&reuse);
        alloc.getRootSet().removeRoot(&reuse);
    }
});

/// Checks that the `Allocator` splits a released extent of four blocks when two are asked for. The request gets the
/// front of the extent, the other half is listed as a free extent and serves the next request, and the bytes in use
/// match what is handed out after each acquire and at each point where everything has been released.
///
/// It calls the `Allocator` directly, so the old generation does not use these blocks.
Testing::TestCase testReusedExtentTailIsReleased(
    "O7: a reused larger extent is split; the tail is free and in-use is exact", []() {
    auto cfg = capacityHeapConfig();
    auto& alloc = initAllocator(cfg);
    const size_t page = cfg.alloc_buffer_size;
    // Returns whether the released extents include one of exactly `n` bytes at `p`.
    auto onList = [&](char* p, size_t n) {
        for (const auto& e : AllocatorTestAccess::freeBlocks(alloc)) {
            if (e.first == p && e.second == n) return true;
        }
        return false;
    };

    const size_t u0 = alloc.getOldGenCommittedBytes();
    char* x = AllocatorTestAccess::acquireOldGenBlock(alloc, 4 * page);
    TEST_ASSERT(x != nullptr);
    TEST_ASSERT(alloc.getOldGenCommittedBytes() == u0 + 4 * page);
    AllocatorTestAccess::releaseOldGenBlock(alloc, x, 4 * page);
    TEST_ASSERT(alloc.getOldGenCommittedBytes() == u0);

    // The extent at `x` is the only released one, so the first fit takes it.
    char* y = AllocatorTestAccess::acquireOldGenBlock(alloc, 2 * page);
    TEST_ASSERT(y == x);
    TEST_ASSERT(alloc.getOldGenCommittedBytes() == u0 + 2 * page);
    TEST_ASSERT(onList(x + 2 * page, 2 * page));

    char* z = AllocatorTestAccess::acquireOldGenBlock(alloc, 2 * page);
    TEST_ASSERT(z == x + 2 * page);
    TEST_ASSERT(alloc.getOldGenCommittedBytes() == u0 + 4 * page);

    AllocatorTestAccess::releaseOldGenBlock(alloc, y, 2 * page);
    AllocatorTestAccess::releaseOldGenBlock(alloc, z, 2 * page);
    TEST_ASSERT(alloc.getOldGenCommittedBytes() == u0);
});
