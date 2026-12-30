// An Elm list has two kinds of node, and code that handles only one of them can lose or reorder elements without any
// other sign. These tests build lists that use the second kind and check that reading them gives the right elements.
//
// The nodes are the list cell (`Cons`), which holds one element, and the chunk view (`ConsChunk`), which stands for a
// run of elements in a separate block, its backing (`ListBacking`). Both kinds may occur in one list, whose nodes are
// linked through `Cons::tail` and `ConsChunk::next`. When the list builders make chunks, they keep each backing below
// the large-object threshold, so a long run becomes a chain of views, each with a backing of its own.
//
// Each property resets the heap at the start of every case, with the configuration that `initAllocator` uses by
// default. A generated vector is seldom longer than the size limit that the test runner gives RapidCheck, 50 by
// default, so a default run is not expected to reach the longest chunks that the 64-element properties allow. Elements
// are Ints. Most lists hold them raw (slot kind 1); the boxed chunk test and the heap reset test hold references to
// `ElmInt` objects (slot kind 0) instead. Compiled Elm code never does that, and `ECO_HEAP_VALIDATE` builds would
// reject it but for the `G1SyntheticHeapScope` that every test opens. The three over-capacity properties generate
// nothing, so every case of them is the same. They set the global `eco_g_list_chunks`, without which the list builders
// make only cells, and restore it only if they pass.
//
// What the tests establish:
//
// - Chunk cursor: `ListCursor` gives the elements of one chunk in order.
// - Mixed spine: it gives them in order when cells come before the chunk.
// - Multi-chunk spine: it goes on from one view to the next.
// - Boxed chunk and unboxed chunk: the elements of a rooted chunk are the same after three minor collections.
// - Over-cap chain: `listFromUnboxables` splits a long list into views with the right `len`, each with a backing below
//   the large-object threshold, and the elements are in order.
// - Over-cap reversed: a long list built with `reversed` set, and one built by `eco_scratch_finish` from the same
//   elements, both hold them in reverse order.
// - Heap reset: elements pushed on the list scratch stack after a heap reset survive collections.
// - Backward cursor: `ListOps::foldr` visits cells and chunks from the last element to the first.
//
// Among what is not tested: a view that starts part-way into its backing, Float and Char elements, lists that mix slot
// kinds, a major collection, whether the collected chunks reach the old generation, and a collection that runs while a
// chain is built or folded.

#include "ChunkedListTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/ListOps.hpp"
#include "TestHelpers.hpp"
#include <rapidcheck.h>
#include <vector>

using namespace Elm;

namespace {

/// Returns a list of the raw Ints in `vals`, in order, made of one chunk view over one backing. `vals` must not be
/// empty, because a view stands for a non-empty list. May collect.
HPointer chunkOfInts(const std::vector<i64>& vals) {
    HPointer backing = alloc::listBacking(static_cast<u32>(vals.size()), 1);
    ListBacking* lb = static_cast<ListBacking*>(
        Allocator::instance().resolve(backing));
    for (size_t i = 0; i < vals.size(); i++) lb->elems[i].i = vals[i];
    return alloc::consChunkView(backing, 0, static_cast<u32>(vals.size()),
                                alloc::listNil(), 1);
}

/// Returns the elements of `list` in the order `ListCursor` gives them. Fails the property if one is not a raw Int
/// (slot kind 1), so call it only inside a property.
std::vector<i64> intsOf(HPointer list) {
    std::vector<i64> out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        RC_ASSERT(c.currentKind() == 1u);
        out.push_back(c.current().i);
    }
    return out;
}

} // namespace

/// Checks that `ListCursor` gives back 1 to 64 arbitrary Ints from one chunk, in order.
static void test_chunk_cursor_roundtrip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("cursor yields a chunk's elements in order", []() {
        initAllocator();
        auto vals = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 64; });
        HPointer list = chunkOfInts(vals);
        RC_ASSERT(intsOf(list) == vals);
    });
}

/// Checks that `ListCursor` gives the elements of 0 to 8 cells and then those of the chunk of 1 to 32 Ints that they
/// lead to, in order.
static void test_mixed_spine_cursor() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("cells consed onto a chunk iterate in order", []() {
        initAllocator();
        auto chunkVals = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 32; });
        auto cellVals = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return v.size() <= 8; });

        auto& rs = Allocator::instance().getRootSet();
        HPointer list = chunkOfInts(chunkVals);
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(&list, 1, 1);
        for (auto it = cellVals.rbegin(); it != cellVals.rend(); ++it) {
            list = alloc::cons(alloc::unboxedInt(*it), list, static_cast<u8>(1));
        }
        rs.restoreStackRangePoint(saved);

        std::vector<i64> expect = cellVals;
        expect.insert(expect.end(), chunkVals.begin(), chunkVals.end());
        RC_ASSERT(intsOf(list) == expect);
    });
}

