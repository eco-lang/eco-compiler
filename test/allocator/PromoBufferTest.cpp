// Tests for the per-worker state through which a parallel minor collection allocates in the old generation.
//
// To *promote* an object is to copy it from the nursery to the old generation. When several workers promote at once,
// each allocates through a private `OldGenSpace::PromoWorker` and keeps private counts, which are added to the old
// generation's when the promotion ends. If this state chose other cells than the ordinary allocator, lost a block or
// dropped a count, programs could go on running, with a worse heap layout or badly timed major collections.
//
// The tests make a new heap with the semi-space nursery and the settings of `promoConfig`. The first runs
// `minortest::Workload`, a seeded sequence of random allocations. The other two call the promotion functions directly.
//
// What they establish:
//
// - `testPromoViaCtxMatchesSerial`: for seeds 1 to 3, a workload whose serial minor collections promote through
//   worker 0 of a one-worker promotion ends with the same checksum of its values, old-generation layout hash and byte
//   counts as one whose collections call `OldGenSpace::allocate`.
// - `testWorkerCursorReturnedToFront`: two workers promoting objects of one size share a block but take separate chunks
//   of it. After the promotion, that block, whose chunks were all claimed but not all filled, is first in its class's
//   queue, and the block shared after it is the class cursor's.
// - `testLadderUnderMutexAccounting`: after 14,000 promotions of seven sizes by two workers in turn, the old
//   generation's allocated bytes have grown by exactly the sizes of the cells used.
//
// Among what is not tested: workers on different threads (every call here is made on the test's thread), promotion of
// an object too big for any size class, and the counting, in a promotion by several workers, of cells taken from free
// lists or mixed blocks. In builds without `ENABLE_GC_STATS` the switch to worker 0 has no effect, so both runs of the
// first test promote through `OldGenSpace::allocate`. The switch also has no effect on a minor collection that uses the
// parallel copier, which setting the environment variable `ECO_TEST_MINOR_ENGINE` to `P` asks for in builds with
// `ENABLE_GC_STATS`.

#include "PromoBufferTest.hpp"

#include <cstdio>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "MinorWorkload.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

/// Throws `std::runtime_error`, after printing the same message to stderr, if `cond` is false. The message holds the
/// text of `cond` and the place of the check, which is why this is a macro.
#define PB_ASSERT(cond)                                                     \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::ostringstream oss;                                         \
            oss << "PromoBuffer assertion failed: " #cond                   \
                << " at " __FILE__ ":" << __LINE__;                         \
            std::cerr << oss.str() << std::endl;                            \
            throw std::runtime_error(oss.str());                            \
        }                                                                   \
    } while (0)

