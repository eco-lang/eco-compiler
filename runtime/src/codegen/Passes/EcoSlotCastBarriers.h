//===- EcoSlotCastBarriers.h - Fold-proof boxed-slot cast barriers --------===//
//
// Until LLVM's statepoint rewriting (RS4GC) has run, some pointer casts are
// unsafe in generated code, because LLVM may fold or reuse them in ways that
// hide a heap pointer from the collector. This header names functions that
// generated code can call in place of such a cast, and holds the switch that
// makes the MLIR lowering's slot-crossing helpers use plain casts instead.
//
// RS4GC is the pass that makes the heap pointers in generated code visible to
// the collector, so that a collection can update them. It tracks values of type
// `ptr addrspace(1)`, not integers or raw pointers. A *boxed slot* is a 64-bit
// word that holds an Elm value, as a heap pointer or an embedded constant. Two
// kinds of cast are at risk:
//
// - Between a boxed slot's `i64` word and a `ptr addrspace(1)`. When inlining
//   brings an `inttoptr` and a `ptrtoint` together, LLVM can fold
//   `ptrtoint(inttoptr(x))` to `x`. That can leave the raw `i64` live across a
//   call in the inlined body that may collect, and the word may be stale after
//   the call.
// - From a `ptr addrspace(1)` to a raw `ptr`. Before RS4GC a heap pointer is
//   the same SSA value on both sides of a collection, so LLVM could take a
//   cast made before the collection and reuse it afterwards, and the raw pointer
//   could then point into the object's old copy.
//
// A *barrier* is a function that stands for one such cast. It is only declared,
// never defined, so LLVM sees an opaque call that it cannot fold as a cast. Its
// declaration must be marked gc-leaf, which says that the function does not
// collect. A barrier may only be called directly, and its address must not be
// taken. `addEcoGCPipeline` (EcoPtrIntVerify.h) replaces each call with the
// plain cast just after RS4GC, when relocated pointers are SSA values of their
// own, and deletes the declaration.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SLOT_CAST_BARRIERS_H
#define ECO_SLOT_CAST_BARRIERS_H

#include <cstdlib>

namespace eco {

/// The symbol of the barrier that converts the `i64` word of a boxed slot to a
/// `ptr addrspace(1)`. It stands for an `inttoptr`.
inline constexpr const char kSlotToHPtrSym[] = "__eco_slot_to_hptr";
/// The symbol of the barrier that converts a `ptr addrspace(1)` to the `i64`
/// word of a boxed slot. It stands for a `ptrtoint`.
inline constexpr const char kHPtrToSlotSym[] = "__eco_hptr_to_slot";
/// The symbol of the barrier that converts a `ptr addrspace(1)` into a heap
/// object, such as the address of the contents of a String or Bytes, to a raw
/// `ptr` to the same place. It stands for an `addrspacecast`.
///
/// A collection does not update the result, so it must not be used after a call
/// that may collect. The declaration must not say that the function accesses no
/// memory, or LLVM could reuse an earlier result across such a call.
/// `slotCastBarriersEnabled` does not affect this barrier.
inline constexpr const char kHPtrToRawSym[] = "__eco_hptr_to_raw";

/// Returns whether the MLIR lowering's slot-crossing helpers, `slotValueToI64`
/// and `slotI64ToValue`, call the barriers rather than emit plain casts. Casts
/// and barrier calls made without those helpers do not depend on this switch.
///
/// The result is true unless the environment variable `ECO_SLOT_CAST_BARRIERS`
/// is exactly `0`. The variable is read on the first call, and the answer is
/// kept for the life of the process.
///
/// Without the barriers, a body may be inlined before RS4GC only if it makes no
/// call that may collect. When this returns false, the backend therefore adds
/// that test to the size limit by which it picks bodies to inline before RS4GC.
/// When `ECO_CAP_INLINE_LIST` is set, the step that inlines closure functions
/// (`$cap`) across the module picks only from those listed in the file it names,
/// without either test. With barriers off, the list must then name only
/// functions that make no such call.
inline bool slotCastBarriersEnabled() {
    static const bool enabled = [] {
        const char *e = ::getenv("ECO_SLOT_CAST_BARRIERS");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return enabled;
}

} // namespace eco

#endif // ECO_SLOT_CAST_BARRIERS_H
