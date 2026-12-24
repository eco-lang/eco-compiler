//===- JsonValue.hpp - The heap forms of elm/json's Json.Value -------------===//
//
// An elm/json `Json.Value` can be made in several ways, by the parser, by Json.Encode and by Json.Auto among others,
// and is read by code that does not know which of them made it. This file is the one definition of the heap forms
// they all use in the C++ runtime, with the functions that recognise and read those forms. `JsonMapping.hpp` has
// functions that build the number, array, object and view forms on the Elm heap.
//
// The forms are:
//
//   null                  the null-cons word of index `kNull`, an embedded constant
//   true, false           the True and False constants
//   a number              a `kInt` Custom of one raw Int, or a `kFloat` Custom of one raw Float
//   a string              the Elm String itself, in any of its forms; the Empty constant is ""
//   an array              an *array form*: a `kArray` Custom of one ElmArray of Values, or, for more than
//                         `chunkSize()` elements, a `kArrayChunked` Custom {ElmArray of chunks, raw Int count},
//                         where each chunk is an ElmArray of Values and all chunks but the last are of one length
//   an object             a `kObject` Custom {keys, values} of two array forms of equal length
//   a JSON view           a `kView` Custom {raw Int type id, value}, made by Json.Auto: an Elm value of that type,
//                         standing for the JSON array or object it maps to
//
// Whoever builds a Value must keep three rules, which nothing here checks:
//
// - *Numbers.* A `kInt` cannot hold -0, a fraction or a number outside the range of an i64, so each of those is a
//   `kFloat`. The reverse does not hold: a `kFloat` may be a whole number that a `kInt` could hold, such as a parsed
//   `1.0`. `floatIsInt` finds those, but it is false for -0, which a reader that wants an integer must test for
//   itself. A `kFloat` may be an infinity. NaN is stored as null.
// - *Objects.* The keys are Strings, each present once, in the order JavaScript lists them: array-index keys
//   (`arrayIndexOf`) ascending, then the others in insertion order. `jsMemberOrder` works that order out.
// - *Arrays.* An array is split into chunks so that the ElmArrays that hold its elements stay below the large-object
//   threshold. The ElmArray of chunks is not split, however many chunks there are.
//
// Json.Encode builds an array or object one element at a time, as a chain of *builder cells*, newest first:
// `kEncArrayCell` {value, rest} or `kEncObjectCell` {key, value, rest}, ending in a cell of its own kind,
// `kEncArrayEnd` or `kEncObjectEnd`. `Json.wrap` turns the finished chain into an array or object, so a finished
// Value has no builder cells.
//
// The Custom forms have reserved constructor tags (`CTOR_RESERVED_MIN` in Heap.hpp), which no constructor of an Elm
// program has, so code that has no type to go by, such as `==`, can still recognise them. The other forms are ordinary
// words, which do not by themselves show that they are Values.
//
// No function here is a GC point. The raw pointers and heap words that they take and return must be treated as stale
// after the next GC point (HeapHelpers.hpp).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JSON_VALUE_H
#define ECO_JSON_VALUE_H

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "StringOps.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Elm {
namespace json {

/// The index of the null-cons word that is JSON null. A constructor without fields that is declared at this index in an
/// Elm type can have the same word.
constexpr u16 kNull = 100;
/// The tag of a number held as one raw Int.
constexpr u16 kInt = 0xFFF0;
/// The tag of a number held as one raw Float, which may be a whole number but not NaN.
constexpr u16 kFloat = 0xFFF1;
/// The tag of an array held in one ElmArray, its one field.
constexpr u16 kArray = 0xFFF2;
/// The tag of an array held in chunks: an ElmArray of ElmArrays, and the number of elements as a raw Int.
constexpr u16 kArrayChunked = 0xFFF3;
/// The tag of an object: its keys and its values, each in array form.
constexpr u16 kObject = 0xFFF4;
/// The tag of a JSON view: a type id as a raw Int, and a value of that type.
constexpr u16 kView = 0xFFF5;
/// The tag of a builder cell that adds an element to an array: the element, and the rest of the chain.
constexpr u16 kEncArrayCell = 0xFFF6;
/// The tag of a builder cell that adds a member to an object: the key, the value, and the rest of the chain.
constexpr u16 kEncObjectCell = 0xFFF7;
/// The tag of the end of an array's chain of builder cells. Its one field is a unit, there only because a
/// Custom without fields must not be allocated.
constexpr u16 kEncArrayEnd = 0xFFF8;
/// The tag of the end of an object's chain of builder cells. It has a unit field, as `kEncArrayEnd` does.
constexpr u16 kEncObjectEnd = 0xFFF9;

/// The constructor index of a Json.Auto decoder, a Custom whose one field is a type id as a raw Int.
///
/// It is not the tag of a Value. It numbers one more kind of elm/json decoder, after the `DEC_*` constants, 0 to 22,
/// that elm-kernel's JsonExports.cpp defines for the others, and must differ from all of them.
constexpr u16 kDecAuto = 23;

static_assert(kInt == CTOR_RESERVED_MIN, "the Json block starts the reserved range (Heap.hpp)");
static_assert(kEncObjectEnd < CTOR_DYNAMIC, "the Json block ends below CTOR_DYNAMIC");

/// Returns whether `ctor` is one of the ten tags from `kInt` to `kEncObjectEnd`. That includes the builder cells; the
/// tags of finished Values are those up to `kView`.
inline bool isJsonCtor(u32 ctor) { return ctor >= kInt && ctor <= kEncObjectEnd; }

/// Returns the word of JSON null.
inline uint64_t nullWord() { return nullConsWordFor(kNull); }

/// Returns whether the word `bits` is JSON null.
inline bool isNull(uint64_t bits) { return isNullConsBits(bits) && nullConsTagBits(bits) == kNull; }

/// What `classify` finds a word to be: one of the forms of a Value, a builder cell, or neither.
///
/// `Int` and `Float` say how a number is held, not whether it is whole. `View` is a JSON view, whose JSON is an array
/// or object that its type decides. `Builder` is a builder cell. `Other` is any word that `classify` takes for none
/// of these. A word of another Elm type can be taken for one of them, as `()` is for a String.
enum class Kind : uint8_t { Null, Bool, Int, Float, String, Array, Object, View, Builder, Other };

/// Returns the kind of the word `bits`, which must be 0, an embedded constant or a current heap word. 0 is `Other`.
///
/// If `obj` is not null, `*obj` is set to the word's object when that is a Custom, even one that is `Other`, and to
/// null otherwise. The pointer is stale after the next GC point.
///
/// A boxed Int or Float (`ElmInt`, `ElmFloat`) is read as a number too, although it is not a form of a Value and
/// `Json.wrap` converts one. Empty, True and False are recognised whatever constructor index the word carries, so a
/// spare word (`spareWordFor`) is read as a String.
inline Kind classify(uint64_t bits, const Custom** obj = nullptr) {
    if (obj) *obj = nullptr;
    if (bits == 0) return Kind::Other;
    if (isConstantBits(bits)) {
        HPointer h = hpFromBits(bits);
        if (alloc::isBoolConst(h)) return Kind::Bool;
        if (isEmptyBits(bits)) return Kind::String;
        if (isNull(bits)) return Kind::Null;
        return Kind::Other;
    }
    void* p = Allocator::resolveFast(hpFromBits(bits));
    Header* h = static_cast<Header*>(p);
    if (h->tag == Tag_Custom) {
        const Custom* c = static_cast<const Custom*>(p);
        if (obj) *obj = c;
        switch (c->ctor) {
        case kInt: return Kind::Int;
        case kFloat: return Kind::Float;
        case kArray:
        case kArrayChunked: return Kind::Array;
        case kObject: return Kind::Object;
        case kView: return Kind::View;
        case kEncArrayCell:
        case kEncObjectCell:
        case kEncArrayEnd:
        case kEncObjectEnd: return Kind::Builder;
        default: return Kind::Other;
        }
    }
    if (alloc::isString(p)) return Kind::String;
    if (h->tag == Tag_Int) return Kind::Int;
    if (h->tag == Tag_Float) return Kind::Float;
    return Kind::Other;
}

/// Returns the Int that `bits` holds. `classify` must give `Kind::Int` for `bits`; nothing here checks it.
inline i64 intOf(uint64_t bits) {
    void* p = Allocator::resolveFast(hpFromBits(bits));
    if (static_cast<Header*>(p)->tag == Tag_Int) return static_cast<ElmInt*>(p)->value;
    return static_cast<const Custom*>(p)->values[0].i;
}

/// Returns the Float that `bits` holds. `classify` must give `Kind::Float` for `bits`; nothing here checks it.
inline f64 floatOf(uint64_t bits) {
    void* p = Allocator::resolveFast(hpFromBits(bits));
    if (static_cast<Header*>(p)->tag == Tag_Float) return static_cast<ElmFloat*>(p)->value;
    return static_cast<const Custom*>(p)->values[0].f;
}

/// Returns the number of elements of `arr`, which must be an array form of at most `UINT32_MAX` elements; nothing
/// here checks it.
inline u32 arrayLength(const Custom* arr) {
    if (arr->ctor == kArrayChunked) return static_cast<u32>(arr->values[1].i);
    return static_cast<ElmArray*>(Allocator::resolveFast(arr->values[0].p))->length;
}

/// Returns the word of element `i` of `arr`, which must be an array form. `i` must be less than `arrayLength(arr)`;
/// nothing here checks it. The word is stale after the next GC point.
inline uint64_t arrayAt(const Custom* arr, u32 i) {
    ElmArray* top = static_cast<ElmArray*>(Allocator::resolveFast(arr->values[0].p));
    if (arr->ctor != kArrayChunked) return hpBits(top->elements[i].p);
    // The chunk length is read from chunk 0, which is full. `chunkSize()` follows the current configuration, which need
    // not be the one the array was built under.
    const u32 F = static_cast<ElmArray*>(Allocator::resolveFast(top->elements[0].p))->length;
    ElmArray* chunk = static_cast<ElmArray*>(Allocator::resolveFast(top->elements[i / F].p));
    return hpBits(chunk->elements[i % F].p);
}

/// Returns the array form that holds the keys of `obj`, which must be a `kObject`. The pointer is stale after the next
/// GC point.
inline const Custom* objectKeys(const Custom* obj) {
    return static_cast<const Custom*>(Allocator::resolveFast(obj->values[0].p));
}
/// Returns the array form that holds the values of `obj`, which must be a `kObject`, in the order of the keys. The
/// pointer is stale after the next GC point.
inline const Custom* objectValues(const Custom* obj) {
    return static_cast<const Custom*>(Allocator::resolveFast(obj->values[1].p));
}

/// Returns the number of members of `obj`, which must be a `kObject`.
inline u32 objectSize(const Custom* obj) { return arrayLength(objectKeys(obj)); }

/// Returns the most elements an ElmArray can hold while its size stays below the allocator's large-object threshold.
/// An array of more elements is stored in chunks of this many, of which the last may have fewer.
///
/// The result is usable only for a threshold of at least 25 bytes, which leaves room for one element. The heap
/// configuration may be given a smaller one, and nothing here checks it.
inline size_t chunkSize() {
    return (Allocator::instance().getLargeObjectThreshold() - 1 - sizeof(ElmArray)) / sizeof(Unboxable);
}

/// Returns whether an Int can hold exactly the number `d`: it is whole, it is in the range of an i64, and it is not -0.
/// If so, writes that Int to `*out`; otherwise leaves `*out` as it was. `out` must not be null.
inline bool floatIsInt(f64 d, i64* out) {
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return false;  // also NaN
    if (std::trunc(d) != d) return false;
    if (d == 0.0 && std::signbit(d)) return false;
    *out = static_cast<i64>(d);
    return true;
}

/// Returns the object of `bits`, which must be the word of a String, or null for the Empty constant. The pointer is
/// stale after the next GC point.
///
/// Any other embedded constant gives null too, so null means "" only when `bits` is known to be a String.
inline void* stringObj(uint64_t bits) {
    if (isConstantBits(bits)) return nullptr;
    return Allocator::resolveFast(hpFromBits(bits));
}

/// Returns whether `a` and `b`, which must be the words of Strings, hold the same UTF-16 units, whatever their forms.
/// The Empty constant equals any String of length 0.
inline bool stringsEqual(uint64_t a, uint64_t b) {
    if (a == b) return true;
    void* pa = stringObj(a);
    void* pb = stringObj(b);
    if (!pa || !pb) return StringOps::length(pa ? pa : pb) == 0;
    return StringOps::equal(pa, pb);
}

/// Compares `a` and `b`, which must be the words of Strings, by their UTF-16 units, and returns a number of which
/// only the sign means anything. The sign is that of `StringOps::compare`, with the same limit on the lengths. The
/// Empty constant equals any String of length 0.
inline int stringsCompare(uint64_t a, uint64_t b) {
    void* pa = stringObj(a);
    void* pb = stringObj(b);
    if (pa && StringOps::length(pa) == 0) pa = nullptr;
    if (pb && StringOps::length(pb) == 0) pb = nullptr;
    return StringOps::compare(pa, pb);
}

/// Returns a hash of the UTF-16 units of `bits`, which must be the word of a String. Strings with the same units have
/// the same hash, whatever their forms.
///
/// It is for grouping the keys of one object while that object is built. Different keys can have the same hash, so the
/// caller must still compare them. It must not be stored in a value: it is neither the hash that ValueHash.hpp gives a
/// String nor the state that a String's hash slot holds.
inline uint64_t stringKeyHash(uint64_t bits) {
    // The step is FNV-1a's, taken once for each unit rather than each byte. The start is not FNV-1a's standard 64-bit
    // offset basis, which is 14695981039346656037.
    uint64_t h = 1469598103934665603ull;
    void* p = stringObj(bits);
    if (!p) return h;
    StringOps::forEachSegmentEx(
        p,
        [&](const u16* u, size_t n) {
            for (size_t i = 0; i < n; ++i) h = (h ^ u[i]) * 1099511628211ull;
        },
        [&](const u8* b, size_t n) {
            for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
        });
    return h;
}

/// Returns whether the key of `n` units at `u` is an array index, and if so writes its number to `index`; otherwise
/// leaves `index` as it was.
///
/// An array index is a decimal number from 0 to 4294967294 without leading zeros. A JavaScript object lists the keys of
/// this form first, in numeric order. `Unit` must be an integer type that holds one ASCII byte or UTF-16 unit. `u` may
/// be null if `n` is 0.
template <class Unit>
inline bool arrayIndexOf(const Unit* u, size_t n, uint64_t& index) {
    if (n == 0 || n > 10) return false;
    if (n > 1 && u[0] == '0') return false;
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (u[i] < '0' || u[i] > '9') return false;
        v = v * 10 + static_cast<uint64_t>(u[i] - '0');
    }
    if (v > 4294967294ull) return false;
    index = v;
    return true;
}

