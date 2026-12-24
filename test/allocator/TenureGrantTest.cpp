// A tenure job copies nursery survivors into the old generation while the program may go on allocating there. It
// copies into a *grant*: blocks lent to it by `OldGenSpace::grantTenure` and given back by `returnTenureGrant`.
// Allocating more cells than a grant holds aborts the process, and a granted block that the old generation also reused
// or released would be corrupted. These tests check how a grant is filled, used and returned.
//
// Each block here is *uniform*, which means that it is divided into equal cells of one size class. A class keeps a
// queue of the blocks that have free cells, and a *cursor*, which is its position in the block it is allocating from.
// A *virgin* block is a new one, with no cell used. The tests call the grant functions directly, on a fresh heap with
// 32 KiB blocks, an initial old generation of 256 KiB and no concurrent or incremental marking. Three of them start
// from `PartialBlocks`, which leaves partly free blocks in the queue of the 16-byte class.
//
// What the tests establish:
// - `testGrantCoversCounts`: four grants of pseudo-random counts, from a fixed seed, each hold every counted cell, in
//   blocks that are in the tenure state. In the first grant, the blocks of the 16-byte class are the first ones of its
//   queue, in queue order.
// - `testGrantReturnToFront`: the blocks of a partly used grant go back to the front of their queue in grant order, and
//   the next cursor refill takes the first of them.
// - `testGrantAccountingMerge`: the bytes allocated from a grant are added to the old generation's count when the grant
//   is returned and not before, and the increase equals that of as many cursor allocations.
// - `testShrinkSkipsGranted`: a request for an empty block does not take a granted block whose live bytes are still 0.
//
// Among what is not tested:
// - a light shrink that has something to release. The heap in `testShrinkSkipsGranted` is too small for the shrink to
//   consider any block.
// - a real tenure job, or allocation from a grant by several threads (`grantAllocateShared`).
// - ordinary cursor allocation, a mark or a sweep while a grant is live.
// - a grant made while its class has a cursor block, which must be left out of the grant.
// - a grant cut short because the old generation cannot grow.

#include "TenureGrantTest.hpp"

#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The accessor for the private parts of `OldGenSpace`.
using OA = OldGenSpaceTestAccess;

/// Builds the configuration of every test here: 32 KiB blocks, 256 KiB of initial old generation, bitmap allocation,
/// which a grant requires, no concurrent or incremental marking, and serial minors.
HeapConfig grantConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 16;
    cfg.nursery_max_block_count    = 16;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 512ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc       = true;
    cfg.gc_thread_mode             = 0;
    cfg.incremental_mark           = false;
    cfg.gc_minor_threads           = 1;
    cfg.validate();
    return cfg;
}

/// Returns the old generation of the calling thread's heap in `a`. The reference is valid until `a` is next reset, as
/// `initAllocator` does.
OldGenSpace& oldgenOf(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a)->getOldGen(); }

/// A set of rooted old-generation Ints, spread over blocks whose other cells are free.
///
/// The constructor allocates `n` 16-byte Ints, numbered from 0, roots every `keep`-th one and runs a major collection
/// and its sweep. That frees the rest and queues the blocks that have free cells. The destructor unregisters the roots.
///
/// The roots are the addresses of the elements of `roots`, so that vector must not grow, and the object must not be
/// copied or moved. The allocator must not be reset while the object is in use.
struct PartialBlocks {
    std::vector<HPointer> roots;
    Allocator& a;   ///< The process's one allocator.
    size_t keep_;
    /// Fills the old generation of the calling thread's heap in `al`. `keep` must not be 0.
    PartialBlocks(Allocator& al, size_t n, size_t keep) : a(al), keep_(keep) {
        OldGenSpace& og = oldgenOf(a);
        roots.reserve(n / keep + 1);
        for (size_t i = 0; i < n; ++i) {
            void* p = og.allocate(16);
            Header* h = getHeader(p);
            h->tag = Tag_Int;
            h->size = 16;
            static_cast<ElmInt*>(p)->value = static_cast<i64>(i);
            if (i % keep == 0) roots.push_back(AllocatorTestAccess::toPointer(p));
        }
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        a.majorGC();
        OA::driveSweepToCompletion(og);
    }
    ~PartialBlocks() { for (auto& r : roots) a.getRootSet().removeRoot(&r); }
    /// Returns whether every rooted Int still holds its number. The headers are not checked, so this does not notice a
    /// rooted cell that was handed out again as a 16-byte cell, because allocation writes only the header of one.
    bool intact() const {
        for (size_t k = 0; k < roots.size(); ++k)
            if (static_cast<ElmInt*>(AllocatorTestAccess::fromPointer(roots[k]))->value != static_cast<i64>(k * keep_))
                return false;
        return true;
    }
};

}  // namespace

