//===- JsonMapping.hpp - JSON forms built at run time, and Json.Auto's mapping -===//
//
// Two things every Json.Value reader and builder shares (plans/json-value-native-representation.md, HEAP_093):
//
//  1. Constructors of the Value forms of JsonValue.hpp: numbers, array and object forms, JSON views.
//
//  2. Json.Auto's JSON mapping, the one definition of the JSON a typed value stands for (decisions O1-O4):
//       records       objects keyed by field name, in name order; a `Nothing` field is `null`
//       Maybe         `null` or the value; `[]`/`[x]` when the payload can itself be null (a Maybe, unit, a Value)
//       custom types  {"tag":"C"}, {"tag":"C","contents":x}, {"tag":"C","contents":[x,y]} (aeson's encoding)
//       Dict          an object for String keys, else an array of [key, value] pairs, in key order
//       List, Array, tuples, Set   arrays (Set in its order); unit `null`; Char a one-character string
//       Bool, Int, Float, String   themselves; a NaN Float `null`
//       Json.Value    itself
//       anything without JSON (a function, a kernel type, Dynamic, Witness, Type, Bytes)
//                     the sentinel object {"$eco":"Json.Auto cannot encode <type>"}
//     A `Node` is one JSON node of either kind of input, a Value word or a typed value (a JSON view's
//     contents), read without allocating; `Cursor` walks a node's children. The writer, `JsonRead`, `==`,
//     the value hash and the decoder all read views through these, and nothing else knows the mapping.
//
// Nodes and cursors hold raw heap words: they are valid until the next allocation, like everything the type
// graph walker returns (TypeGraph.hpp).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_MAPPING_H
#define ECO_JSON_MAPPING_H

#include "JsonValue.hpp"
#include "RootedSlots.hpp"
#include "TypeGraph.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace Elm {
namespace json {

// ---- Constructors (each a GC point) -----------------------------------------------------------------------

/// An Int Value.
HPointer makeInt(i64 v);

/// A Float Value, or null for NaN, which JSON cannot hold: every Float-to-Value path goes through here.
HPointer makeFloat(f64 v);

/// The array form of the `n` rooted values of `s` from `from`; leaves `s` as it found it.
HPointer buildArrayForm(alloc::RootedSlots& s, size_t from, size_t n);

/// The object form of `m` members: values `s[from, from + m)`, keys `s[from + m, from + 2m)`, in order (already
/// in JavaScript's order, each key once). Leaves `s` as it found it.
HPointer buildObjectForm(alloc::RootedSlots& s, size_t from, size_t m);

/// The object form of the keys array form `keys` (one already made, shared by objects of one shape) and the
/// values array form `values`, both rooted across the allocation.
HPointer buildObjectFormWithKeys(HPointer keys, HPointer values);

/// A JSON view of the typed value `(typeId, payload)`, whose JSON must be an array or object.
HPointer makeView(uint32_t typeId, HPointer payload);

/// The Value of the typed value `s` (`Json.Auto.encode`): a Value field as itself; null, booleans, numbers and
/// strings as those plain forms (NaN null); the sentinel as a plain object; any other array or object as a
/// JSON view (`json::kView`) of `s`, after peeling the Maybe layers the mapping writes plainly.
HPointer fromTyped(tg::Slot s);

/// The one level of the JSON view `viewWord` as a plain array or object form, whose children are Values
/// again (a typed container a view of its own type, anything else its plain form). For a decoder reading a
/// view one level at a time.
HPointer expandView(uint64_t viewWord);

// ---- The mapping ------------------------------------------------------------------------------------------

/// Whether a Maybe of the type `payload` writes `[]`/`[x]` rather than `null`/the value: when the payload can
/// itself be null (a Maybe, unit or a Value; decision O2).
bool bracketsPayload(uint32_t payload);

/// The payload type of the Maybe type `id`, or `tg::kNoType`.
uint32_t maybePayloadType(uint32_t id);

/// A JSON string read in place: a String word (the Empty constant is ""), UTF-8 text from the type table (a
/// constructor or field name, a literal key, a sentinel message), or one code point (a Char).
struct Str {
    enum class Form : uint8_t { Word, Utf8, CodePoint } form = Form::Word;
    uint64_t word = 0;
    const char* utf8 = nullptr;
    size_t len = 0;
    uint32_t cp = 0;