/// Returns whether `bits`, which must be the word of a String, is an array index as `arrayIndexOf` defines it, and if
/// so writes its number to `index`; otherwise leaves `index` as it was.
inline bool stringArrayIndex(uint64_t bits, uint64_t& index) {
    void* p = stringObj(bits);
    if (!p) return false;
    const i64 n = StringOps::length(p);
    if (n == 0 || n > 10) return false;
    u16 buf[10];
    size_t at = 0;
    StringOps::forEachSegmentEx(
        p,
        [&](const u16* u, size_t k) {
            for (size_t i = 0; i < k && at < 10; ++i) buf[at++] = u[i];
        },
        [&](const u8* b, size_t k) {
            for (size_t i = 0; i < k && at < 10; ++i) buf[at++] = b[i];
        });
    return arrayIndexOf(buf, at, index);
}

/// The entry in the `index` argument of `jsMemberOrder` for a key that is not an array index.
constexpr uint64_t kNoIndex = ~uint64_t{0};

/// Works out the members of the object that JavaScript makes from `n` (key, value) pairs, given in insertion order, and
/// returns whether they differ from the pairs as given.
///
/// A key given more than once keeps its first position and takes its last value. Array-index keys come before the
/// others, ascending. When the result is true, `keyFrom` and `valueFrom` have one entry for each member, in order:
/// the positions, counted from 0, of the pairs that its key and its value come from. When it is false, the pairs are
/// already the members in order, and both are empty.
///
/// `keyId[i]` identifies the key of pair i: equal keys must have equal ids, and different keys different ids.
/// `index[i]` is that key's array index, or `kNoIndex`. Both arrays must have `n` entries, and may be null only if
/// `n` is 0. `n` must be at most `UINT32_MAX`. The function allocates C++ memory in proportion to `n` and to the
/// largest id, so ids should be small.
inline bool jsMemberOrder(const uint32_t* keyId, const uint64_t* index, size_t n, std::vector<uint32_t>& keyFrom,
                          std::vector<uint32_t>& valueFrom) {
    keyFrom.clear();
    valueFrom.clear();
    uint32_t maxId = 0;
    bool anyIndex = false;
    for (size_t i = 0; i < n; ++i) {
        maxId = std::max(maxId, keyId[i]);
        anyIndex |= index[i] != kNoIndex;
    }
    // For each key id, its first and last pair. In `first`, `UINT32_MAX` marks an id that no pair has had yet.
    std::vector<uint32_t> first(static_cast<size_t>(maxId) + 1, UINT32_MAX), last(static_cast<size_t>(maxId) + 1);
    bool repeat = false;
    for (size_t i = 0; i < n; ++i) {
        uint32_t& f = first[keyId[i]];
        if (f == UINT32_MAX) f = static_cast<uint32_t>(i);
        else repeat = true;
        last[keyId[i]] = static_cast<uint32_t>(i);
    }
    if (!repeat && !anyIndex) return false;
    std::vector<uint32_t> order;  // first occurrences, insertion order
    order.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (first[keyId[i]] == i) order.push_back(static_cast<uint32_t>(i));
    if (anyIndex) {
        std::stable_partition(order.begin(), order.end(), [&](uint32_t i) { return index[i] != kNoIndex; });
        size_t k = 0;
        while (k < order.size() && index[order[k]] != kNoIndex) ++k;
        std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(k),
                  [&](uint32_t a, uint32_t b) { return index[a] < index[b]; });
    }
    if (!repeat) {
        bool same = true;
        for (size_t i = 0; i < order.size() && same; ++i) same = order[i] == i;
        if (same) return false;
    }
    keyFrom = order;
    valueFrom.resize(order.size());
    for (size_t i = 0; i < order.size(); ++i) valueFrom[i] = last[keyId[order[i]]];
    return true;
}

/// Returns whether two numbers are equal as numbers. The first is `ai` if `aIsInt` and otherwise `af`, and the second
/// is `bi` if `bIsInt` and otherwise `bf`; the other argument of each pair is ignored.
///
/// An Int and a Float are compared exactly, with no rounding of the Int. -0 equals 0, an infinity equals itself, and
/// NaN equals nothing.
inline bool numbersEqual(bool aIsInt, i64 ai, f64 af, bool bIsInt, i64 bi, f64 bf) {
    if (aIsInt && bIsInt) return ai == bi;
    if (!aIsInt && !bIsInt) return af == bf;
    i64 asInt;
    const f64 f = aIsInt ? bf : af;
    const i64 i = aIsInt ? ai : bi;
    if (f == 0.0) return i == 0;  // `floatIsInt` refuses -0.
    return floatIsInt(f, &asInt) && asInt == i;
}

}  // namespace json
}  // namespace Elm

#endif  // ECO_JSON_VALUE_H
