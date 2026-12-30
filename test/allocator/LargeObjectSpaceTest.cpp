// Several large objects can lie in one fixed-size block, so a fault in deciding where one goes, or in taking its space
// back, could put two live objects in the same memory, or keep dead space from being used again. These tests check that
// placement, first in `LargeObjectSpace` alone and then through a heap whose old generation uses one.
//
// `LargeObjectSpace` allocates in *granules*, the unit in which it divides a block. It keeps its blocks in two *pools*:
// raw blocks and object blocks. A heap uses the raw pool for *split bodies*, which are the contents of a large String
// or Bytes, stored without a header and apart from the small object that refers to them. The object pool holds large
// objects that have a header. One kind of those is the *YLOS*, a young large object, which may hold pointers, is placed
// outside the nursery, and is aged where it lies.
//
// The first six tests use no heap. Their blocks are plain memory of 512 KiB, aligned to their size. A block of that
// size has granules of 1 KiB. The page size is 4 KiB. The last four use the heap that `losHeapConfig` describes. The
// tests check:
//
// - Coalescing: freeing three neighbouring objects one by one leaves the block one free run, and only the last free
//   reports the block empty.
// - Choice of hole: an object goes into the smaller of two holes that could hold it, which is also the first in the
//   block, and an object of that hole's exact size gets it too. A first-fit search would pass as well.
// - Page alignment: a 64 KiB object placed after a 9 KiB one starts at the next page boundary, not at the next granule.
// - Pools: a request in one pool is refused while only the other has a block, objects of the two pools get different
//   blocks, and a request larger than a block is refused.
// - Empty blocks: `emptyBlocks` lists the blocks that hold nothing, and those can be removed.
// - Random operations: over 20,000 steps from a fixed seed, no new object overlaps a live one, each is in a block of
//   its pool, and freeing everything leaves every block empty. `validate` is run about every 97th step.
// - Placement in a heap: a split Bytes body, a split String body, a YLOS and a pinned `Tag_ByteBuffer` object are all
//   in blocks of the large-object space. The Bytes body and the YLOS are checked again after collections.
// - Freeing in a heap: allocating 1 GiB of 64 KiB Bytes, keeping none, leaves at most 64 blocks.
// - Header-less bodies: a String and a Bytes whose first body byte looks like the tag of a forwarded object read back
//   unchanged after each of three rounds of collections.
// - Exact size: a 64 KiB body occupies 64 KiB of granules, and the next one takes its place once it is dead.
//
// Among what is not tested: a block size that gives a granule other than 1 KiB, how a heap places an object larger than
// a block, Strings and Bytes whose contents are memory the heap does not own, and the return of empty blocks to the
// allocator.
#include "LargeObjectSpaceTest.hpp"

#include <cstdlib>
#include <map>
#include <random>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "StringOps.hpp"
#include "LargeObjectSpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;

namespace {

/// The size, in bytes, of each block the tests without a heap use, and its alignment.
constexpr size_t kBlock = 512 * 1024;
/// The page size, in bytes, that the tests without a heap give to `LargeObjectSpace::init`.
constexpr size_t kPage = 4096;
/// The number of bytes in a kibibyte.
constexpr size_t KiB = 1024;

/// Returns `kBlock` bytes of uninitialised memory aligned to `kBlock`, or null if there is none. The caller must give
/// it to `freeBlock`.
char* alignedBlock() {
#if defined(_WIN32)
    // The C runtime there has no `std::aligned_alloc`.
    return static_cast<char*>(_aligned_malloc(kBlock, kBlock));
#else
    return static_cast<char*>(std::aligned_alloc(kBlock, kBlock));
#endif
}

/// Frees `b`, which must come from `alignedBlock` or be null.
void freeBlock(char* b) {
#if defined(_WIN32)
    _aligned_free(b);
#else
    std::free(b);
#endif
}

/// The memory of several blocks for a `LargeObjectSpace` that no heap owns.
///
/// The constructor allocates the blocks and the destructor frees them, so an `Arena` must outlive every use of an
/// address inside them. It must not be copied, although the compiler allows it: both copies would free the same blocks.
struct Arena {
    std::vector<char*> blocks;
    /// Allocates `n` blocks. A failed allocation is not reported, and leaves a null pointer in `blocks`.
    explicit Arena(size_t n) {
        for (size_t i = 0; i < n; ++i) blocks.push_back(alignedBlock());
    }
    ~Arena() { for (char* b : blocks) freeBlock(b); }
};

/// Fails the test if `los` finds its own records inconsistent (`LargeObjectSpace::validate`), after printing the reason
/// to stderr.
void assertValid(const LargeObjectSpace& los) {
    const char* why = nullptr;
    if (!los.validate(&why)) {
        std::fprintf(stderr, "LOS validate: %s\n", why);
        TEST_ASSERT(false);
    }
}

}  // namespace

