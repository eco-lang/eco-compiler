//===- JsonWrite.hpp - JSON text of a Json.Value, as JSON.stringify writes it -===//
//
// In elm/json, `Json.Encode.encode` returns the text that JavaScript's `JSON.stringify(value, null, indent)` gives.
// This component produces that text in C++. It reads a `Json.Value` where it lies in the Elm heap, in any of the
// forms that `allocator/JsonValue.hpp` defines, and appends the text to a `std::string` of the caller's.
//
// One of those forms is the *JSON view*, an Elm value of some type that stands for a JSON array or object. A view is
// written as the JSON that `allocator/JsonMapping.hpp` gives for it, without being converted first.
//
// The text differs from that of `JSON.stringify` in these cases:
//
// - An Int is written with all of its digits, where a JavaScript number may be rounded beyond 2^53.
// - Where a view has a Dict with String keys, the members come in the order of the keys as Strings. JavaScript would
//   put the keys that are array indexes, such as "9" and "10", first and in numeric order.
//
// Nothing here allocates on the Elm heap, so no function is a GC point (HeapHelpers.hpp), and the raw heap addresses
// that a walk holds stay good until it ends. The words passed in must be current. The nesting of arrays and objects is
// followed with a stack in C++ memory, not by recursion.
//
// If C++ memory runs out, the exception, such as `std::bad_alloc`, leaves the function, and `out` may already have part
// of the text.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_WRITE_H
#define ECO_JSON_WRITE_H

#include <cstdint>
#include <string>

namespace Elm::Kernel::JsonWrite {

/// Appends the JSON text of the Value whose word is `bits` to `out`, as UTF-8. `bits` must be 0, an embedded constant
/// or a current heap word.
///
/// `indent` is clamped to the range 0 to 10. If it is 0, the text has no whitespace between tokens. Otherwise each
/// element and member is on a line of its own, indented by `indent` spaces for each level, with a space after the colon
/// of a member. An empty array or object is `[]` or `{}` either way.
///
/// An Int is written in full. A Float is written as JavaScript's `Number.prototype.toString` writes it, with the fewest
/// digits that read back as the same number, except that an infinity or NaN is `null`. Strings are written as by
/// `writeString`.
///
/// A word that `json::classify` takes for no Value is written as `null`, at any depth, and so is a builder cell of an
/// array or object that `Json.wrap` has not finished. Not every value of another Elm type is recognised as such: `()`,
/// for one, has the word of the empty String and is written as `""`.
void write(uint64_t bits, int indent, std::string& out);

/// Appends the Elm String whose word is `bits` to `out` as a JSON string literal in UTF-8, with its quotes. The String
/// may be in any form, and the Empty constant is written as `""`.
///
/// The characters `"` and `\` and those below U+0020 are escaped, with the short escapes such as `\n` where JSON has
/// one. A surrogate that is not part of a pair is written as an escape, such as `\ud800`, because UTF-8 cannot hold
/// it. Every other character is written as itself.
///
/// `bits` must be the word of a String; nothing here checks it.
void writeString(uint64_t bits, std::string& out);

/// Appends the `n` UTF-16 units at `u` to `out` as a JSON string literal, escaped as `writeString` does. `u` may be
/// null if `n` is 0.
void writeUnits(const uint16_t* u, size_t n, std::string& out);

}  // namespace Elm::Kernel::JsonWrite

#endif  // ECO_JSON_WRITE_H
