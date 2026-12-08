//===- DynamicHeap.hpp - eco/system Dynamic values on the heap -------------===//
//
// A `Dynamic` (eco/system `Dynamic`, plans/dynamic.md) is a value together with the id of its type in the
// program's type graph (TypeGraph.hpp): a Custom with the reserved constructor tag `CTOR_DYNAMIC`
// (Heap.hpp) and two slots,
//
//   slot 0  the type id, an unboxed Int (kind 1);
//   slot 1  the payload with its own kind (HEAP_092, plans/primitive-boxing-elimination.md step 6e): a raw
//           Int, Float or Char (kind 1 to 3), or a boxed word (kind 0), whatever a boxed slot of the type may
//           hold: a tagged word (HEAP_086), a null or spare word, a Hashed view (HEAP_091). A Dynamic made
//           before the payload was kept raw may hold a boxed Int, Float or Char of kind 0; both forms read alike.
//
// Compiled code never reads a Dynamic's slots, so the structure is kernel-internal. Generic `==` and the value
// hash compare and hash the id, then the payload, which makes them type-aware without a special case: a raw Int
// equals and hashes as a boxed one.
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

/// Returns a new Dynamic of type `typeId` holding `v` with slot kind `kind`: a raw Int, Float or Char for 1 to 3,
/// kept raw (no box), or a word that must be current for 0, every bit of it kept. A GC point.
inline HPointer makeDynamicSlot(uint32_t typeId, Unboxable v, u8 kind) {
    uint64_t roots[2] = {static_cast<uint64_t>(typeId), 0};
    std::memcpy(&roots[1], &v, sizeof(uint64_t));
    Custom* c = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, 2), roots, 2,
                                                          /*hptr_mask=*/kind == 0 ? 0x2 : 0x0));
    assert(c->header.size == 2 && c->header.unboxed == extWords(2, CUSTOM_HDR_SLOTS));
    c->ctor = CTOR_DYNAMIC;
    c->unboxed = 0x1 | (static_cast<u64>(kind & 0x3) << 2);  // slot 0 an Int, slot 1 the payload's kind
    c->values[0].i = static_cast<i64>(typeId);
    std::memcpy(&c->values[1], &roots[1], sizeof(uint64_t));
    return Allocator::instance().wrap(c);
}

/// Returns a new Dynamic of type `typeId` holding the boxed word `payload`, which must be current; every bit of
/// its word is kept. A GC point.
inline HPointer makeDynamic(uint32_t typeId, HPointer payload) {
    Unboxable u;
    u.p = payload;
    return makeDynamicSlot(typeId, u, 0);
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

/// Returns the slot kind of the Dynamic `d`'s payload: 1 to 3 for a raw Int, Float or Char, else 0.
inline u8 payloadKind(HPointer d) { return static_cast<u8>(customSlotKind(dynamicObject(d), 1)); }

/// Returns the payload of the Dynamic `d` as a boxed word, every bit of a kind-0 word kept: a raw Int, Float or
/// Char is boxed, which allocates (a GC point; the caller roots `d` if it needs it afterwards). For a caller whose
/// contract is an HPointer, such as `Dynamic.unsafeValue`'s boxed root.
inline HPointer payloadBoxed(HPointer d) {
    const Custom* c = dynamicObject(d);
    const u8 kind = static_cast<u8>(customSlotKind(c, 1));
    const Unboxable u = c->values[1];
    if (kind == 0) return hpFromBits(static_cast<uint64_t>(u.i));
    // REP_BOX_002 (plans/primitive-boxing-zero.md §6): Dynamic.unsafeValue's boxed root at a primitive type, which
    // code generation never selects (typed variants). No program reaches this now (the corpus and self-build censuses
    // count 0); with ECO_FORBID_PRIMITIVE_BOXES at 1 a box made here aborts.
    return alloc::boxElement(u, kind);
}

/// Returns the payload of the Dynamic `d` as a walker slot of its type, in its own kind.
inline tg::Slot slotOf(HPointer d) {
    const Custom* c = dynamicObject(d);
    return tg::Slot{static_cast<uint64_t>(c->values[1].i), static_cast<uint32_t>(customSlotKind(c, 1)),
                    static_cast<uint32_t>(c->values[0].i)};
}

/// Returns a new `Witness` of the type `typeId`. A GC point.
inline HPointer makeWitness(uint32_t typeId) {
    return alloc::custom1(0, alloc::unboxedInt(static_cast<i64>(typeId)), 1);
}

/// Returns a new Dynamic holding the value in slot `s` at its type, in its own kind: a raw Int, Float or Char is
/// kept raw. `s.bits` must be current. A GC point.
inline HPointer dynamicOfSlot(tg::Slot s) {
    Unboxable u;
    std::memcpy(&u, &s.bits, sizeof(u));
    return makeDynamicSlot(s.type, u, static_cast<u8>(s.kind));
}

}  // namespace dyn
}  // namespace Elm

#endif  // ECO_DYNAMIC_HEAP_H