/// Frees the middle one of three 64 KiB neighbours, then the first, then the last.
///
/// The last free has free space on both sides, and the whole block must then be one run. That is the only check in this
/// test that runs were joined: until then the longest run is the 320 KiB after the three objects, whether or not the
/// first two frees were joined.
Testing::TestCase testLosCoalescesBothNeighbours(
    "LOS: freeing coalesces with both neighbours", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(1);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    TEST_ASSERT(los.granuleBytes() == KiB && los.granulesPerBlock() == 512);
    los.addBlock(0, a.blocks[0], true);
    uint32_t id = 99;
    void* x = los.tryAllocate(64 * KiB, true, &id);
    void* y = los.tryAllocate(64 * KiB, true, &id);
    void* z = los.tryAllocate(64 * KiB, true, &id);
    TEST_ASSERT(x && y && z && id == 0);
    TEST_ASSERT(los.largestFree(0) == 512 - 192);
    TEST_ASSERT(!los.free(0, y, 64 * KiB));
    assertValid(los);
    TEST_ASSERT(!los.free(0, x, 64 * KiB));
    TEST_ASSERT(los.largestFree(0) == 512 - 192);
    TEST_ASSERT(los.free(0, z, 64 * KiB));
    TEST_ASSERT(los.largestFree(0) == 512);
    TEST_ASSERT(los.usedGranules(0) == 0);
    assertValid(los);
});

/// Fills a block with eight 64 KiB objects, checks that a further 1 KiB is refused, and opens a hole of 64 KiB and one
/// of 128 KiB. A 60 KiB object must go into the smaller hole. Once that is freed, so must a 64 KiB object. The smaller
/// hole is also the first in the block, so a first-fit search would pass too.
Testing::TestCase testLosBestFitAndExactReuse(
    "LOS: best fit picks the smallest hole; a freed chunk is reused exactly", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(1);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    los.addBlock(0, a.blocks[0], true);
    uint32_t id;
    std::vector<void*> v;
    for (int i = 0; i < 8; ++i) v.push_back(los.tryAllocate(64 * KiB, true, &id));
    TEST_ASSERT(los.largestFree(0) == 0);
    TEST_ASSERT(los.tryAllocate(KiB, true, &id) == nullptr);
    los.free(0, v[1], 64 * KiB);
    los.free(0, v[4], 64 * KiB);
    los.free(0, v[5], 64 * KiB);   // Joins the hole at `v[4]`: 128 KiB.
    void* p = los.tryAllocate(60 * KiB, true, &id);
    TEST_ASSERT(p == v[1]);
    los.free(0, p, 60 * KiB);
    void* q = los.tryAllocate(64 * KiB, true, &id);
    TEST_ASSERT(q == v[1]);
    assertValid(los);
});

/// Allocates 9 KiB, which is not a multiple of the page size, and then 64 KiB, which is. The first goes at the start of
/// the block and the second at 12 KiB, the first page boundary after it. Only the second counts as an aligned
/// allocation.
Testing::TestCase testLosPageAlignsPageMultiples(
    "LOS: page-multiple sizes are placed page-aligned", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(1);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    los.addBlock(0, a.blocks[0], true);
    uint32_t id;
    void* odd = los.tryAllocate(9 * KiB, true, &id);
    TEST_ASSERT(odd == a.blocks[0]);
    void* aligned = los.tryAllocate(64 * KiB, true, &id);
    TEST_ASSERT(aligned != nullptr);
    TEST_ASSERT(reinterpret_cast<uintptr_t>(aligned) % kPage == 0);
    TEST_ASSERT(static_cast<char*>(aligned) - a.blocks[0] == 12 * KiB);
    TEST_ASSERT(los.stats().aligned_allocs == 1);
    assertValid(los);
});

/// Checks that an object request is refused while only a raw block is registered. With one block of each pool, a
/// request in each must get the block of its own pool. A request for 1 KiB more than a block is refused.
Testing::TestCase testLosPoolsNeverShareABlock(
    "LOS: raw and object pools never share a block", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(2);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    los.addBlock(0, a.blocks[0], true);
    uint32_t id = 99;
    TEST_ASSERT(los.tryAllocate(16 * KiB, false, &id) == nullptr);
    los.addBlock(1, a.blocks[1], false);
    void* o = los.tryAllocate(16 * KiB, false, &id);
    TEST_ASSERT(o == a.blocks[1] && id == 1 && !los.isRaw(1));
    void* r = los.tryAllocate(16 * KiB, true, &id);
    TEST_ASSERT(r == a.blocks[0] && id == 0 && los.isRaw(0));
    TEST_ASSERT(los.tryAllocate(kBlock + KiB, true, &id) == nullptr);
    assertValid(los);
});