namespace {

/// Access to the old generation's private state.
using OA = OldGenSpaceTestAccess;

/// Makes the `sz` bytes at `p` a valid `ByteBuffer` full of zeros. `sz` must be at least `sizeof(ByteBuffer)`.
///
/// `allocatePromotion` returns a cell with no object in it, and the tests that call it write one there, as a promotion
/// would.
void formatAsBytes(void* p, size_t sz) {
    std::memset(p, 0, sz);
    Header* h = getHeader(p);
    h->tag = Tag_ByteBuffer;
    h->size = static_cast<u32>(sz - sizeof(ByteBuffer));
}

/// Returns the settings the tests share: a nursery of 256 KiB, both halves together, that cannot grow, an old
/// generation that starts at 256 KiB and allocates by bitmap, one minor-collection worker, and no GC helper pool.
///
/// With a large-object threshold of 8 KiB, the size classes in use go up to 8 KiB cells.
HeapConfig promoConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 8;
    cfg.nursery_max_block_count    = 8;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 512ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc = true;
    cfg.gc_minor_threads = 1;
    cfg.minor_lab_bytes = 4096;   // not the default, so ECO_TEST_MINOR_THREADS leaves this config alone
    cfg.gc_thread_mode = 0;
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap, or null if it has none. The pointer is valid until that heap is destroyed, as it
/// is when the allocator is reset.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the old generation of the calling thread's heap, which the thread must have. The reference is valid as long
/// as that heap.
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

/// What one run of the workload leaves behind, for comparing two runs.
///
/// `checksum` is `Workload::checksum`, which does not read everything (a String's text, for one), and `layout` is
/// `OldGenSpaceTestAccess::layoutHash`. `committed` is the size of the address range the old generation's blocks lie
/// in. `promoted`, `survived` and `minors` are 0 in builds without `ENABLE_GC_STATS`. `majors` is never set or
/// compared.
struct Outcome {
    uint64_t checksum, layout, allocated, committed, blocks, promoted, survived, minors, majors;
};

/// Runs `steps` steps of the workload with 96 slots and seed `seed` on a new heap, then a minor collection, and returns
/// the outcome.
///
/// With `via_ctx`, serial minor collections promote through worker 0 of a promotion context, in builds with
/// `ENABLE_GC_STATS`; without it they call `OldGenSpace::allocate`. If the environment variable `PB_DEBUG` is set,
/// prints a line to stderr at the start.
Outcome runScript(bool via_ctx, uint64_t seed, size_t steps) {
    auto& a = initLegacyAllocator(promoConfig());
    tlh(a)->getNursery().test_serial_promo_via_ctx_ = via_ctx;
    if (std::getenv("PB_DEBUG")) std::fprintf(stderr, "[pb] arm via_ctx=%d seed=%llu\n", (int)via_ctx, (unsigned long long)seed);
    Outcome o{};
    {
        minortest::Workload w(a, 96, seed);
        w.run(steps);
        a.minorGC();
        o.checksum = w.checksum();
    }
    OldGenSpace& g = og(a);
    // The layout hash reads each block's live bytes, some of which the cursors may still hold.
    g.syncCursorLiveBytes();
    o.layout = OA::layoutHash(g);
    o.allocated = OA::allocatedBytes(g);
    o.committed = OA::committedBytes(g);
    o.blocks = OA::numBlocks(g);
#if ENABLE_GC_STATS
    const GCStats& st = tlh(a)->getNursery().getStats();
    o.promoted = st.objects_promoted;
    o.survived = st.objects_survived;
    o.minors = st.minor_gc_count;
#endif
    tlh(a)->getNursery().test_serial_promo_via_ctx_ = false;
    return o;
}

}  // namespace

/// Checks that each field of `Outcome` except `majors` is the same whichever way the workload's objects are promoted.
/// With `ENABLE_GC_STATS`, also checks that the direct run had more than 5 minor collections and 1,000 promotions, so
/// that there was something to compare.
Testing::TestCase testPromoViaCtxMatchesSerial(
    "threaded-gc-06: promotion through worker 0 of a context reproduces allocate() exactly",
    []() { G1SyntheticHeapScope g1Synthetic;
        for (uint64_t seed : {1ull, 2ull, 3ull}) {
            const Outcome a = runScript(false, seed, 60000);
            const Outcome b = runScript(true, seed, 60000);
            PB_ASSERT(a.checksum == b.checksum);
            PB_ASSERT(a.layout == b.layout);
            PB_ASSERT(a.allocated == b.allocated);
            PB_ASSERT(a.committed == b.committed);
            PB_ASSERT(a.blocks == b.blocks);
            PB_ASSERT(a.promoted == b.promoted);
            PB_ASSERT(a.survived == b.survived);
            PB_ASSERT(a.minors == b.minors);
#if ENABLE_GC_STATS
            PB_ASSERT(a.minors > 5);        // there was something to compare
            PB_ASSERT(a.promoted > 1000);
#endif
        }
    });

