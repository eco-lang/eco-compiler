//===- JsonMapping.hpp - JSON forms built at run time, and Json.Auto's mapping -===//
//
// `Json.Auto.encode` turns an Elm value of any type into a `Json.Value`. A value whose JSON is an array or object is
// not converted, with the exceptions that `fromTyped` gives. The result is instead a *JSON view*, which holds the value
// and its type id and is read as JSON when somebody looks inside. Everything that reads such a view must then agree on
// which JSON a typed value stands for. This component defines that mapping for C++ code that reads a typed value as
// JSON, and has the functions that do the reading. It also has functions that build the number, array, object and view
// forms of a `Json.Value`, which JsonValue.hpp describes. A *plain form* below is any form of a finished `Json.Value`
// but a view.
//
// The mapping is:
//
//   Bool, Int, Float, String    themselves, but a NaN Float is `null`
//   Char                        a string of that one character
//   ()                          `null`
//   a record                    an object with a member for each field, in the order of the field names; a field that
//                               is `Nothing` is present, as `null` or `[]`
//   Maybe                       `null` for `Nothing`, and the payload's JSON for `Just`; but `[]` and `[x]` if the
//                               payload's type is itself a Maybe, () or a Json.Value (`bracketsPayload`)
//   any other custom type       `{"tag":"C"}`, with a second member for a constructor with fields: `"contents":x` for
//                               one field, and `"contents":[x,y]` for more
//   List, Array, tuple, Set     an array, a Set's in the order of the Set
//   Dict                        an object if the keys are Strings, and otherwise an array of `[key,value]` pairs; in
//                               the order of the keys either way
//   Hash.Hashed                 the JSON of the value inside it, with the exceptions that `nodeOfSlot` gives
//   Json.Value                  itself
//   anything else               the *sentinel*, the object `{"$eco":"Json.Auto cannot encode <type>"}`
//
// The last row covers functions, Bytes, Dynamic, Witness and Type, the types that the type graph marks opaque
// (`tg::isOpaque`) or lists no constructors for, type variables, and a value that `tg::view` finds not to have the
// shape of its type.
//
// `Json.Auto`'s decoder (JsonExports.cpp in elm-kernel) and the `JsonMapping` class of eco/experimental's JVM kernel
// have code of their own for the mapping, which must be kept in agreement with this one.
//
// Reading goes through two types. A `Node` is one JSON value, which may come from the word of a `Json.Value` or from a
// typed value. A `Cursor` steps through the children of a node that is an array or object. Neither allocates on the Elm
// heap, so a view can be written out or compared without being expanded.
//
// Nodes, cursors and `Str`s can hold heap words and addresses, which are not rooted. Treat them as stale after the next
// GC point (HeapHelpers.hpp); a function here that takes one needs it to be current.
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

// ---- Constructors -----------------------------------------------------------------------------------------

/// Returns the Value of the number `v`, a `kInt`. A GC point.
HPointer makeInt(i64 v);

/// Returns the Value of the number `v`: a `kFloat`, even if `v` is a whole number, or null if `v` is NaN. A GC point
/// unless `v` is NaN.
HPointer makeFloat(f64 v);

/// Returns the array form of the `n` Values in `s` from slot `from` on, which must all be there. A GC point.
///
/// While it runs it may push onto `s`, so references into `s` are invalid afterwards. Its size is then what it was, and
/// its slots hold the same values, updated by any collection. The large-object threshold must be one that `chunkSize`
/// can be used with.
HPointer buildArrayForm(alloc::RootedSlots& s, size_t from, size_t n);

/// Returns the object form of `m` members. The values are in `s` from slot `from` on, followed by the `m` keys, in the
/// same order. A GC point.
///
/// The keys must be Strings, each present once, in the order JavaScript lists them (`jsMemberOrder`). Nothing here
/// checks that. `s` is used, and the large-object threshold restricted, as for `buildArrayForm`.
HPointer buildObjectForm(alloc::RootedSlots& s, size_t from, size_t m);

