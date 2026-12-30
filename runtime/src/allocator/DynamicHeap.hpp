//===- DynamicHeap.hpp - Dynamic values on the heap -----------------------===//
//
// A value on the heap does not say what its Elm type is. A `Dynamic`, a type of the package eco/experimental, is a
// value kept together with its type, so that a program can store values of different types alike and find out later
// what each one is. This header makes and reads the heap objects for `Dynamic` and for its companion `Witness`.
//
// A type is named by its *type id*, its index in the program's type graph (`TypeGraph.hpp`). An id means something only
// to a reader that uses the same graph.
//
// A Dynamic is a `Custom` with the reserved constructor tag `CTOR_DYNAMIC` (`Heap.hpp`), by which it is recognised, and
// two slots:
//
//   slot 0  the type id, a raw Int (slot kind 1);
//   slot 1  the *payload*, which is the value, in its own slot kind: a raw Int, Float or Char (kind 1, 2 or 3), or a
//           heap word (kind 0). The word may be any that a field of the type can hold, such as an embedded constant, or
//           a word with a constructor index or view bit, so its bits must be kept as they are.
//
// Nothing here checks that the id is in the graph or that the payload is a value of the type. An Int, Float or Char
// must be given raw: in builds with `ECO_HEAP_VALIDATE`, the checks of `ListKindCheck.hpp` treat a boxed one in a
// payload as a defect.
//
// The Elm declaration of `Dynamic` has no fields, so compiled code does not read the slots. The runtime and the kernels
// do. Some code writes or reads the slots without this header's functions, so a change to the layout must be made there
// too: `SnapshotStore` writes them, and `valueDynamic` (`EcoValue.cpp`) and `validateCanonicalKinds`
// (`ListKindCheck.hpp`) read them.
//
// Equality and the value hash treat a Dynamic as they do an ordinary `Custom`. Two Dynamics with different type ids are
// therefore unequal, whatever their payloads.
//
// A `Witness a` stands for the type `a` without a value of it. It is a `Custom` with constructor tag 0 and one slot,
// the type id as a raw Int. Compiled code does read this one, by the declaration `type Witness a = Witness Int`, so its
// layout must stay the one the compiler gives that type.
//
// The functions that allocate say that they are GC points, which are calls that may collect (`HeapHelpers.hpp`). A heap
// word that they or the readers return is not rooted, so it can go stale at the next GC point.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_DYNAMIC_HEAP_H
#define ECO_DYNAMIC_HEAP_H

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "RuntimeExports.h"
#include "ThreadLocalHeap.hpp"
#include "TypeGraph.hpp"

#include <cassert>
#include <cstring>

namespace Elm {
namespace dyn {

/// Returns a new Dynamic of the type `typeId` whose payload is `v`, read by the slot kind `kind`. A GC point.
///
/// `kind` must be 0 to 3. An Int, Float or Char of kind 1 to 3 is stored raw. For kind 0, `v` must hold a current heap
/// word. That word is kept up to date if the allocation collects, and its constructor index and view bit are stored
/// with it; the caller's own copy may be stale afterwards.
inline HPointer makeDynamicSlot(uint32_t typeId, Unboxable v, u8 kind) {
    uint64_t roots[2] = {static_cast<uint64_t>(typeId), 0};
    std::memcpy(&roots[1], &v, sizeof(uint64_t));
    Custom* c = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 2), roots, 2,
                                                          /*hptr_mask=*/kind == 0 ? 0x2 : 0x0));
    assert(c->header.size == 2 && c->header.unboxed == extWords(2, CUSTOM_HDR_SLOTS));
    c->ctor = CTOR_DYNAMIC;
    c->unboxed = 0x1 | (static_cast<u64>(kind & 0x3) << 2);  // Two bits of kind per slot, slot 0 lowest.
    c->values[0].i = static_cast<i64>(typeId);
    std::memcpy(&c->values[1], &roots[1], sizeof(uint64_t));
    return Allocator::instance().wrap(c);
}

/// Returns a new Dynamic of the type `typeId` whose payload is the heap word `payload`, as `makeDynamicSlot` does for
/// kind 0. A GC point.
inline HPointer makeDynamic(uint32_t typeId, HPointer payload) {
    Unboxable u;
    u.p = payload;
    return makeDynamicSlot(typeId, u, 0);
}

/// Returns whether the object at `obj` is a `Custom` of two fields with the constructor tag `CTOR_DYNAMIC`.
///
/// `obj` must be the current address of a heap, permanent or snapshot object, and must not be null.
inline bool isDynamic(const void* obj) {
    const Custom* c = static_cast<const Custom*>(obj);
    return c->header.tag == Tag_Custom && c->ctor == CTOR_DYNAMIC && c->header.size == 2;
}

/// Returns the object of the Dynamic `d`. Never collects.
///
/// `d` must be current and must refer to a Dynamic, which is asserted. The pointer is good only until the next GC
/// point, because a collection may move the object.
inline const Custom* dynamicObject(HPointer d) {
    const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(d));
    assert(isDynamic(c) && "not a Dynamic");
    return c;
}

/// Returns the type id of the Dynamic `d`, under the conditions of `dynamicObject`.
inline uint32_t typeIdOf(HPointer d) { return static_cast<uint32_t>(dynamicObject(d)->values[0].i); }

/// Returns the slot kind of the payload of the Dynamic `d`, under the conditions of `dynamicObject`: 1, 2 or 3 for a
/// raw Int, Float or Char, and 0 for a heap word.
inline u8 payloadKind(HPointer d) { return static_cast<u8>(customSlotKind(dynamicObject(d), 1)); }

/// Returns the payload of the Dynamic `d` as a heap word, for a caller that cannot take a raw value. `d` is as for
/// `dynamicObject`.
///
/// A payload of kind 0 is returned with every bit of its word, and nothing is allocated. For a raw Int, Float or Char
/// this makes a boxed one with `alloc::boxElement`, which is a GC point, and which aborts unless the build or the
/// process permits boxed primitives. `slotOf` reads any payload without boxing it.
inline HPointer payloadBoxed(HPointer d) {
    const Custom* c = dynamicObject(d);
    const u8 kind = static_cast<u8>(customSlotKind(c, 1));
    const Unboxable u = c->values[1];
    if (kind == 0) return hpFromBits(static_cast<uint64_t>(u.i));
    return alloc::boxElement(u, kind);
}

/// Returns the payload of the Dynamic `d`, in its own kind, with the type id to read it at. `d` is as for
/// `dynamicObject`. Never collects.
inline tg::Slot slotOf(HPointer d) {
    const Custom* c = dynamicObject(d);
    return tg::Slot{static_cast<uint64_t>(c->values[1].i), static_cast<uint32_t>(customSlotKind(c, 1)),
                    static_cast<uint32_t>(c->values[0].i)};
}

/// Returns a new `Witness` of the type `typeId`. A GC point.
inline HPointer makeWitness(uint32_t typeId) {
    return alloc::custom1(0, alloc::unboxedInt(static_cast<i64>(typeId)), 1);
}

/// Returns a new Dynamic of the type `s.type` whose payload is the value in `s`, in its own kind. It is the inverse of
/// `slotOf`, and a GC point. `s.bits` and `s.kind` must be as `makeDynamicSlot` requires.
inline HPointer dynamicOfSlot(tg::Slot s) {
    Unboxable u;
    std::memcpy(&u, &s.bits, sizeof(u));
    return makeDynamicSlot(s.type, u, static_cast<u8>(s.kind));
}

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_HEAP_H