/// Checks that `ListCursor` gives the elements of two linked chunks, each of 1 to 16 Ints, in order.
///
/// The property's description also names the rule for `len`, but no assertion reads `len` here. `test_over_cap_chain`
/// checks it, for chains that the runtime builds.
static void test_multi_chunk_spine() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("view chaining via next preserves order and len invariant", []() {
        initAllocator();
        auto a = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 16; });
        auto b = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 16; });

        auto& rs = Allocator::instance().getRootSet();
        HPointer second = chunkOfInts(b);
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(&second, 1, 1);
        HPointer backing = alloc::listBacking(static_cast<u32>(a.size()), 1);
        ListBacking* lb = static_cast<ListBacking*>(
            Allocator::instance().resolve(backing));
        for (size_t i = 0; i < a.size(); i++) lb->elems[i].i = a[i];
        // `len` is the length of the whole list, not only of this run.
        HPointer list = alloc::consChunkView(
            backing, 0, static_cast<u32>(a.size() + b.size()), second, 1);
        rs.restoreStackRangePoint(saved);

        std::vector<i64> expect = a;
        expect.insert(expect.end(), b.begin(), b.end());
        RC_ASSERT(intsOf(list) == expect);
    });
}

/// Checks that a rooted chunk of 1 to 32 references to `ElmInt`s still leads to the same values, in order, after three
/// minor collections.
///
/// Three is how many `promoteToOldGen` runs in the default configuration, but no assertion checks that anything was
/// promoted.
static void test_boxed_chunk_gc_survival() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("boxed-element chunks survive minor GC and promotion", []() {
        auto& alloc_ = initAllocator();
        auto vals = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 32; });

        auto& rs = alloc_.getRootSet();
        HPointer backing = alloc::listBacking(static_cast<u32>(vals.size()), 0);
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(&backing, 1, 1);
        for (size_t i = 0; i < vals.size(); i++) {
            // `allocInt` may collect, so the backing is rooted and its address looked up again each time. It is not
            // made a builder, as `listBacking` asks of code that fills one after a GC point. These few objects do not
            // fill the default nursery, so no collection is expected here.
            HPointer boxed = alloc::allocInt(vals[i]);
            ListBacking* lb = static_cast<ListBacking*>(
                Allocator::instance().resolve(backing));
            lb->elems[i].p = boxed;
        }
        HPointer list = alloc::consChunkView(
            backing, 0, static_cast<u32>(vals.size()), alloc::listNil(), 0);
        rs.restoreStackRangePoint(saved);

        saved = rs.stackRangePoint();
        rs.pushStackRootRange(&list, 1, 1);
        for (u32 i = 0; i <= PROMOTION_AGE + 1; i++) {
            allocateGarbageInts(alloc_, 32);
            alloc_.minorGC();
        }
        std::vector<i64> got;
        for (alloc::ListCursor c(list); !c.done(); c.next()) {
            RC_ASSERT(c.currentKind() == 0u);
            ElmInt* n = static_cast<ElmInt*>(
                Allocator::instance().resolve(c.current().p));
            RC_ASSERT(n != nullptr);
            got.push_back(n->value);
        }
        rs.restoreStackRangePoint(saved);
        RC_ASSERT(got == vals);
    });
}

/// Checks that a rooted chunk of 1 to 64 raw Ints has the same elements, in order, after three minor collections.
///
/// The description says "unscanned", but no assertion checks whether the collector reads the elements.
static void test_unboxed_chunk_gc_survival() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("unboxed-element chunks survive minor GC unscanned", []() {
        auto& alloc_ = initAllocator();
        auto vals = *rc::gen::suchThat(
            rc::gen::container<std::vector<i64>>(rc::gen::arbitrary<i64>()),
            [](const std::vector<i64>& v) { return !v.empty() && v.size() <= 64; });

        auto& rs = alloc_.getRootSet();
        HPointer list = chunkOfInts(vals);
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(&list, 1, 1);
        for (u32 i = 0; i <= PROMOTION_AGE + 1; i++) {
            allocateGarbageInts(alloc_, 32);
            alloc_.minorGC();
        }
        std::vector<i64> got = intsOf(list);
        rs.restoreStackRangePoint(saved);
        RC_ASSERT(got == vals);
    });
}