/// Returns the object form whose keys are the array form `keys` and whose values are the array form `values`. A GC
/// point; the function roots its arguments itself.
///
/// `keys` is not copied, so objects with the same keys can share one. The two must have equal lengths, and the keys
/// must be as `buildObjectForm` requires. Nothing here checks either.
HPointer buildObjectFormWithKeys(HPointer keys, HPointer values);

/// Returns a JSON view of `payload`, a value of the type `typeId`. A GC point; the function roots `payload` itself.
///
/// The JSON of the value must be an array or object. `payload` must be a heap word or an embedded constant, not the
/// bits of a raw Int, Float or Char, because the collector will treat it as a heap word. Nothing here checks either.
HPointer makeView(uint32_t typeId, HPointer payload);

/// Returns the Value of the typed value `s`, which is what `Json.Auto.encode` gives. It may collect.
///
/// A value whose JSON is an array or object gives a JSON view, made without converting its contents, except that a
/// plain array or object in a Json.Value is returned as it is, and a sentinel is built as a plain object. A null,
/// boolean, number or string gives a plain form. A `Just` that the mapping writes as its payload gives the Value of
/// the payload. The view made for a Maybe in a `Hash.Hashed` is read as a Maybe, not as the object that `nodeOfSlot`
/// gives for it.
///
/// If the result is a view, the slot that it is made from must be of kind 0, as `makeView` requires. Nothing here
/// checks that. A raw Int, Float or Char whose type is a custom type, because the compiler erased the constructor
/// around it, breaks this.
HPointer fromTyped(tg::Slot s);

/// Returns the array or object that the JSON view `viewWord` stands for as a plain form, expanded one level: each child
/// is the Value that `valueOf` gives for it. It may collect.
///
/// The members of an object are put in the order JavaScript lists them. For a Dict that can differ from the order of
/// the keys, in which a `Cursor` on the view gives them. If `viewWord` is a plain array or object, or a view of a
/// Json.Value that is one, returns that one. `viewWord` must not be a null, boolean, number or string, nor a view of a
/// value whose JSON is one.
HPointer expandView(uint64_t viewWord);

// ---- The mapping ------------------------------------------------------------------------------------------

/// Returns whether a Maybe whose payload is of the type `payload` is written as `[]` or `[x]`, rather than as `null`
/// or the payload's JSON. It is if the type is a Maybe, () or a Json.Value.
///
/// Other types whose JSON can be `null` are not among them. A Float is one, because a NaN is `null`, so `Just` of a NaN
/// reads the same as `Nothing`. The result is false for an id that is not `tg::valid`.
bool bracketsPayload(uint32_t payload);

/// Returns the type id of the payload of `id`, which must be `tg::valid` and a Maybe type, or `tg::kNoType` if the type
/// graph does not give one.
uint32_t maybePayloadType(uint32_t id);

/// A JSON string, read where it is.
///
/// `form` says where, and so which of the other members carry a meaning. `ofWord`, `ofUtf8` and `ofCodePoint` make one
/// of each form. A `Str` does not own what it refers to. By default it has the form `Word` and the word 0, which is not
/// the word of a String, so it must be set before it is read.
struct Str {
    /// `Word` is an Elm String, whose word is `word`; the Empty constant is "". `Utf8` is the `len` bytes of UTF-8 text
    /// at `utf8`, such as a field's name. `CodePoint` is the one code point `cp`, the value of a Char.
    enum class Form : uint8_t { Word, Utf8, CodePoint } form = Form::Word;
    uint64_t word = 0;           ///< Not rooted, so stale after the next GC point.
    const char* utf8 = nullptr;  ///< Must outlive the `Str`. Must not be null if the form is `Utf8`.
    size_t len = 0;
    uint32_t cp = 0;