    static Str ofWord(uint64_t w) { Str s; s.word = w; return s; }
    static Str ofUtf8(const char* p) {
        Str s;
        s.form = Form::Utf8;
        s.utf8 = p ? p : "";
        s.len = std::char_traits<char>::length(s.utf8);
        return s;
    }
    static Str ofCodePoint(uint32_t c) { Str s; s.form = Form::CodePoint; s.cp = c; return s; }
};

/// Appends the UTF-16 units of `s` to `out`.
void appendUnits(const Str& s, std::u16string& out);
/// Whether two strings hold the same units, and their order by units (as `StringOps::compare`).
bool strEqual(const Str& a, const Str& b);
int strCompare(const Str& a, const Str& b);
/// The number of UTF-16 units of `s`, and the CRC32C raw state of them (`crc32c::update16` from `kEmpty`), so a
/// string hashes alike whatever its form (ValueHash.cpp).
size_t strLength(const Str& s);
uint32_t strRaw(const Str& s);

/// Whether the mapping string `s` and the String word `word` hold the same units, without allocating on any heap
/// when `s` is ASCII UTF-8 or a word (a field or constructor name against a decoder's field name).
bool strEqualWord(const Str& s, uint64_t word);

enum class NodeKind : uint8_t { Null, Bool, Int, Float, String, Array, Object, Other };

/// One JSON node.
struct Node {
    enum class Src : uint8_t {
        Word,          // a Value word that is no view
        Typed,         // a typed value (`slot`): an array or object by the mapping
        CtorContents,  // the arguments of the constructor value `slot`, as an array
        MaybeBox,      // `[]` or `[payload]` for the Maybe value `slot` (`just`, payload `slot2`)
        DictPair,      // `[key, value]`: `slot` and `slot2`
        Sentinel,      // {"$eco": "Json.Auto cannot encode <type>"} for the type `slot.type`
        Scalar,        // a null, boolean, number or string read from a typed value
    };
    Src src = Src::Scalar;
    NodeKind kind = NodeKind::Null;
    bool boolean = false;
    i64 integer = 0;
    f64 number = 0.0;
    Str str;
    uint64_t word = 0;  // Word: the Value word (also a scalar's word when it has one: strings)
    tg::Slot slot;
    tg::Slot slot2;
    bool just = false;
};

/// The node of the Value word `w` (a JSON view gives the node of its typed value).
Node nodeOfWord(uint64_t w);

/// The node of the typed value `s`.
Node nodeOfSlot(tg::Slot s);

/// Walks the children of an array or object node, in order (an object's members by key, in its output
/// order: a record's in field-name order, a Dict's in key order, a parsed object's in JavaScript's order).
class Cursor {
public:
    explicit Cursor(const Node& n);
    /// Sets `value`, and `key` for an object, to the next child and returns true, or returns false.
    bool next(Str* key, Node* value);

private:
    Node n_;
    uint32_t i_ = 0;
    uint32_t count_ = 0;
    tg::View v_;
    std::optional<tg::ListCursor> list_;
    std::optional<tg::ArrayCursor> array_;
    std::optional<tg::DictCursor> dict_;
    bool stringKeys_ = false;
    const Custom* keys_ = nullptr;
    const Custom* values_ = nullptr;
};

/// The Value of the node `n`, whose words must be current: a Value word as itself, a scalar as its plain form, a
/// typed array or object as a JSON view, a synthetic array (constructor arguments, `[]`/`[x]`, a Dict pair) as one
/// plain level. A GC point.
HPointer valueOf(const Node& n);

/// `==` on two Value words, as JSON's instance equality (HEAP_093), views included. `other` compares two
/// words that are no Value form (user values passed through `Json.wrap`).
bool equal(uint64_t a, uint64_t b, bool (*other)(uint64_t, uint64_t));

}  // namespace json
}  // namespace Elm

#endif  // ECO_JSON_MAPPING_H