/// Checks which block and chunk each of two workers gets, then where `endParallelPromotion` puts the class's two
/// blocks.
///
/// Block `b1` is used up as a shared block while worker 1 still has free cells in its chunk. It must be queued, not
/// lost. No other block of the class is waiting, so the check that `b1` is first does not tell the front of the queue
/// from the back.
Testing::TestCase testWorkerCursorReturnedToFront(
    "threaded-gc-06: chunked promotion shares a block; a retired block with cells left goes to the FRONT (W6)",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initLegacyAllocator(promoConfig());
        OldGenSpace& g = og(a);
        const size_t cls = OA::sizeClass(sizeof(Tuple2));
        OldGenSpace::PromoCtx& ctx = g.promoCtx();
        g.beginParallelPromotion(ctx, 3);   // more than one worker, so blocks are shared in chunks
        void* p1 = g.allocatePromotion(ctx.w[1], sizeof(Tuple2), false);
        void* p2 = g.allocatePromotion(ctx.w[2], sizeof(Tuple2), false);
        PB_ASSERT(p1 && p2);
        formatAsBytes(p1, sizeof(Tuple2));
        formatAsBytes(p2, sizeof(Tuple2));
        const BlockId b1 = OA::blockOf(g, p1);
        PB_ASSERT(b1.valid() && OA::blockOf(g, p2) == b1);
        // A chunk is whole 64-bit bitmap words, so the workers never write the same one.
        const size_t cell = OA::classToSize(cls);
        const size_t d = static_cast<char*>(p1) < static_cast<char*>(p2)
            ? static_cast<char*>(p2) - static_cast<char*>(p1)
            : static_cast<char*>(p1) - static_cast<char*>(p2);
        PB_ASSERT(d >= OldGenSpace::kChunkUnitCells * cell);
        // Worker 2 takes every chunk left in the block, until its next cell comes from a new one.
        BlockId b2 = b1;
        for (int i = 0; i < 1000000 && b2 == b1; ++i) {
            void* p = g.allocatePromotion(ctx.w[2], sizeof(Tuple2), false);
            PB_ASSERT(p != nullptr);
            formatAsBytes(p, sizeof(Tuple2));
            b2 = OA::blockOf(g, p);
        }
        PB_ASSERT(b2 != b1);
        g.endParallelPromotion(ctx);
        // Worker 1 used one cell of its chunk, so b1 has cells left.
        PB_ASSERT(OA::partialQueueAt(g, cls, 0) == b1);
        PB_ASSERT(OA::allocState(g, b1) == 1 /* kAllocQueued */);
        // b2 was still the shared block, and the mutator goes on allocating in it.
        PB_ASSERT(OA::cursorBlock(g, cls) == b2);
        PB_ASSERT(OA::allocState(g, b2) == 2 /* kAllocCurrent */);
        PB_ASSERT(OA::allocStateConsistent(g));
    });

/// Checks that `allocated_bytes` grows by the cell size of every promotion, once `endParallelPromotion` has added the
/// workers' private counts. On this new heap every cell comes from a worker's chunk, so no bytes are charged directly
/// under the promotion lock.
///
/// It also checks that each class cursor's block, if it has one, and each queued block is live and in the matching
/// allocation state. That would not show a block that is in neither place.
Testing::TestCase testLadderUnderMutexAccounting(
    "threaded-gc-06: every promotion byte is accounted after the merge (PM6)",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initLegacyAllocator(promoConfig());
        OldGenSpace& g = og(a);
        const size_t before = OA::allocatedBytes(g);
        OldGenSpace::PromoCtx& ctx = g.promoCtx();
        g.beginParallelPromotion(ctx, 2);
        size_t expect = 0;
        // Each size has a class: 520 goes in a 1024-byte cell and 3000 in a 4096-byte one, and the others fit exactly.
        const size_t sizes[] = {16, 24, 40, 64, 136, 520, 3000};
        for (int rep = 0; rep < 2000; ++rep) {
            for (size_t sz : sizes) {
                OldGenSpace::PromoWorker& pw = ctx.w[rep & 1];
                void* p = g.allocatePromotion(pw, sz, false);
                PB_ASSERT(p != nullptr);
                formatAsBytes(p, sz);
                const size_t cls = OA::sizeClass(sz);
                expect += cls < OA::numSizeClasses(g) ? OA::classToSize(cls) : sz;
            }
        }
        g.endParallelPromotion(ctx);
        PB_ASSERT(OA::allocatedBytes(g) - before == expect);
        PB_ASSERT(OA::allocStateConsistent(g));
    });