    /// Returns the `Str` of the String whose word is `w`.
    static Str ofWord(uint64_t w) { Str s; s.word = w; return s; }
    /// Returns the `Str` of the UTF-8 text `p`, which ends with a null character, or of "" if `p` is null. The text is
    /// not copied.
    static Str ofUtf8(const char* p) {
        Str s;
        s.form = Form::Utf8;
        s.utf8 = p ? p : "";
        s.len = std::char_traits<char>::length(s.utf8);
        return s;
    }
    /// Returns the `Str` of the code point `c`.
    static Str ofCodePoint(uint32_t c) { Str s; s.form = Form::CodePoint; s.cp = c; return s; }
};

/// Appends the UTF-16 units of `s` to `out`.
void appendUnits(const Str& s, std::u16string& out);
/// Returns whether `a` and `b` hold the same UTF-16 units, whatever their forms.
bool strEqual(const Str& a, const Str& b);
/// Returns a number that is negative, zero or positive as `a` orders before, the same as or after `b`, by their UTF-16
/// units, as `StringOps::compare` orders Strings. Only the sign means anything.
int strCompare(const Str& a, const Str& b);
/// Returns the number of UTF-16 units of `s`.
size_t strLength(const Str& s);
/// Returns the state that `crc32c::update16` gives for the UTF-16 units of `s`, started from `crc32c::kEmpty`. It
/// depends only on the units, so a hash made from it is the same for every form of a string.
uint32_t strRaw(const Str& s);

/// Returns whether `s` and the String whose word is `word` hold the same UTF-16 units.
///
/// It answers as `strEqual` does, but if `s` is ASCII text in UTF-8 it compares the units in place, where `strEqual`
/// copies both strings first. That suits comparing the name of a field or constructor with a String.
bool strEqualWord(const Str& s, uint64_t word);

/// What a node is in JSON. A number is an `Int` or a `Float` by how it is held, so a `Float` may be a whole number.
/// `Other` is a word that `classify` takes for no Value, or a builder cell of an unfinished one.
enum class NodeKind : uint8_t { Null, Bool, Int, Float, String, Array, Object, Other };

/// One JSON value, read from the word of a `Json.Value` or from a typed value.
///
/// `kind` says what it is in JSON. For a null, boolean, number or string, the node holds the value itself. For an array
/// or object, `src` says where the children are, and a `Cursor` steps through them. By default a node is a null.
///
/// The words in `str`, `word`, `slot` and `slot2` are not rooted, so they are stale after the next GC point. Code that
/// must keep a node across one has to root them and put them back. A slot of a kind other than 0 holds raw bits, which
/// never go stale and must not be rooted. `nodeOfWord`, `nodeOfSlot` and `Cursor::next` make nodes.
struct Node {
    /// Where the node's contents are.
    enum class Src : uint8_t {
        Word,          ///< In the Value whose word is `word`: a plain array or object, or, for kind `Other`, any word.
        Typed,         ///< In the typed value `slot`, which the mapping makes an array or object.
        CtorContents,  ///< In the constructor `slot`: the array of its fields, the `"contents"` of its object.
        MaybeBox,      ///< The array `[]` or `[x]` that the Maybe `slot` stands for.
        DictPair,      ///< The array `[key,value]`, of the key `slot` and the value `slot2`.
        Sentinel,      ///< The sentinel object for the type `slot.type`.
        Scalar,        ///< In the node itself, which is a null, boolean, number or string.
    };
    Src src = Src::Scalar;
    NodeKind kind = NodeKind::Null;
    bool boolean = false;  ///< The value of a `Bool`.
    i64 integer = 0;       ///< The value of an `Int`.
    f64 number = 0.0;      ///< The value of a `Float`.
    Str str;               ///< The value of a `String`.
    uint64_t word = 0;     ///< `Word`: the word. A `String` held as an Elm String: the same word as in `str`. Else 0.
    tg::Slot slot;
    tg::Slot slot2;        ///< `DictPair`: the value. `MaybeBox`: the payload, if `just`.
    bool just = false;     ///< `MaybeBox`: whether the Maybe is a `Just`.
};

