//===- ExportHelpers.hpp - Helpers for Eco kernel export functions ---------===//
//
// An Elm value of any type but Int, Float or Char crosses the C boundary of a kernel function as one 64-bit word,
// while the runtime's own functions work with `Elm::HPointer`, object addresses and C++ values. This header converts
// between the two.
//
// A *word* here is the bits of an `HPointer`, whose layout `allocator/Heap.hpp` defines. It is one of two things, and
// has to be tested before it is read as an address:
//
// - A heap word refers to an object. The object's address is its low 43 bits; the bits above them may hold a
//   constructor index or the view bit, so the whole word is not always the address.
// - An embedded constant is a value with no object behind it, such as False (0x4), True (0x5) or Empty (0x6). Its
//   `ptr_ind` bit, bit 2, is set; that of a heap word is clear.
//
// Bool and Unit are always embedded constants. A Bool therefore crosses the boundary as the word of False or True,
// never as a C++ `bool`, and Unit crosses as Empty, a word like any other.
//
// Nothing here allocates on the Elm heap or roots anything. A *GC point*, a call that may run a collection, can
// move or free an object, so an address or an unrooted heap word must not be used after one.
// `allocator/HeapHelpers.hpp` states the rules.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_KERNEL_EXPORT_HELPERS_H
#define ECO_KERNEL_EXPORT_HELPERS_H

#include "allocator/Heap.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/HeapHelpers.hpp"
#include <cassert>
#include <cstdint>

namespace Eco::Kernel::Export {

using Elm::HPointer;
using Elm::Allocator;

/// Returns the word of `h`, bit for bit.
inline uint64_t encode(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

/// Returns the `HPointer` whose bits are `val`; the inverse of `encode`. `val` is not checked.
inline HPointer decode(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

/// Returns the address of the object the word `val` refers to, or null if `val` is an embedded constant.
///
/// Null does not say which constant it was: False, True, Empty and a constructor without fields all give it. `val` must
/// be an embedded constant or refer to an object as `Allocator::resolveFast` requires, and must not be the word 0,
/// which is not a constant. A forward header is followed. The address is valid until the next GC point, even if the
/// word it came from is rooted.
///
/// In `ECO_HEAP_VALIDATE` builds with assertions, a heap word that carries a constructor index or the view bit fails an
/// assertion. Other builds ignore those bits and return the object's address.
inline void* toPtr(uint64_t val) {
    HPointer h = decode(val);
    // `null_cons_idx` is left out of the test because some constants, such as null-cons words, have it non-zero.
    if (h.ptr_ind != 0 && h.ptr == 0 && h.padding == 0) {
        return nullptr;
    }
#if ECO_HEAP_VALIDATE
    assert(h.ptr_ind == 0 && h.null_cons_idx == 0 && h.padding == 0 &&
           "Export::toPtr: not a heap pointer (ptr_ind/enum/padding bits set)");
#endif
    return Allocator::resolveFast(h);
}

/// Returns the word for the object at `ptr`, which is the address itself, with no constructor index or view bit.
///
/// `ptr` must meet the requirements of `Allocator::wrap`; in particular it must not be null. The word is not rooted,
/// so it must not be used after a GC point unless the caller has rooted it.
inline uint64_t fromPtr(void* ptr) {
    HPointer h = Allocator::instance().wrap(ptr);
    return encode(h);
}

/// Returns the word of the Elm Bool `b`, the True or the False constant. Despite the name, no heap object is made.
inline uint64_t encodeBoxedBool(bool b) {
    return encode(b ? Elm::alloc::elmTrue() : Elm::alloc::elmFalse());
}

/// Returns the Bool whose word is `val`. `val` must be the True or the False constant. Only bit 0 is read, so any
/// other word gives a meaningless result, and nothing checks for one.
inline bool decodeBoxedBool(uint64_t val) {
    return Elm::boolValueBits(val) != 0;
}

/// Returns the word of Unit, the Empty constant.
inline uint64_t encodeUnit() {
    return encode(Elm::alloc::unit());
}

} // namespace Eco::Kernel::Export

#endif // ECO_KERNEL_EXPORT_HELPERS_H