/// Checks the views that `listFromUnboxables` makes for a list too long for two backings.
///
/// Every node must be a chunk view whose `len` counts the elements from there to the end of the list, over a backing
/// smaller than the large-object threshold. The backings must hold exactly the list's elements, the last view must be
/// followed by `[]`, and `ListCursor` must give the elements in order.
static void test_over_cap_chain() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("over-cap batches build multi-backing chains (§6 L2)", []() {
        initAllocator();
        bool savedFlag = eco_g_list_chunks;
        eco_g_list_chunks = true;

        // Two full backings and part of a third.
        u32 maxElems = alloc::listBackingMaxElems();
        u32 n = maxElems * 2 + maxElems / 3 + 1;
        std::vector<std::pair<Unboxable, u8>> elems(n);
        for (u32 i = 0; i < n; i++) {
            elems[i].first.i = static_cast<i64>(i) * 7 - 3;
            elems[i].second = static_cast<u8>(1);  // Int slot kind
        }
        HPointer list = alloc::listFromUnboxables(elems);

        RC_ASSERT(alloc::listLogicalLen(list) == n);
        auto& allocator = Allocator::instance();
        u32 seen = 0;
        HPointer v = list;
        while (seen < n) {
            ConsChunk* cv = static_cast<ConsChunk*>(allocator.resolve(v));
            RC_ASSERT(getHeader(cv)->tag == Tag_ConsChunk);
            RC_ASSERT(cv->len == n - seen);
            ListBacking* lb = static_cast<ListBacking*>(
                allocator.resolve(cv->backing));
            RC_ASSERT(sizeof(ListBacking) +
                          lb->header.size * sizeof(Unboxable) <
                      allocator.getLargeObjectThreshold());
            seen += lb->header.size;
            v = cv->next;
        }
        RC_ASSERT(seen == n);
        RC_ASSERT(alloc::isNil(v));

        std::vector<i64> got = intsOf(list);
        for (u32 i = 0; i < n; i++) {
            RC_ASSERT(got[i] == static_cast<i64>(i) * 7 - 3);
        }
        eco_g_list_chunks = savedFlag;
    });
}

/// Checks that a list too long for one backing comes out reversed from `listFromUnboxables` with `reversed` set, and
/// from `eco_scratch_finish` after the same elements are pushed on the list scratch stack. The recorded length of the
/// first list is checked too.
///
/// Only the elements are compared. That either list is made of chunks is not checked.
static void test_over_cap_reversed_and_scratch() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("reversed chain fills and scratch finish agree (§6 L2)", []() {
        initAllocator();
        bool savedFlag = eco_g_list_chunks;
        eco_g_list_chunks = true;

        u32 n = alloc::listBackingMaxElems() + 17;
        std::vector<std::pair<Unboxable, u8>> elems(n);
        for (u32 i = 0; i < n; i++) {
            elems[i].first.i = static_cast<i64>(i);
            elems[i].second = static_cast<u8>(1);  // Int slot kind
        }
        HPointer rev =
            alloc::listFromUnboxables(elems, alloc::listNil(), true);
        RC_ASSERT(alloc::listLogicalLen(rev) == n);
        std::vector<i64> got = intsOf(rev);
        for (u32 i = 0; i < n; i++) {
            RC_ASSERT(got[i] == static_cast<i64>(n - 1 - i));
        }

        int64_t mark = eco_scratch_mark();
        for (u32 i = 0; i < n; i++) {
            eco_scratch_push_scalar(static_cast<uint64_t>(i), 1);
        }
        HPtr fin = eco_scratch_finish(mark, HPtr::fromBits(hpBits(alloc::listNil())), 1);
        std::vector<i64> got2 = intsOf(fin.toHPointer());
        RC_ASSERT(got2 == got);
        eco_g_list_chunks = savedFlag;
    });
}