/// Checks four grants in turn. In each, the 16-byte class has a count of at least 1,000, and up to four classes drawn
/// at random get up to 2,999 more per draw. Every granted block must be in the tenure state, a class with a count of 0
/// must get no block, and every counted cell is allocated. After each return no grant may be live and no block may
/// still be in the tenure state. At the end the rooted Ints must hold their numbers.
///
/// The order of the blocks is checked only in the first grant, for the 16-byte class. A grant that is too small, and a
/// block left in the tenure state, abort the process instead of failing an assertion.
Testing::TestCase testGrantCoversCounts(
    "threaded-gc-07: a grant covers every class count, reuse (partial_ front) before virgin blocks",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(grantConfig());
        OldGenSpace& og = oldgenOf(a);
        PartialBlocks pb(a, 20000, 7);
        const size_t cls1 = OA::sizeClass(16);
        const std::vector<BlockId> queued = OA::partialQueue(og, cls1);
        TEST_ASSERT(!queued.empty());
        std::mt19937_64 rng(5);
        for (int round = 0; round < 4; ++round) {
            uint32_t count[NUM_SIZE_CLASSES] = {};
            count[cls1] = 1000 + static_cast<uint32_t>(rng() % 20000);
            for (int k = 0; k < 4; ++k) count[rng() % OA::numSizeClasses(og)] += static_cast<uint32_t>(rng() % 3000);
            OldGenSpace::TenureGrant g;
            og.grantTenure(count, g);
            TEST_ASSERT(g.active && og.activeTenureGrants() == 1);
            for (size_t c = 0; c < NUM_SIZE_CLASSES; ++c) {
                uint64_t free_cells = 0;
                for (const auto& b : g.blocks[c]) {
                    TEST_ASSERT(OA::allocState(og, b.block) == OA::kAllocTenure);
                    free_cells += b.num_cells;   // compared with nothing; allocating every counted cell is the check
                }
                if (count[c] == 0) TEST_ASSERT(g.blocks[c].empty());
            }
            if (round == 0) {
                const size_t k = std::min(queued.size(), g.blocks[cls1].size());
                for (size_t i = 0; i < k; ++i) TEST_ASSERT(g.blocks[cls1][i].block == queued[i]);
            }
            for (size_t c = 0; c < NUM_SIZE_CLASSES; ++c) {
                for (uint32_t i = 0; i < count[c]; ++i) {
                    void* p = og.grantAllocate(g, c, OA::classToSize(c));
                    TEST_ASSERT(p != nullptr);
                }
            }
            og.returnTenureGrant(g);
            TEST_ASSERT(!g.active && og.activeTenureGrants() == 0);
            og.validateTenureBlocks("testGrantCoversCounts");
        }
        TEST_ASSERT(pb.intact());
    });

