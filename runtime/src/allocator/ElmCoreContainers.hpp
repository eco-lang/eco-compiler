//===- ElmCoreContainers.hpp - Building elm/core Arrays and Dicts in C++ ---===//
//
// Helpers that build elm/core's Array and Dict in the heap shapes elm/core's own functions read, and that
// order comparable values as Elm's `compare` does, for runtime code that builds typed values (the Dynamic
// builder, DynamicBuilder.hpp). Every builder here roots what it holds with one record (RootedSlots.hpp),
// never one per element or per level.
//
//   - `buildElmArray`: `Array_elm_builtin length startShift tree tail`, the shape `Array.fromList` gives.
//     (The Json kernel has its own copy, `buildElmArrayFromElements` in elm-kernel-cpp JsonExports.cpp,
//     which can switch to this one when that file is next rewritten.)
//   - `dictFromSorted`: a balanced red-black tree from entries sorted by key.
//   - `compareComparable`: Elm's `compare` on Int, Float, Char, String, and Lists and tuples of them, read
//     by type (TypeGraph.hpp), without allocating.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_ELM_CORE_CONTAINERS_H
#define ECO_ELM_CORE_CONTAINERS_H

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "RootedSlots.hpp"
#include "RuntimeExports.h"
#include "StringOps.hpp"
#include "TypeGraph.hpp"

#include <algorithm>
#include <cstring>