/// Checks that references pushed on the list scratch stack after a heap reset are kept current by the collector.
///
/// The stack belongs to the thread and outlives the heap, but the root scanner that covers it is registered with the
/// heap's root set, which a reset destroys. If `eco_scratch_mark` did not register it again, entries pushed after the
/// reset would not be updated by a collection, and the finished list would hold stale references.
///
/// The test registers the scanner with one heap, resets, pushes references to 64 `ElmInt`s, collects twice, and checks
/// the kind, the object's tag and the value of every element of the finished list, and their number.
static void test_scratch_survives_heap_reset() { G1SyntheticHeapScope g1Synthetic;
    auto& first = initAllocator();
    (void)first;
    int64_t m0 = eco_scratch_mark();
    eco_scratch_push_scalar(7, 1);
    (void)eco_scratch_finish(m0, HPtr::fromBits(hpBits(alloc::listNil())), 1);

    auto& alloc_ = initAllocator();
    const u32 n = 64;
    int64_t mark = eco_scratch_mark();
    for (u32 i = 0; i < n; i++) {
        HPointer v = alloc::allocInt(static_cast<i64>(i) + 1000);
        eco_scratch_push_boxed(HPtr::fromBits(hpBits(v)));
    }
    // A nursery may have two edens, the areas where objects are born, and use them in turn. After two minors,
    // allocation is back at the start of the one that held the entries' objects, whichever way it is set up. The -1s
    // then overwrite those objects, so that a stale entry shows up as a wrong value.
    alloc_.minorGC();
    alloc_.minorGC();
    for (u32 j = 0; j < 4 * n; j++) (void)alloc::allocInt(-1);
    HPtr fin = eco_scratch_finish(mark, HPtr::fromBits(hpBits(alloc::listNil())), 0);
    u32 i = 0;
    for (alloc::ListCursor c(fin.toHPointer()); !c.done(); c.next(), i++) {
        TEST_ASSERT(c.currentKind() == 0u);
        void* obj = alloc_.resolve(c.current().p);
        TEST_ASSERT(getHeader(obj)->tag == Tag_Int);
        TEST_ASSERT(static_cast<ElmInt*>(obj)->value == static_cast<i64>(n - 1 - i) + 1000);
    }
    TEST_ASSERT(i == n);
}

/// Checks that `ListOps::foldr` visits every element from last to first, over three cells followed by a chain of more
/// than one chunk.
///
/// The fold puts each element in front of the accumulator, so the result must equal the list. The fold function
/// allocates, but too little to fill the default nursery, so this does not show that the walk survives a collection.
static void test_backward_cursor_foldr() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("backward cursor folds mixed over-cap spines right-to-left",
              []() {
        initAllocator();
        bool savedFlag = eco_g_list_chunks;
        eco_g_list_chunks = true;

        u32 n = alloc::listBackingMaxElems() + 41;
        std::vector<std::pair<Unboxable, u8>> elems(n);
        for (u32 i = 0; i < n; i++) {
            elems[i].first.i = static_cast<i64>(i);
            elems[i].second = static_cast<u8>(1);  // Int slot kind
        }
        HPointer list = alloc::listFromUnboxables(elems);
        for (i64 v = -1; v >= -3; v--) {
            Unboxable u;
            u.i = v;
            list = alloc::cons(u, list, static_cast<u8>(1));
        }

        Unboxable nilAcc;
        nilAcc.p = alloc::listNil();
        Unboxable rebuilt = Elm::ListOps::foldr(
            [](Unboxable v, bool, Unboxable acc) {
                Unboxable out;
                out.p = alloc::cons(v, acc.p, static_cast<u8>(1));
                return out;
            },
            nilAcc, list);

        std::vector<i64> got = intsOf(rebuilt.p);
        RC_ASSERT(got.size() == n + 3);
        for (size_t i = 0; i < got.size(); i++) {
            RC_ASSERT(got[i] == static_cast<i64>(i) - 3);
        }
        eco_g_list_chunks = savedFlag;
    });
}

void registerChunkedListTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("Scratch stack survives a heap reset",
                                test_scratch_survives_heap_reset));
    suite.add(Testing::TestCase("Backward-cursor foldr over mixed spine",
                                test_backward_cursor_foldr));
    suite.add(Testing::TestCase("Over-cap chunk chain structure",
                                test_over_cap_chain));
    suite.add(Testing::TestCase("Over-cap reversed + scratch finish",
                                test_over_cap_reversed_and_scratch));
    suite.add(Testing::TestCase("Chunk cursor round-trip",
                                test_chunk_cursor_roundtrip));
    suite.add(Testing::TestCase("Mixed cell+chunk spine cursor",
                                test_mixed_spine_cursor));
    suite.add(Testing::TestCase("Multi-chunk spine via next",
                                test_multi_chunk_spine));
    suite.add(Testing::TestCase("Boxed chunk GC survival + promotion",
                                test_boxed_chunk_gc_survival));
    suite.add(Testing::TestCase("Unboxed chunk GC survival",
                                test_unboxed_chunk_gc_survival));
}