/// Grants 30,000 16-byte cells, uses 100 of them, which fills no block, and checks that after the return the front of
/// the queue is the granted blocks in grant order. The next allocation must then make the first of them the cursor's
/// block. The rooted Ints must still hold their numbers.
Testing::TestCase testGrantReturnToFront(
    "threaded-gc-07: after a partial use the grant's blocks sit at the partial_ front in grant order",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(grantConfig());
        OldGenSpace& og = oldgenOf(a);
        PartialBlocks pb(a, 20000, 5);
        const size_t cls1 = OA::sizeClass(16);
        uint32_t count[NUM_SIZE_CLASSES] = {};
        count[cls1] = 30000;
        OldGenSpace::TenureGrant g;
        og.grantTenure(count, g);
        std::vector<BlockId> granted;
        for (const auto& b : g.blocks[cls1]) granted.push_back(b.block);
        TEST_ASSERT(granted.size() >= 2);
        for (int i = 0; i < 100; ++i) (void)og.grantAllocate(g, cls1, 16);
        og.returnTenureGrant(g);
        const std::vector<BlockId> q = OA::partialQueue(og, cls1);
        TEST_ASSERT(q.size() >= granted.size());
        for (size_t i = 0; i < granted.size(); ++i) TEST_ASSERT(q[i] == granted[i]);
        const BlockId cur0 = OA::cursorBlock(og, cls1);
        void* p = nullptr;
        // A cursor in the middle of a block would have to use it up before it refilled. Here the major in
        // `PartialBlocks` has emptied the cursor, so the loop does not run and one allocation refills it.
        for (int i = 0; i < 1000000 && OA::cursorBlock(og, cls1) == cur0 && cur0.valid(); ++i) p = og.allocate(16);
        if (!cur0.valid()) p = og.allocate(16);
        (void)p;
        TEST_ASSERT(OA::cursorBlock(og, cls1) == granted[0]);
        TEST_ASSERT(pb.intact());
    });

/// Allocates 5,000 16-byte cells on each of two equal heaps, from a grant on the first and through the cursor on the
/// second, and checks that the old generation's allocated bytes rise by the same amount. On the first heap the count
/// must not change until the grant is returned. The amount itself is not checked.
Testing::TestCase testGrantAccountingMerge(
    "threaded-gc-07: allocated_bytes after a grant's return equals cursor allocation of the same cells",
    []() { G1SyntheticHeapScope g1Synthetic;
        size_t via_grant = 0, via_cursor = 0;
        for (int arm = 0; arm < 2; ++arm) {
            auto& a = initAllocator(grantConfig());
            OldGenSpace& og = oldgenOf(a);
            PartialBlocks pb(a, 20000, 3);
            const size_t cls1 = OA::sizeClass(16);
            const size_t before = OA::allocatedBytes(og);
            if (arm == 0) {
                uint32_t count[NUM_SIZE_CLASSES] = {};
                count[cls1] = 5000;
                OldGenSpace::TenureGrant g;
                og.grantTenure(count, g);
                for (int i = 0; i < 5000; ++i) (void)og.grantAllocate(g, cls1, 16);
                TEST_ASSERT(OA::allocatedBytes(og) == before);
                og.returnTenureGrant(g);
                via_grant = OA::allocatedBytes(og) - before;
            } else {
                for (int i = 0; i < 5000; ++i) (void)og.allocate(16);
                via_cursor = OA::allocatedBytes(og) - before;
            }
        }
        TEST_ASSERT(via_grant == via_cursor);
    });

/// Grants one virgin block, whose live bytes read 0, and checks that it still exists after a light shrink, that it is
/// in the tenure state after the shrink and after a request for an empty block, and that it leaves that state when the
/// grant is returned.
///
/// The shrink returns before it considers any block for release: it does nothing until the heap is more than 1.5 times
/// its floor of 256 KiB, and the heap here is 256 KiB. The request does reach the granted block, which is the only
/// block there is, so it finds nothing.
Testing::TestCase testShrinkSkipsGranted(
    "threaded-gc-07: the light shrink and the empty-block flip skip a granted block (trap 4)",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(grantConfig());
        OldGenSpace& og = oldgenOf(a);
        const size_t cls = OA::sizeClass(64);
        uint32_t count[NUM_SIZE_CLASSES] = {};
        count[cls] = 100;
        OldGenSpace::TenureGrant g;
        og.grantTenure(count, g);
        TEST_ASSERT(g.blocks[cls].size() == 1);
        const BlockId id = g.blocks[cls][0].block;
        TEST_ASSERT(OA::allocState(og, id) == OA::kAllocTenure);
        OA::lightShrink(og, 0);
        TEST_ASSERT(OA::blockLive(og, id) && OA::allocState(og, id) == OA::kAllocTenure);
        void* big = OA::allocFromEmptyRegular(og, 1024);
        if (big != nullptr) TEST_ASSERT(OA::blockIdFor(og, big) != id);
        TEST_ASSERT(OA::allocState(og, id) == OA::kAllocTenure);
        (void)og.grantAllocate(g, cls, 64);
        og.returnTenureGrant(g);
        TEST_ASSERT(OA::allocState(og, id) != OA::kAllocTenure);
    });
