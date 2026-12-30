#ifndef ECO_LIST_HPP
#define ECO_LIST_HPP

// This component holds a C++ function, in the namespace of Elm's `List` kernel, that prepends an element to a list.
//
// The function, `cons`, passes its arguments to the overload of `alloc::cons` that takes a `bool`, in
// `allocator/HeapHelpers.hpp`. That header describes how a list is stored, and gives the rules for holding Elm
// values in C++ variables across a call that allocates. This component adds no behaviour of its own.
//
// An element of a list is stored either boxed, as an `HPointer`, or as the raw bits of an Int, Float or Char, and
// the list records which of the four it is. A `bool` can tell only two of them apart, so `cons` serves boxed
// elements and Ints. A Float or Char needs the overload of `alloc::cons` that takes a slot kind.

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

namespace Elm::Kernel::List {

/// Returns the list `head :: tail`, as one new list cell in front of `tail`.
///
/// If `headIsBoxed` is true, the live member of `head` must be `p`, and it must not refer to a boxed Int, Float or
/// Char, as `allocator/HeapHelpers.hpp` defines them. If it is false, the live member must be `i`, an Int. Only the
/// rule about boxed Ints, Floats and Chars is checked, and only in builds with `ECO_HEAP_VALIDATE`, as `alloc::cons`
/// describes.
///
/// A GC point, in the terms that `allocator/HeapHelpers.hpp` defines. `tail` and a boxed `head` must be current. They
/// are rooted while the cell is allocated, but that does not correct the caller's own variables, and the result is
/// not rooted.
HPointer cons(Unboxable head, HPointer tail, bool headIsBoxed);

} // namespace Elm::Kernel::List

#endif // ECO_LIST_HPP
