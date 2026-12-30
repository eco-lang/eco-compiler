//===- ExportHelpers.hpp - Helpers for kernel export functions ------------===//
//
// C++ kernel functions receive and return boxed Elm values as 64-bit words, but work on the objects behind them. This
// header converts between a word, the runtime's `HPointer`, the address of an object, and a C++ `bool`.
//
// A word is the bits of an `HPointer`, whose layout `Heap.hpp` defines. It is of one of two kinds, and most of what is
// said here follows from the difference:
//
// - An *embedded constant* is a value with no object behind it, recognised by its `ptr_ind` bit. False, True, Unit,
//   `[]`, `""` and constructors without fields are embedded constants.
// - Any other word, apart from the zero word, refers to an object. Its low 43 bits are the object's address. The bits
//   above may hold a constructor index and a view bit, so the word as a whole is not always the address.
//
// `toPtr` turns either kind into an address, and gives null for every embedded constant. For the word of an Elm
// value, null therefore means some embedded constant, and does not say which one. The word tells True from False, but
// `()`, `[]` and `""` are one word, and only the type tells those apart. A Bool is passed to and from a kernel
// function as the word of True or False, never as a raw 0 or 1.
//
// An address or a word in an ordinary C++ variable is not seen by the garbage collector. An allocation on the Elm
// heap, or a call of an Elm closure, may run a collection, which may move or free the object. After either, use
// neither the old address nor a word that was not rooted: take the address again from a rooted word. The word of an
// embedded constant stays good. `HeapHelpers.hpp` gives the full rules and the guards that root a word. The functions
// here never collect.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_KERNEL_EXPORT_HELPERS_H
#define ELM_KERNEL_EXPORT_HELPERS_H

#include "allocator/Heap.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/ObjectStack.hpp"
#include "allocator/PermanentSpace.hpp"
#include <cstdint>

namespace Elm::Kernel::Export {

/// Returns the word whose bits are those of `h`.
inline uint64_t encode(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

/// Returns the `HPointer` whose bits are those of `val`; the inverse of `encode`.
inline HPointer decode(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

/// Returns the address of the object the word `val` refers to, or null if `val` is an embedded constant or the zero
/// word.
///
/// Every embedded constant gives null, with or without an index in bits 43-52, so null does not tell True from False.
///
/// For an object in the heap, on `ObjectStack` or in `PermanentSpace`, where interned literals are, the result is the object's own
/// address, without the constructor index or view bit that the word may carry. In the heap a forwarding header is
/// followed, as `Allocator::resolveFast` does. Any other value that is not a constant is returned unchanged if its
/// low 43 bits lie in none of them, so a word into `SnapshotSpace` keeps an index or view bit. `val` must be the word of
/// an Elm value, not the address of some other C++ object.
///
/// The result does not root the object. It must not be used after a call that may run a collection, unless the object
/// is known not to move or be freed.
inline void* toPtr(uint64_t val) {
    HPointer h = decode(val);

    // `ptr_ind` alone marks a constant. The other two tests keep a malformed word, with bits set that no constant has,
    // from being taken for one.
    if (h.ptr_ind != 0 && h.ptr == 0 && h.padding == 0) {
        return nullptr;
    }

    void* raw = reinterpret_cast<void*>(val);

    if (Allocator::instance().isInHeap(raw)) {
        return Allocator::resolveFast(h);
    }
    // With a constructor index or the view bit set, the whole word lies outside the heap although its low 43 bits are
    // the object's address. Those bits are used only if they give an address in the heap, in permanent space or on
    // the object stack. This does not reliably tell a word from the address of a C++ object, which can have some of the
    // same bits set.
    if (h.ptr_ind == 0 && (val & WORD_KEEP_MASK) != 0) {
        void* masked = hpToAddr(h);
        if (Allocator::instance().isInHeap(masked)) return Allocator::resolveFast(h);
        if (PermanentSpace::instance().contains(masked) || ObjectStack::contains(masked)) return masked;
    }
    return raw;
}

/// Returns the word for the object at `ptr`, which is its address.
///
/// `ptr` must meet the requirements of `Allocator::wrap`. In particular it must not be null, so the null that `toPtr`
/// gives for an embedded constant cannot be turned back into the constant. The word carries no constructor index or
/// view bit, even if the word that `ptr` was obtained from did.
inline uint64_t fromPtr(void* ptr) {
    HPointer h = Allocator::instance().wrap(ptr);
    return encode(h);
}

/// Returns the word for the Elm Bool `b`: the embedded constant True or False.
///
/// This is the form in which a kernel function returns a Bool.
inline uint64_t encodeBoxedBool(bool b) {
    return encode(b ? alloc::elmTrue() : alloc::elmFalse());
}

/// Returns the C++ value of the Elm Bool whose word is `val`.
///
/// `val` must be the word of True or False. This is not checked, and for any other word the result means nothing.
inline bool decodeBoxedBool(uint64_t val) {
    return Elm::boolValueBits(val) != 0;
}

/// Returns `b` as a raw 0 or 1.
///
/// Deprecated: this is not the form in which a Bool is passed to or from a kernel function. Use `encodeBoxedBool`.
inline int64_t encodeBool(bool b) {
    return b ? 1 : 0;
}

/// Returns whether the raw integer `val` is non-zero.
///
/// Deprecated: `val` is not the word of an Elm Bool, and the words of True and False are both non-zero. Use
/// `decodeBoxedBool` for those.
inline bool decodeBool(int64_t val) {
    return val != 0;
}

} // namespace Elm::Kernel::Export

#endif // ELM_KERNEL_EXPORT_HELPERS_H
