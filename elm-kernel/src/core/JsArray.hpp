#ifndef ECO_JSARRAY_HPP
#define ECO_JSARRAY_HPP

// Elm's `Array` is a tree whose nodes and leaves are flat arrays, and elm/core works on those flat arrays through its
// kernel module `JsArray`. C++ functions implement that module for native code. This component holds two helpers for
// them: `initializeFromList`, which does the work of every form of the kernel function of that name, and
// `unboxByKind`. The functions that native code calls are declared in `KernelExports.h`.
//
// A flat array is an `ElmArray` heap object, and a kernel function that changes one returns a new array and leaves
// its arguments as they were. One rule shapes the code here. An array records a single slot kind for all its
// elements: 0 for boxed, where each element is an `HPointer`, 1 for raw Int, 2 for raw Float and 3 for raw Char.
// The collector goes by that kind to tell references from numbers, and code compiled for an array of Ints, Floats or
// Chars expects them raw. So code that builds an array must set the kind that suits the element type, and store every
// element in it.
//
// A caller that needs the elements to be raw Ints, Floats or Chars names their kind. Otherwise it passes
// `kKeepElementKind`, and the first element decides.

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include <cassert>

namespace Elm::Kernel::JsArray {

/// The `wantedKind` that names no slot kind, for a caller that does not ask for the elements of the new array to be
/// raw Ints, Floats or Chars. The array then takes its kind from the elements. It is negative because 0 to 3 are slot
/// kinds.
inline constexpr int kKeepElementKind = -1;

/// Returns the value of the boxed Int, Float or Char `boxed` as a raw slot value of kind `kind`, which must be 1 (Int),
/// 2 (Float) or 3 (Char). The upper 32 bits of a raw Char are 0.
///
/// `boxed` must be current, in the sense of `allocator/HeapHelpers.hpp`, and refer to an `ElmInt`, `ElmFloat` or
/// `ElmChar`, whichever `kind` names. Assertions check `kind` and the type of the object. Does not allocate.
inline Unboxable unboxByKind(HPointer boxed, u32 kind) {
    assert(kind >= 1 && kind <= 3 && "unboxByKind: kind must be Int, Float or Char");
    return alloc::convertToKind(alloc::boxed(boxed), 0, static_cast<u8>(kind));
}

/// Returns the pair of an array holding the first `max` elements of `list`, and the rest of the list. If `list` has
/// `max` elements or fewer, the array holds them all and the rest is `[]`.
///
/// The array has room for `max` elements whatever the length of `list`.
///
/// `wantedKind` must be 1 (Int), 2 (Float), 3 (Char) or `kKeepElementKind`. If it is a slot kind, every element taken
/// must already be raw in that kind, and is stored so. The process aborts in every build at one that is not, a boxed
/// Int, Float or Char included.
///
/// With `kKeepElementKind` the first element sets the array's kind: a raw element its own kind, a boxed Int, Float or
/// Char the kind of its raw value, and any other boxed value 0. Later elements are converted to that kind, so all
/// must be of one Elm type. Assertions catch only some breaches of that.
///
/// An array that receives no elements has kind 0, whatever `wantedKind` is.
///
/// A GC point, in the terms that `allocator/HeapHelpers.hpp` defines. `list` must be current.
HPointer initializeFromList(u32 max, HPointer list, int wantedKind = kKeepElementKind);

} // namespace Elm::Kernel::JsArray

#endif // ECO_JSARRAY_HPP