/// Allocates one object with three blocks registered. `emptyBlocks` must then list two blocks, neither of them the one
/// in use. Both are removed, and freeing the object must report the remaining block empty.
Testing::TestCase testLosEmptyBlocksAndRemoval(
    "LOS: empty blocks are reported and can be removed", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(3);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    for (uint32_t i = 0; i < 3; ++i) los.addBlock(i, a.blocks[i], false);
    uint32_t id;
    void* p = los.tryAllocate(300 * KiB, false, &id);
    TEST_ASSERT(p != nullptr);
    const uint32_t used = id;
    auto empty = los.emptyBlocks();
    TEST_ASSERT(empty.size() == 2);
    for (uint32_t e : empty) {
        TEST_ASSERT(e != used);
        los.removeBlock(e);
    }
    TEST_ASSERT(los.blockCount() == 1);
    TEST_ASSERT(los.free(used, p, 300 * KiB));
    assertValid(los);
});

/// Runs 20,000 random allocations and frees, from a fixed seed, over three blocks of each pool.
///
/// A step allocates with probability 55%, or always when nothing is live, and otherwise frees a random live object. An
/// allocation is in a random pool and has one of eight sizes, from 8 KiB plus 8 bytes to 256 KiB. Each new object must
/// be in a block of the pool asked for, and its granules must not overlap those of a live object, which a map kept by
/// the test records. A refused allocation is skipped, and nothing checks that there was no room for it. `validate` runs
/// after the first step and every 97th from there, unless that step's allocation was refused, and again before and
/// after the last objects are freed. After everything is freed, all six blocks must be empty.
Testing::TestCase testLosRandomChurnMatchesShadow(
    "LOS: random churn keeps bitmap, bins and a shadow model in agreement", []() { G1SyntheticHeapScope g1Synthetic;
    Arena a(6);
    LargeObjectSpace los;
    los.init(kBlock, kPage);
    for (uint32_t i = 0; i < 6; ++i) los.addBlock(i, a.blocks[i], (i & 1) != 0);
    std::mt19937_64 rng(20261009);
    struct Obj { void* p; size_t bytes; uint32_t id; bool raw; };
    std::vector<Obj> live;
    std::map<char*, char*> shadow;   // The end of each live object's granules, by its start.
    for (int op = 0; op < 20000; ++op) {
        const bool doAlloc = live.empty() || (rng() % 100) < 55;
        if (doAlloc) {
            static const size_t sizes[] = {8 * KiB + 8, 12 * KiB, 16 * KiB, 64 * KiB,
                                           64 * KiB + 8, 100 * KiB, 256 * KiB, 9 * KiB};
            const size_t bytes = sizes[rng() % 8];
            const bool raw = (rng() & 1) != 0;
            uint32_t id = 0;
            void* p = los.tryAllocate(bytes, raw, &id);
            if (!p) continue;
            TEST_ASSERT(los.isRaw(id) == raw);
            char* s = static_cast<char*>(p);
            char* e = s + los.granulesFor(bytes) * los.granuleBytes();
            auto it = shadow.lower_bound(s);
            if (it != shadow.end()) TEST_ASSERT(it->first >= e);
            if (it != shadow.begin()) TEST_ASSERT(std::prev(it)->second <= s);
            shadow[s] = e;
            live.push_back({p, bytes, id, raw});
        } else {
            const size_t k = rng() % live.size();
            Obj o = live[k];
            live[k] = live.back();
            live.pop_back();
            shadow.erase(static_cast<char*>(o.p));
            los.free(o.id, o.p, o.bytes);
        }
        if (op % 97 == 0) assertValid(los);
    }
    assertValid(los);
    for (const Obj& o : live) los.free(o.id, o.p, o.bytes);
    TEST_ASSERT(los.emptyBlocks().size() == 6);
    assertValid(los);
});

