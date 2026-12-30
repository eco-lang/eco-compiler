//===- SeqDictLayout.hpp - Reading an eco/system SeqDict's entries --------===//
//
// Runtime and kernel code sometimes needs what a SeqDict holds rather than how it is built, because two SeqDicts with
// the same entries in the same order can differ inside. The layout of a SeqDict is decided by Elm source and by the
// compiler. This component holds what C++ needs to know of it to read the entries: `CTOR_SEQDICT`, the tag that
// identifies a SeqDict, and `forEachSeqDictEntry`, which visits its entries in insertion order.
//
// A SeqDict is `eco/system`'s dictionary that remembers insertion order. Its one constructor is `SeqDict_elm_builtin
// root order`. `root` is a hash trie, which finds a key and is not read here. `order` is a record `{ size : Int,
// array : Array (Maybe (Entry k v)) }`, whose array holds the entries in insertion order. It may also hold `Nothing`,
// in the place of an entry that was removed. An entry is `Entry hash index key value`, a `Custom` of four fields, and
// the trie and the array share that one object.
//
// An `Array` is elm/core's `Array_elm_builtin length startShift tree tail`. The tree is a `JsArray`, which is an
// `ElmArray` on the heap, of nodes that are each `SubTree (JsArray node)` or `Leaf (JsArray element)`. The elements in
// order are those of the leaves from left to right, then those of the tail, which is a `JsArray` of elements.
//
// The compiler has two ways to represent `Just entry`: a `Custom` whose one field is the entry, or, when it makes the
// `Maybe` type nullable, the entry itself. That C++ reads a SeqDict does not make the compiler keep the first form
// for this `Maybe`, so the walk reads both. It tells them apart by the number of fields, one for a `Just` and four
// for an `Entry`.
//
// The functions here have no GC point, so no object moves during a walk unless the callback has one, which it must
// not. They expect a well-formed SeqDict and check very little; `validateSeqDict`, in elm-kernel's core/SeqDict.hpp,
// checks the structure, trie included. The JVM runtime and the JavaScript kernels have walks of their own over the
// order array, which a change to its layout can also affect.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"

#include <cassert>