namespace Elm {
namespace alloc {

/// The constructor tag of an elm/core Dict node (`RBNode_elm_builtin`), reserved (Heap.hpp).
constexpr u16 kDictNodeCtor = 0xFFFF;
/// `RBEmpty_elm_builtin`, the empty Dict: the null-cons word of declaration index 1 (HEAP_044).
inline HPointer dictEmpty() { return hpFromBits(nullConsWordFor(1)); }
/// The colours of a Dict node: `Red` and `Black`, declaration indices 0 and 1 of `NColor`.
inline Unboxable dictColour(bool red) {
    Unboxable u;
    u.p = hpFromBits(nullConsWordFor(red ? 0 : 1));
    return u;
}

/// Returns a new JsArray of the `count` elements of `elems` from `start`, all of slot kind `kind`. The boxed
/// elements are read after the allocation, from `elems`, which roots them. A GC point.
inline HPointer jsArrayOfElems(const RootedElems& elems, size_t start, size_t count, u8 kind) {
    HPointer jsArr = allocArray(count);
    void* arrObj = Allocator::resolveFast(jsArr);
    for (size_t i = 0; i < count; ++i) {
        assert(elems.kind(start + i) == kind && "jsArrayOfElems: elements of mixed kinds");
        if (kind == 0) {
            arrayPush(arrObj, elems.get(start + i), true);
        } else {
            arrayPushKind(arrObj, elems.get(start + i), kind);
        }
    }
    return jsArr;
}

/// Returns a new JsArray of the `count` boxed values of `slots` from `start`. A GC point.
inline HPointer jsArrayOfSlots(const RootedSlots& slots, size_t start, size_t count) {
    HPointer jsArr = allocArray(count);
    void* arrObj = Allocator::resolveFast(jsArr);
    for (size_t i = 0; i < count; ++i) {
        Unboxable u;
        u.p = slots[start + i];
        arrayPush(arrObj, u, true);
    }
    return jsArr;
}

/// Returns a new elm/core Array holding `elements` in order, all of slot kind `elemKind` (G1: Ints, Floats
/// and Chars raw, HEAP_046), in the shape elm/core's `Array.fromList` gives them: the tail holds the last
/// `len % 32` elements; every full run of 32 before it is a `Leaf` (ctor 1); while more than 32 nodes remain
/// at a level they are grouped 32 at a time into `SubTree` nodes (ctor 0); the top is a JsArray of at most
/// 32 nodes; `startShift` is `max 5 (5 * floor (log32 (treeLen - 1)))`. A GC point.
inline HPointer buildElmArray(const RootedElems& elements, u8 elemKind) {
    constexpr size_t kBranch = 32;
    const size_t len = elements.size();
    const size_t tailLen = len % kBranch;
    const size_t tailStart = len - tailLen;
    const size_t numLeaves = tailStart / kBranch;

    // One rooted buffer for everything built: the tail at 0, then each level's nodes in turn.
    RootedSlots nodes(2 + numLeaves * 2);
    nodes.push(jsArrayOfElems(elements, tailStart, tailLen, elemKind));

    size_t levelStart = nodes.size();
    for (size_t k = 0; k < numLeaves; ++k) {
        HPointer leafArr = jsArrayOfElems(elements, k * kBranch, kBranch, elemKind);
        nodes.push(custom1(/*Leaf*/ 1, Unboxable{.p = leafArr}, 0));
    }
    size_t levelEnd = nodes.size();
    while (levelEnd - levelStart > kBranch) {
        const size_t below = levelEnd - levelStart;
        const size_t groups = (below + kBranch - 1) / kBranch;
        for (size_t g = 0; g < groups; ++g) {
            const size_t start = levelStart + g * kBranch;
            const size_t count = std::min(kBranch, levelEnd - start);
            HPointer sub = jsArrayOfSlots(nodes, start, count);
            nodes.push(custom1(/*SubTree*/ 0, Unboxable{.p = sub}, 0));
        }
        levelStart = levelEnd;
        levelEnd = nodes.size();
    }
    nodes.push(jsArrayOfSlots(nodes, levelStart, levelEnd - levelStart));
    const size_t treeAt = nodes.size() - 1;

    size_t startShift = 5;
    if (numLeaves > 0) {
        size_t v = numLeaves * kBranch - 1;  // treeLen - 1
        size_t depth = 0;
        while (v >= kBranch) {
            v /= kBranch;
            ++depth;
        }
        startShift = std::max<size_t>(5, 5 * depth);
    }
    std::vector<Unboxable> values(4);
    values[0].i = static_cast<i64>(len);
    values[1].i = static_cast<i64>(startShift);
    values[2].p = nodes[treeAt];
    values[3].p = nodes[0];
    // `custom` roots its boxed values across its one allocation.
    return custom(/*Array_elm_builtin*/ 0, values, std::vector<u8>{1, 1, 0, 0});
}

namespace detail {

// Builds the subtree of entries [lo, hi) of `kv` (key at 2i, value at 2i+1) at depth `depth`, pushing it onto
// `scratch`. Nodes at `redDepth` are Red, all others Black.
inline void dictBuild(const RootedElems& kv, size_t base, size_t lo, size_t hi, unsigned depth, unsigned redDepth,
                      RootedSlots& scratch) {
    if (lo >= hi) {
        scratch.push(dictEmpty());
        return;
    }
    const size_t mid = lo + (hi - lo) / 2;
    dictBuild(kv, base, lo, mid, depth + 1, redDepth, scratch);
    dictBuild(kv, base, mid + 1, hi, depth + 1, redDepth, scratch);
    const size_t top = scratch.size();
    std::vector<Unboxable> values(5);
    values[0] = dictColour(depth == redDepth);
    values[1] = kv.get(base + 2 * mid);
    values[2] = kv.get(base + 2 * mid + 1);
    values[3].p = scratch[top - 2];
    values[4].p = scratch[top - 1];
    std::vector<u8> kinds{0, kv.kind(base + 2 * mid), kv.kind(base + 2 * mid + 1), 0, 0};
    HPointer node = custom(kDictNodeCtor, values, kinds);
    scratch.truncate(top - 2);
    scratch.push(node);
}

}  // namespace detail

/// Returns a new elm/core Dict of the `n` entries of `kv` from element `base` (key, value, key, value, ...),
/// which must be sorted by key with no two keys equal: a balanced red-black tree whose deepest level is Red
/// when the tree is not perfect, every other node Black, so every path has the same number of Black nodes
/// and no Red node has a Red child. A GC point.
inline HPointer dictFromSorted(const RootedElems& kv, size_t base, size_t n) {
    if (n == 0) return dictEmpty();
    unsigned maxDepth = 0;
    while ((size_t{2} << maxDepth) <= n) ++maxDepth;  // floor(log2 n)
    const bool perfect = ((size_t{2} << maxDepth) - 1) == n;
    const unsigned redDepth = (perfect || maxDepth == 0) ? ~0u : maxDepth;
    RootedSlots scratch(2 * maxDepth + 4);
    detail::dictBuild(kv, base, 0, n, 0, redDepth, scratch);
    return scratch[0];
}

/// Returns -1, 0 or 1 as `a` (slot kind `ka`) is below, equal to or above `b` (slot kind `kb`) under Elm's
/// `compare`, both of the comparable type `typeId`: Int and Char by value, Float by `compareFloat`'s total
/// order (NaN equal to NaN and above every number, -0 equal to +0), String by UTF-16 units, Lists element by
/// element (a prefix below the longer list), tuples slot by slot. Reads boxed and raw values alike. Does not
/// allocate.
int compareComparable(Unboxable a, u8 ka, Unboxable b, u8 kb, uint32_t typeId);

}  // namespace alloc
}  // namespace Elm

#endif  // ECO_ELM_CORE_CONTAINERS_H