namespace {

/// Returns the configuration of the heap the last four tests use: blocks of 512 KiB, a nursery that cannot grow, and a
/// setting that makes `Allocator::allocate` place a large object that may hold pointers as a YLOS, whatever its size.
HeapConfig losHeapConfig() {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 512 * 1024;
    cfg.nursery_block_count = 4;
    // The address space each heap's nursery needs grows with this limit. With the default limit it would not fit in the
    // nursery's share of 256 MiB, and the configuration would be rejected.
    cfg.nursery_max_block_count = 4;
    cfg.initial_old_gen_size = 2 * 1024 * 1024;
    cfg.max_heap_size = 256ULL * 1024 * 1024;
    cfg.large_ptr_nursery_divisor = 0;
    cfg.validate();
    return cfg;
}

/// Returns the old generation of the calling thread's heap in `a`, which must have one. The reference is valid until
/// that heap is destroyed, for example by `Allocator::reset` or `Allocator::cleanupThread`.
OldGenSpace& losOldGen(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a)->getOldGen(); }

/// Returns whether `p` lies in a block of the large-object space of the calling thread's heap in `a`.
bool inLos(Allocator& a, const void* p) {
    OldGenSpace& og = losOldGen(a);
    const BlockId b = OldGenSpaceTestAccess::blockIdFor(og, p);
    return b.valid() && og.isLosBlock(b);
}

}  // namespace

/// Allocates a large object of each of four kinds and checks that it lies in a block of the large-object space.
///
/// After a minor and a major collection, the Bytes body and the YLOS are checked again, and the space's own `validate`
/// must pass. The String body is not checked again. The pinned object is not rooted, and so is not looked at again. The
/// pool each one is in is not checked.
Testing::TestCase testLosPlacementOfEveryLargeKind(
    "LOS: split bodies, YLOS and pinned large objects all live in LOS blocks", []() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(losHeapConfig());
    OldGenSpace& og = losOldGen(a);
    // A split Bytes body.
    HPointer bytes = a.allocLargeByteBuffer(nullptr, 64 * KiB);
    a.getRootSet().addRoot(&bytes);
    auto* lh = static_cast<LargeByteHeader*>(a.resolve(bytes));
    TEST_ASSERT(lh->header.tag == Tag_LargeByteHeader);
    TEST_ASSERT(inLos(a, largeBodyAddr(lh)));
    // A split String body.
    HPointer str = alloc::allocString(std::u16string(20000, u'q'));
    a.getRootSet().addRoot(&str);
    auto* sh = static_cast<LargeStringHeader*>(a.resolve(str));
    TEST_ASSERT(sh->header.tag == Tag_LargeStringHeader);
    TEST_ASSERT(inLos(a, largeBodyAddr(sh)));
    // A YLOS: an array of 3,000 boxed elements.
    HPointer arr = alloc::arrayFromPointers(std::vector<HPointer>(3000, alloc::listNil()));
    a.getRootSet().addRoot(&arr);
    void* ylos = a.resolve(arr);
    TEST_ASSERT(og.isYoungLarge(ylos));
    TEST_ASSERT(inLos(a, ylos));
    // A Bytes object that is not split: `allocate` keeps the header and the contents together, pinned.
    void* pinned = a.allocate(40 * KiB, Tag_ByteBuffer);
    TEST_ASSERT(pinned != nullptr && inLos(a, pinned));
    a.minorGC();
    a.majorGC();
    TEST_ASSERT(inLos(a, largeBodyAddr(static_cast<LargeByteHeader*>(a.resolve(bytes)))));
    TEST_ASSERT(inLos(a, a.resolve(arr)));
    const char* why = nullptr;
    TEST_ASSERT(og.largeObjectSpace().validate(&why));
    a.getRootSet().removeRoot(&arr);
    a.getRootSet().removeRoot(&str);
    a.getRootSet().removeRoot(&bytes);
});

/// Allocates 16,384 Bytes of 64 KiB, 1 GiB in all, and keeps none of them.
///
/// At most 64 blocks, 32 MiB, may remain in the large-object space, so most of the dead bodies must have been freed.
/// Every body must have been allocated in that space, and those not yet freed must be no more than the remaining blocks
/// can hold. The block count and the granule size are printed to stderr.
Testing::TestCase testLosChunkChurnReusesBlocks(
    "LOS: 1 GiB of dropped 64 KiB chunks stays within a few LOS blocks", []() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(losHeapConfig());
    OldGenSpace& og = losOldGen(a);
    for (size_t i = 0; i < 16384; ++i) {
        alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(64 * KiB);
        bb.bytes[0] = static_cast<u8>(i);
    }
    // Bodies allocated outside the nursery make minor collections due, and those free the dead bodies. While a mark
    // cycle runs, the frees are put off until it ends, so the bound is generous.
    const size_t blocks = og.largeObjectSpace().blockCount();
    std::fprintf(stderr, "  LOS blocks after 1 GiB of churn: %zu (granule %zu B)\n", blocks,
                 og.largeObjectSpace().granuleBytes());
    TEST_ASSERT(blocks <= 64);
    // A body has no header, so eight of 64 KiB fill a block of 512 KiB.
    const auto& st = og.largeObjectSpace().stats();
    TEST_ASSERT(st.allocs >= 16384);
    TEST_ASSERT(st.allocs - st.frees <= blocks * 8);
    const char* why = nullptr;
    TEST_ASSERT(og.largeObjectSpace().validate(&why));
});