/// Returns the node of `w`, which must be 0, an embedded constant or a current heap word. A JSON view gives the node of
/// its typed value. What counts as which kind of Value is up to `classify`.
Node nodeOfWord(uint64_t w);

/// Returns the node of the typed value `s`, by the mapping. A Json.Value gives what `nodeOfWord` does, and a `Just`
/// that is written as its payload gives the payload's node.
///
/// A `Hash.Hashed` is read as the value inside it, with two exceptions: a Json.Value in one is a sentinel, and a Maybe
/// in one is an object with a `"tag"`, as other custom types are. A sentinel for the value inside one names the type of
/// the `Hash.Hashed`.
Node nodeOfSlot(tg::Slot s);

/// A position among the children of a node, moving from the first.
///
/// The children are the elements of an array or the members of an object. A plain object's members come in the order
/// they are stored, a record's in the order of the field names, and a Dict's in the order of the keys. Any other node
/// has no children.
///
/// It refers to the heap without rooting anything, so neither it nor a copy of it may be used after the next GC point.
class Cursor {
public:
    /// Starts at the first child of `n`, which is copied.
    explicit Cursor(const Node& n);
    /// Sets `*value` to the next child and returns true, or returns false at the end and leaves both arguments alone.
    ///
    /// For an object, `*key` is set to the member's key, unless `key` is null. For an array `*key` is left alone.
    /// `value` must not be null. The heap words written are stale after the next GC point. The text of a `Str` of form
    /// `Utf8` is good for as long as the type graph's strings are and the calling thread runs.
    bool next(Str* key, Node* value);

private:
    Node n_;
    // The number of children already returned, and of all. Not used where one of the cursors below keeps the position.
    uint32_t i_ = 0;
    uint32_t count_ = 0;
    tg::View v_;  // `Typed` and `CtorContents`: the view of `n_.slot`.
    // `Typed`: the position in a List, an Array, and a Dict or Set. At most one is set.
    std::optional<tg::ListCursor> list_;
    std::optional<tg::ArrayCursor> array_;
    std::optional<tg::DictCursor> dict_;
    bool stringKeys_ = false;  // Whether `dict_` walks a Dict that is written as an object.
    // `Word`: the array forms of the keys and of the values or elements. In the heap, not rooted. `keys_` is null for
    // an array, and both are null for any other node.
    const Custom* keys_ = nullptr;
    const Custom* values_ = nullptr;
};

/// Returns the Value of the node `n`. It may collect.
///
/// A `Word` node gives its word. A null, boolean, number or string gives its plain form. A `Typed` or `MaybeBox` node
/// gives a JSON view of the value in `slot`, whose kind must be 0, as `makeView` requires. The view made for a Maybe
/// that was in a `Hash.Hashed` is read as a Maybe, not as the object that `n` is. The other arrays, the fields of a
/// constructor and a Dict's pair, give a plain array, expanded one level as `expandView` does. A sentinel gives a plain
/// object.
HPointer valueOf(const Node& n);

/// Returns whether the Values `a` and `b` are the same JSON, a JSON view being read as the JSON it stands for.
///
/// Numbers are compared by value, as `numbersEqual` does, strings by their units, and arrays in order. Objects are
/// equal if they have the same keys with equal values, in any order.
///
/// `other` decides for two words that are both of kind `Other`, unless they are the same word, which is equal to
/// itself. A word of kind `Other` is unequal to any Value. `other` must not be null or run a GC point. The function
/// allocates no Elm objects, and uses C++ memory instead of recursion, however deep the Values are.
bool equal(uint64_t a, uint64_t b, bool (*other)(uint64_t, uint64_t));

}  // namespace json
}  // namespace Elm

#endif  // ECO_JSON_MAPPING_H
