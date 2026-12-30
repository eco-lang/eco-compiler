//===- ElmCoreContainers.hpp - Building elm/core Arrays and Dicts in C++ ---===//
//
// elm/core's Array and Dict are ordinary custom types written in Elm, and compiled elm/core code reads their
// constructors directly. C++ code that makes one must therefore build a tree that those functions can read. This
// component builds both from a flat sequence of elements, and compares keys so that a caller can put a Dict's entries
// in order first.
//
// An Array is `Array_elm_builtin length startShift tree tail`. The elements are kept in runs of 32, each a JsArray,
// the runtime's flat array object (`ElmArray`). The last `length % 32` elements are the tail. Each full run before
// them is a `Leaf` node, and the tree above the leaves has up to 32 nodes in each JsArray, the inner ones being
// `SubTree` nodes. For an element that is not in the tail, `startShift` is how far to shift its index right to get its
// position in the top JsArray.
//
// A Dict is a red-black tree of `RBNode_elm_builtin colour key value left right` nodes with `RBEmpty_elm_builtin` for
// an empty subtree. It is ordered by Elm's `compare`, and `compareComparable` gives that order for keys whose type is
// known only as an id in the program's type graph (`TypeGraph.hpp`).
//
// Elements come in a `RootedElems`, each with its slot kind: 0 for a boxed value, 1 for a raw Int, 2 for a raw Float
// and 3 for a raw Char. A function marked as a GC point may run a collection, which can move objects. It keeps its own
// intermediate values rooted, and its result is an unrooted word that may be stale after the next GC point.
//
// `SnapshotStore.cpp` builds the same two shapes outside the heap, and `JsonExports.cpp` in elm-kernel builds the same
// Array shape. `HttpExports.cpp` there builds a Dict of the same shape, but makes its deepest level Red even when that
// level is full, unless the Dict has only one entry. A change to a shape here must be made in those files too.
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

/// The constructor tag of a Dict node, `RBNode_elm_builtin`. The compiler gives that constructor this reserved tag in
/// place of its declaration index, so a node can be recognised without its type.
constexpr u16 kDictNodeCtor = 0xFFFF;
/// Returns the empty Dict, `RBEmpty_elm_builtin`. It is a constant with no heap object: the null-cons word of the
/// constructor's declaration index, 1.
inline HPointer dictEmpty() { return hpFromBits(nullConsWordFor(1)); }
/// Returns the colour field of a Dict node, `Red` if `red` is true and otherwise `Black`, as a boxed value (slot kind
/// 0). Each is a null-cons word, of declaration index 0 and 1.
inline Unboxable dictColour(bool red) {
    Unboxable u;
    u.p = hpFromBits(nullConsWordFor(red ? 0 : 1));
    return u;
}

/// Returns a new JsArray of the `count` elements of `elems` from `start`. A GC point.
///
/// The range must lie within `elems`, which is not checked. Each element in it must have slot kind `kind`, which is
/// asserted; nothing is converted.
inline HPointer jsArrayOfElems(const RootedElems& elems, size_t start, size_t count, u8 kind) {
    HPointer jsArr = allocArray(count);
    void* arrObj = Allocator::resolveFast(jsArr);
    // The elements are read only now, because the allocation may have moved the boxed ones.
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

/// Returns a new JsArray of the `count` values of `slots` from `start`, as boxed elements. The range must lie within
/// `slots`, which is not checked. A GC point.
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

/// Returns a new elm/core Array holding `elements` in order. A GC point.
///
/// Each element must have slot kind `elemKind`, which is asserted. Ints, Floats and Chars must be raw, because
/// compiled code reads them so; that is not checked here.
///
/// The Array has the shape that elm/core's `Array.fromList` gives the same elements. The tail holds the last
/// `len % 32` of them, and is empty when `len` is a multiple of 32. Each full run of 32 before it is a `Leaf`. While
/// a level has more than 32 nodes, they are grouped 32 at a time into `SubTree` nodes, and the last group may be
/// smaller. The top is a JsArray of at most 32 nodes. `startShift` is 5 more for each level of `SubTree` nodes,
/// starting from 5.
inline HPointer buildElmArray(const RootedElems& elements, u8 elemKind) {
    // The most elements or nodes in one JsArray of the tree: elm/core's `branchFactor`.
    constexpr size_t kBranch = 32;
    const size_t len = elements.size();
    const size_t tailLen = len % kBranch;
    const size_t tailStart = len - tailLen;
    const size_t numLeaves = tailStart / kBranch;

    // One rooted buffer for everything built: the tail at 0, then each level's nodes in turn, then the top JsArray.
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

    // 5 * floor(log32(v)), but at least 5, where v is one less than the number of elements in leaves.
    size_t startShift = 5;
    if (numLeaves > 0) {
        size_t v = numLeaves * kBranch - 1;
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
    // `custom` roots the boxed values it is given across its allocation, so `values` need not be rooted.
    return custom(/*Array_elm_builtin*/ 0, values, std::vector<u8>{1, 1, 0, 0});
}

namespace detail {

/// Builds the Dict of entries `lo` up to but not including `hi` and pushes it onto `scratch`, leaving what was there in
/// place. A GC point unless the range is empty.
///
/// Entry `i` has its key at element `base + 2 * i` of `kv` and its value after it. The middle entry becomes the root,
/// and the entries on each side its subtrees. `depth` is the root's depth in the whole tree. Nodes at depth `redDepth`
/// are Red and all others Black. The recursion is as deep as the tree built, about log2 of the number of entries.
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

/// Returns an elm/core Dict of `n` entries of `kv`, whose elements from `base` on are key, value, key, value and so
/// on. A GC point unless `n` is 0.
///
/// The keys must be in strictly ascending order of Elm's `compare`, so no two may be equal. Nothing checks this, and
/// lookups in a Dict built from other input can miss entries. `kv` must hold `2 * n` elements from `base` on. A key or
/// value that is an Int, Float or Char must be raw, which is not checked either.
///
/// The tree is as shallow as `n` allows. If its deepest level is full every node is Black, and otherwise the nodes of
/// that level are Red and all others Black. So each path from the root to an empty subtree has the same number of Black
/// nodes, and no Red node has a Red child. A Red node can be a right child, which it never is in a Dict that elm/core's
/// `Dict.insert` built up from the empty one. `Dict.remove` relies on that, so removing entries from the result can
/// also lose others.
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

/// Returns -1, 0 or 1 as `a` is below, equal to or above `b` under Elm's `compare`, where both are values of the type
/// with id `typeId` in the registered type graph. `ka` and `kb` are their slot kinds, which may differ: a boxed Int,
/// Float or Char compares with a raw one by value.
///
/// Ints compare as signed numbers, and Chars by code point. Floats have a total order in which NaN equals NaN and is
/// above every number, and -0 equals +0. Strings compare by their UTF-16 units, Lists element by element, a List
/// being above any shorter one that it begins with, and tuples slot by slot.
///
/// Two values count as equal when there is nothing to compare them by: their type is not in the graph or is not one of
/// these, or it is a tuple type and either value is a constant or the null word. For the elements of a List or the
/// slots of a tuple, the comparison then goes on, so later elements or slots, or the Lists' lengths, can still decide.
/// Otherwise the values must be of the type, which is not checked.
///
/// Never collects. Boxed values must be current, that is, obtained, or read from a root, since the last GC point.
int compareComparable(Unboxable a, u8 ka, Unboxable b, u8 kb, uint32_t typeId);

}  // namespace alloc
}  // namespace Elm

#endif  // ECO_ELM_CORE_CONTAINERS_H