/// Checks that a split String and a split Bytes survive collections when their first body byte looks like the tag of a
/// forwarded object.
///
/// A body has no header, so code that resolved one as an object would read its contents as a header, and here would
/// take them for a forwarding pointer and follow it. After each of three rounds of a minor and a major collection, both
/// values must still be split and must have the same contents. Reading through a slice of the Bytes and upper-casing
/// the String are also tried, of which the slice's length and first two bytes and the result's second unit are checked.
Testing::TestCase testLosHeaderlessForwardingHazard(
    "LOS: header-less bodies whose first byte reads as Tag_Forward survive minors and majors", []() { G1SyntheticHeapScope g1Synthetic;
    // A header's tag is the low 5 bits of its first byte. They are 28 in both 0x5C, the backslash, and 0x1C.
    static_assert(Tag_Forward == 28, "the hazard needs Tag_Forward == 28");
    auto& a = initAllocator(losHeapConfig());
    std::u16string zs(20000, u'y');
    zs[0] = u'\\';
    zs[1] = u'z';
    HPointer s = alloc::allocString(zs);
    a.getRootSet().addRoot(&s);
    std::vector<u8> zb(70000, 0x77);
    zb[0] = 0x1C;
    zb[1] = 0x3C;
    HPointer b = alloc::allocByteBuffer(zb.data(), zb.size());
    a.getRootSet().addRoot(&b);
    for (int round = 0; round < 3; ++round) {
        a.minorGC();
        a.majorGC();
        void* so = a.resolve(s);
        TEST_ASSERT(getHeader(so)->tag == Tag_LargeStringHeader);
        TEST_ASSERT(StringOps::toStdU16String(so) == zs);
        TEST_ASSERT(StringOps::charAt(so, 0) == u'\\');
        void* bo = a.resolve(b);
        TEST_ASSERT(getHeader(bo)->tag == Tag_LargeByteHeader);
        const alloc::ByteBufferView v = alloc::byteBufferView(bo);
        TEST_ASSERT(v.length == zb.size());
        TEST_ASSERT(std::memcmp(v.data, zb.data(), zb.size()) == 0);
        HPointer sl = alloc::makeByteBufferSlice(b, 0, 64);
        const alloc::ByteBufferView sv = alloc::byteBufferView(a.resolve(sl));
        TEST_ASSERT(sv.length == 64 && sv.data[0] == 0x1C && sv.data[1] == 0x3C);
        HPointer up = StringOps::toUpper(a.resolve(s));
        TEST_ASSERT(StringOps::charAt(a.resolve(up), 1) == u'Z');
    }
    a.getRootSet().removeRoot(&b);
    a.getRootSet().removeRoot(&s);
});

/// Checks that a 64 KiB Bytes body is in the raw pool, starts at a multiple of 4 KiB, and occupies exactly 64 KiB of
/// granules in its block. After a minor collection the unrooted body must have been freed, and the next 64 KiB body
/// must get the same address.
Testing::TestCase testLosHeaderless64KiBChunkIsExact(
    "LOS: a 64 KiB Bytes body occupies exactly 64 page-aligned granules and is reused exactly", []() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(losHeapConfig());
    OldGenSpace& og = losOldGen(a);
    HPointer x = a.allocLargeByteBuffer(nullptr, 64 * KiB);
    void* body = largeBodyAddr(static_cast<LargeByteHeader*>(a.resolve(x)));
    TEST_ASSERT(og.isRawBody(body));
    TEST_ASSERT(reinterpret_cast<uintptr_t>(body) % 4096 == 0);
    const BlockId bid = OldGenSpaceTestAccess::blockIdFor(og, body);
    TEST_ASSERT(og.largeObjectSpace().usedGranules(bid.v) == 64 * KiB / og.largeObjectSpace().granuleBytes());
    x = alloc::listNil();
    a.minorGC();
    TEST_ASSERT(og.largeObjectSpace().usedGranules(bid.v) == 0);
    HPointer y = a.allocLargeByteBuffer(nullptr, 64 * KiB);
    TEST_ASSERT(largeBodyAddr(static_cast<LargeByteHeader*>(a.resolve(y))) == body);
});
