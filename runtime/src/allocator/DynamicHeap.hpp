//===- DynamicHeap.hpp - eco/system Dynamic values on the heap -------------===//
//
// A `Dynamic` (eco/system `Dynamic`, plans/dynamic.md) is a value together with the id of its type in the
// program's type graph (TypeGraph.hpp): a Custom with the reserved constructor tag `CTOR_DYNAMIC`
// (Heap.hpp) and two slots,
//
//   slot 0  the type id, an unboxed Int (kind 1);
//   slot 1  the payload, boxed (kind 0): whatever word a boxed slot of the type may hold, a boxed Int,
//           Float or Char, a tagged word (HEAP_086), a null or spare word, a Hashed view (HEAP_091).
//
// Compiled code never reads a Dynamic's slots, so the structure is kernel-internal (HEAP_046 doesn't
// apply to slot 1). Generic `==` and the value hash compare and hash the id, then the payload, which makes
// them type-aware without a special case.
//
// A `Witness a` (eco/system `Dynamic.Internal`) is a plain Custom of constructor 0 with one unboxed Int
// slot, the id of `a`, as compiled code built from `type Witness a = Witness Int` reads it.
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

/// Returns a new Dynamic of type `typeId` holding `payload`, which must be current; every bit of its word
/// is kept. A GC point.
inline HPointer makeDynamic(uint32_t typeId, HPointer payload) {
    uint64_t roots[2] = {static_cast<uint64_t>(typeId), hpBits(payload)};
    Custom* c = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 2), roots, 2, /*hptr_mask=*/0x2));
    assert(c->header.size == 2 && c->header.unboxed == extWords(2, CUSTOM_HDR_SLOTS));
    c->ctor = CTOR_DYNAMIC;
    c->unboxed = 0x1;  // slot 0 an Int, slot 1 boxed
    c->values[0].i = static_cast<i64>(typeId);
    std::memcpy(&c->values[1], &roots[1], sizeof(uint64_t));
    return Allocator::instance().wrap(c);
}

/// Returns whether `obj`, a heap object, is a Dynamic.
inline bool isDynamic(const void* obj) {
    const Custom* c = static_cast<const Custom*>(obj);
    return c->header.tag == Tag_Custom && c->ctor == CTOR_DYNAMIC && c->header.size == 2;
}

/// Returns the Dynamic `d` names, which must be current and a Dynamic (asserted).
inline const Custom* dynamicObject(HPointer d) {
    const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(d));
    assert(isDynamic(c) && "not a Dynamic");
    return c;
}

/// Returns the type id of the Dynamic `d`.
inline uint32_t typeIdOf(HPointer d) { return static_cast<uint32_t>(dynamicObject(d)->values[0].i); }

/// Returns the payload of the Dynamic `d`, every bit of its word.
inline HPointer payloadOf(HPointer d) {
    return hpFromBits(static_cast<uint64_t>(dynamicObject(d)->values[1].i));
}

/// Returns the payload of the Dynamic `d` as a walker slot of its type.
inline tg::Slot slotOf(HPointer d) {
    const Custom* c = dynamicObject(d);
    return tg::Slot{static_cast<uint64_t>(c->values[1].i), 0, static_cast<uint32_t>(c->values[0].i)};
}

/// Returns a new `Witness` of the type `typeId`. A GC point.
inline HPointer makeWitness(uint32_t typeId) {
    return alloc::custom1(0, alloc::unboxedInt(static_cast<i64>(typeId)), 1);
}

/// Returns a new Dynamic holding the value in slot `s` at its type: a raw Int, Float or Char is boxed first,
/// so the payload is always kind 0. `s.bits` must be current. A GC point.
inline HPointer dynamicOfSlot(tg::Slot s) {
    Unboxable u;
    std::memcpy(&u, &s.bits, sizeof(u));
    HPointer payload = alloc::boxElement(u, s.kind);
    return makeDynamic(s.type, payload);
}

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_HEAP_H
