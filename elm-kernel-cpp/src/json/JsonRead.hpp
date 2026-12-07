//===- JsonRead.hpp - Read-only view of Json.Value heap forms ---------------===//
//
// Code that must read a `Json.Value` while it holds raw addresses into the heap needs a way to do so
// that cannot move those objects, and this component is that way: it classifies a JSON value and reads
// its contents without allocating on the Elm heap and without calling Elm code.
//
// A `Json.Value` has one representation on the heap (allocator/JsonValue.hpp, HEAP_093): null is a
// null-cons word, booleans the Bool constants, a string the Elm String itself (the Empty constant is ""),
// numbers, arrays and objects Customs with reserved ctors.
//
// `view` reduces a Value to a `View`: one of the six JSON kinds plus the scalar or String it
// holds. `arrayElements` lists an array's elements in order, whichever form it has, and `jsToString`
// renders a String or an Array as JavaScript's `String(value)` would.
//
// Allocation may move heap objects, as `elm-kernel-cpp/ExportHelpers` states. Nothing here allocates
// on the Elm heap, so a raw address read here stays valid through the walk that reads it, but every
// address and word handed back is valid only until the caller next allocates or calls Elm. The C++
// heap is used (the element vector and the `std::u16string` results).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSONREAD_H
#define ECO_JSONREAD_H

#include "allocator/Heap.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace Elm::Kernel::JsonRead {

/// The kind of a JSON value, as JavaScript would see it once parsed.
///
/// `Number` covers both Int and Float values. An unrecognised value is classified `Null`.
enum class Kind { Null, Bool, Number, String, Array, Object };

/// What `view` found in one JSON value: its kind, and the scalar or String it holds.
///
/// `boolean` is meaningful only for `Kind::Bool`, `number` only for `Kind::Number`, and `string` only
/// for `Kind::String`; the others keep their defaults. An Int is held as a `double`, so one larger in
/// magnitude than 2^53 may lose precision.
struct View {
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    /// The address of the String object, or null for the Empty constant ("").
    /// Valid only until the next allocation on the Elm heap.
    void* string = nullptr;
    /// The word `view` was given, for whatever kind; `arrayElements` reads it. Valid only until the next
    /// allocation on the Elm heap.
    uint64_t bits = 0;
};

/// Returns the kind of the value word `valueBits` and the scalar or String it holds.
///
/// The True and False constants are Bools, the Empty constant and every String form are `String`s, and
/// the number, array and object forms are what they hold. Anything else, JSON null or a user value passed
/// through `Json.wrap`, is `Null`.
View view(uint64_t valueBits);

/// Appends to `out` the value words of the elements of the array `array` describes, in order.
///
/// A JSON view's (Json.Auto) elements are not Value words, so nothing is appended for one; `jsToString` reads
/// them. Nothing is appended unless `array.kind` is `Kind::Array`. `array` is read through
/// its `bits` word, which must still refer to the array, so there must have been no allocation since
/// `view` produced it. The words appended are not rooted and are stale after the next allocation.
void arrayElements(const View& array, std::vector<uint64_t>& out);

/// Sets `out` to what JavaScript's `String(value)` gives for the String or array `valueBits`, and
/// returns true; returns false, leaving `out` untouched, for a value of any other kind, a number
/// included.
///
/// An array renders as `Array.prototype.join` with commas does: null as the empty string, a Bool as
/// `true` or `false`, a number as JavaScript prints it, a String as itself, an object as
/// `[object Object]`, and a nested array recursively. An array nested more than 256 deep, counting
/// `valueBits` itself as depth 1, renders as the empty string.
bool jsToString(uint64_t valueBits, std::u16string& out);

} // namespace Elm::Kernel::JsonRead

#endif // ECO_JSONREAD_H