namespace Elm {

/// The constructor tag of a SeqDict, one of the reserved tags that `CTOR_RESERVED_MIN` lists.
///
/// It must equal `seqDict` in the compiler's `Compiler.IR.Runtime.CtorTag`; check-ctor-tags.sh compares the two.
constexpr u16 CTOR_SEQDICT = 0xFFFB;

namespace ReservedTagsDetail {
/// The reserved constructor tags that `CTOR_RESERVED_MIN` lists, without the ten of the JSON block, 0xFFF0 to 0xFFF9.
///
/// 0xFFFF is `CTOR_DICT_RBNODE`, written as a number because elm-kernel defines it.
constexpr u16 kReserved[] = {CTOR_SEQDICT, alloc::CTOR_Router, alloc::CTOR_StackFrame, CONSTANT_TAG, CTOR_DYNAMIC, 0xFFFF};
/// Returns whether the tags in `kReserved` all differ and all lie above the JSON block.
constexpr bool reservedTagsDistinctAndInRange() {
    for (u16 a : kReserved) {
        if (a < CTOR_RESERVED_MIN + 10) return false;  // Below the reserved range, or in the JSON block.
    }
    for (size_t i = 0; i < sizeof(kReserved) / sizeof(kReserved[0]); ++i)
        for (size_t j = i + 1; j < sizeof(kReserved) / sizeof(kReserved[0]); ++j)
            if (kReserved[i] == kReserved[j]) return false;
    return true;
}
static_assert(reservedTagsDistinctAndInRange(), "reserved constructor tags must be distinct and outside the Json block");
}  // namespace ReservedTagsDetail

namespace SeqDictDetail {

/// The constructor index of `SubTree` in elm/core's `Array`. The other constructor of an array's tree nodes is `Leaf`.
constexpr u16 kArraySubTree = 0;

/// Returns the `Entry` in `elem`, an element of the order array that is not `Nothing`, whichever way the compiler
/// represents the `Just`. Returns null if what it finds there is not a `Custom` of four fields.
///
/// `elem` must refer to a heap object, and so must the field if that object is a `Custom` of one field. The pointer is
/// valid until the next GC point.
inline Custom* entryOf(HPointer elem) {
    auto* obj = static_cast<Custom*>(Allocator::resolveFast(elem));
    if (obj->header.tag != Tag_Custom) return nullptr;
    if (obj->header.size == 1) obj = static_cast<Custom*>(Allocator::resolveFast(obj->values[0].p));
    if (obj->header.tag != Tag_Custom || obj->header.size != 4) return nullptr;
    return obj;
}

/// Calls `f` on each entry in `hp`, a `JsArray` of order-array elements, in order, skipping each `Nothing`. Returns
/// false as soon as `f` does, and otherwise true.
///
/// An embedded constant is taken as an empty array. `f` is called as `forEachSeqDictEntry` describes, with the same
/// requirements. `entryOf` must find an entry in every element that is not a constant, which only an assertion
/// checks.
template <typename F>
bool eachEntryIn(HPointer hp, F& f) {
    if (alloc::isConstant(hp)) return true;
    auto* arr = static_cast<ElmArray*>(Allocator::resolveFast(hp));
    for (u32 i = 0; i < arr->length; ++i) {
        HPointer elem = arr->elements[i].p; // A `Maybe` is never stored raw.
        if (alloc::isConstant(elem)) continue; // `Nothing`: a removed entry.
        Custom* e = entryOf(elem);
        assert(e != nullptr && "SeqDict order element is not an Entry");
        if (!f(e->values[2], customSlotKind(e, 2), e->values[3], customSlotKind(e, 3))) return false;
    }
    return true;
}

/// Calls `f` on each entry below the nodes in `hp`, a `JsArray` of an array's tree nodes, in order. Returns false as
/// soon as `f` does, and otherwise true.
///
/// An embedded constant is taken as an empty array. `f` is as for `eachEntryIn`.
template <typename F>
bool eachEntryInTree(HPointer hp, F& f) {
    if (alloc::isConstant(hp)) return true;
    auto* nodes = static_cast<ElmArray*>(Allocator::resolveFast(hp));
    for (u32 i = 0; i < nodes->length; ++i) {
        auto* node = static_cast<Custom*>(Allocator::resolveFast(nodes->elements[i].p));
        bool ok = node->ctor == kArraySubTree ? eachEntryInTree(node->values[0].p, f)
                                              : eachEntryIn(node->values[0].p, f);
        if (!ok) return false;
    }
    return true;
}

/// Returns the `Array` in the order record of `seqDict`, or null if the record has no field that can be one. The
/// pointer is valid until the next GC point.
///
/// The field is found by its form, not its position: it is the one that refers to a `Custom`. The other field, `size`,
/// is an Int, which is never a `Custom`, whether raw or boxed.
inline Custom* orderArray(Custom* seqDict) {
    auto* order = static_cast<Record*>(Allocator::resolveFast(seqDict->values[1].p));
    Custom* array = nullptr;
    for (u32 i = 0; i < order->header.size; ++i) {
        if (recordSlotKind(order, i) != 0 || alloc::isConstant(order->values[i].p)) continue;
        void* o = Allocator::resolveFast(order->values[i].p);
        if (static_cast<Header*>(o)->tag == Tag_Custom) array = static_cast<Custom*>(o);
    }
    return array;
}

} // namespace SeqDictDetail

/// Calls `f(key, keyKind, value, valueKind)` on each entry of `seqDict`, in insertion order, until `f` returns false.
/// Returns false if `f` did, and otherwise true.
///
/// `seqDict` must be a well-formed SeqDict, a `Custom` whose `ctor` is `CTOR_SEQDICT`. The key and the value are
/// passed as `Unboxable` slots, and each kind says how to read its slot: 0 for a heap word, and 1, 2 or 3 for a raw
/// Int, Float or Char. A caller that keeps a heap word from a slot past the next GC point must root it.
///
/// `f` must not reach a GC point, because the walk keeps raw pointers into the SeqDict from one call to the next. The
/// walk itself has no GC point. If the order record holds no array, no entry is visited and the result is true.
template <typename F>
bool forEachSeqDictEntry(Custom* seqDict, F f) {
    Custom* array = SeqDictDetail::orderArray(seqDict);
    if (array == nullptr) return true;
    return SeqDictDetail::eachEntryInTree(array->values[2].p, f) &&
           SeqDictDetail::eachEntryIn(array->values[3].p, f);
}

} // namespace Elm
