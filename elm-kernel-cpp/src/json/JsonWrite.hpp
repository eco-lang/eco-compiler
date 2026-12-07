//===- JsonWrite.hpp - JSON text of a Json.Value, as JSON.stringify writes it -===//
//
// The writer behind `Json.Encode.encode`, outgoing ports and Json.Auto: it walks a `Json.Value` (the forms of
// `allocator/JsonValue.hpp`) with an explicit stack and appends its text to a `std::string` as JavaScript's
// `JSON.stringify(value, null, indent)` writes it. plans/json-value-native-representation.md.
//
// It reads Strings in any form and allocates nothing on the Elm heap, so it may hold raw heap addresses for
// the whole walk.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_WRITE_H
#define ECO_JSON_WRITE_H

#include <cstdint>
#include <string>

namespace Elm::Kernel::JsonWrite {

/// Appends the text of the Value word `bits` to `out` as UTF-8. `indent` (clamped to 0..10) above 0 puts
/// each element and member on its own line, indented `indent` spaces per level, with ": " after a key; 0
/// writes no whitespace. A Float is written as `Number.prototype.toString` writes it, +-Infinity as `null`;
/// an Int in full (eco keeps all 64 bits). A String's lone surrogate is written `\udxxx`. A word that is no
/// Value form (a user value passed through `Json.wrap`) is written `null`.
void write(uint64_t bits, int indent, std::string& out);

/// Appends the Elm String word `bits` (any form; the Empty constant is "") to `out` as a JSON string literal.
void writeString(uint64_t bits, std::string& out);

/// Appends the `n` UTF-16 units at `u` to `out` as a JSON string literal.
void writeUnits(const uint16_t* u, size_t n, std::string& out);

}  // namespace Elm::Kernel::JsonWrite

#endif  // ECO_JSON_WRITE_H
