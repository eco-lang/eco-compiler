//===- JsonRead.hpp - Read-only view of Json.Value heap forms ---------------===//
//
// Code that looks into a `Json.Value` while it holds raw addresses into the Elm heap needs a way to do so during which
// no object can move. This component is that way: it reads a Value without allocating on the Elm heap and without
// calling Elm code, so no collection can start while it runs.
//
// A Value has several heap forms, which `allocator/JsonValue.hpp` defines. One of them, the *JSON view* that Json.Auto
// makes, holds a typed Elm value that is read as JSON. The struct `View` below is something else: a small C++ summary
// of one Value.
//
// `view` makes that summary: which of the six JSON kinds the Value is, with its content if it is a Bool, a number or a
// String. `arrayElements` lists the elements of an array, but not those of a JSON view. `jsToString` gives the text of
// a string or an array in the manner of JavaScript's `String(value)`, and reads a JSON view too.
//
// Nothing given back is rooted. A heap word or address from here is stale after the next GC point, as
// `allocator/HeapHelpers.hpp` defines it. The text from `jsToString` is a copy, in C++ memory, and does not go stale.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSONREAD_H
#define ECO_JSONREAD_H

#include "allocator/Heap.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace Elm::Kernel::JsonRead {

/// What a `Json.Value` is in JSON.
///
/// `Number` does not tell an Int from a Float. `Null` is also the kind of a word that `view` does not recognise.
enum class Kind { Null, Bool, Number, String, Array, Object };

/// What `view` found in one `Json.Value`: its kind, and its content if it is a Bool, a number or a String.
///
/// `boolean`, `number` and `string` each mean something only for the kind of that name, and keep their defaults for the
/// others. An Int is held as a `double`, so one of magnitude above 2^53 may be rounded.
///
/// `string` and `bits` refer to the Elm heap without rooting anything, so they are stale after the next GC point.
struct View {
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    /// The address of the String object, or null for the Empty constant, which is "".
    void* string = nullptr;
    /// The word that `view` was given, set for every kind.
    uint64_t bits = 0;
};

/// Returns the kind and content of the `Json.Value` whose word is `valueBits`, which must be 0, an embedded constant or
/// a current heap word.
///
/// A JSON view is an `Object` if the JSON it stands for is an object, and otherwise an `Array`. A word that `view` does
/// not recognise, such as a Custom of a program's own type or an array that Json.Encode is still building, is `Null`.
/// Some words that are not Values are recognised all the same: `()` is read as the String "".
View view(uint64_t valueBits);

/// Appends to `out` the words of the elements of `array`, in order. Appends nothing if `array.kind` is not
/// `Kind::Array`.
///
/// It also appends nothing for a JSON view, whose elements need not be Values, so a caller cannot tell one from an
/// empty array. `jsToString` does read them.
///
/// The array is read again from `array.bits`, so no GC point may have run since `view` returned `array`. The words
/// appended are not rooted, and are stale after the next GC point.
void arrayElements(const View& array, std::vector<uint64_t>& out);

/// Sets `out` to the text of the string or array whose word is `valueBits`, in the manner of JavaScript's
/// `String(value)` and by the rules below, and returns true. For any other kind of value, a number included, returns
/// false and leaves `out` as it was.
///
/// `valueBits` must be as `view` requires. A JSON view of an array is read as that array.
///
/// The text of an array is that of its elements, separated by commas. A null element gives no text, a Bool `true` or
/// `false`, a number what JavaScript prints for it, a string itself, an object `[object Object]`, and an array its own
/// text by the same rule. Any other element gives no text.
///
/// Unlike in JavaScript, an array more than 256 deep gives no text, where the array `valueBits` is at depth 1. That
/// bounds the recursion.
bool jsToString(uint64_t valueBits, std::u16string& out);

} // namespace Elm::Kernel::JsonRead

#endif // ECO_JSONREAD_H
