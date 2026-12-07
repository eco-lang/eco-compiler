//===- JsonValue.hpp - The heap forms of elm/json's Json.Value -------------===//
//
// One representation of a `Json.Value`, built by Json.Encode, by the parser and by Json.Auto alike, and read
// by every reader: the decoder interpreter, the writer, `json/JsonRead` (HtmlWriter, VirtualDom), `==`
// (elm-kernel-cpp core/Utils.cpp) and the value hash (ValueHash.cpp). plans/json-value-native-representation.md
// and HEAP_093 describe it:
//
//   null                  the null-cons word of `kNull` (100), an embedded constant
//   true, false           the True and False constants
//   a number              `kInt` Custom, one unboxed Int: an integer that fits i64 (not -0);
//                         `kFloat` Custom, one unboxed Float: any other number (-0, fractions, +-Infinity).
//                         NaN is never a Value: every Float-to-Value path makes it null (`floatOrNull`)
//   a string              the Elm String itself, of any form; the Empty constant is ""
//   an array              `kArray` Custom, one boxed ElmArray of values; above `chunkSize()` elements a
//                         `kArrayChunked` Custom: an ElmArray of chunk ElmArrays and the count (Int)
//   an object             `kObject` Custom, two boxed fields: the keys and the values, each an array form
//                         as above, members in JavaScript's order (array-index keys ascending, then
//                         insertion order), each key once
//   a typed value         `kView` Custom (Json.Auto): the type id (Int) and the value, whose JSON is an
//                         array or object
//
// Json.Encode's builders make `kEncArrayCell {value, rest}`, `kEncObjectCell {key, value, rest}` and the
// one-field `kEncArrayEnd`/`kEncObjectEnd {unit}` (HEAP_044 forbids zero-field Customs), newest first;
// `Json.wrap` finishes them, so they never escape it.
//
// Every Custom form has a constructor tag in 0xFFF0-0xFFF9, reserved (Heap.hpp `CTOR_RESERVED_MIN`), so `==`,
// the hash and `wrap` recognise a Value without its type. Nothing here allocates.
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

constexpr u16 kNull = 100;            // null-cons
constexpr u16 kInt = 0xFFF0;
constexpr u16 kFloat = 0xFFF1;
constexpr u16 kArray = 0xFFF2;
constexpr u16 kArrayChunked = 0xFFF3;
constexpr u16 kObject = 0xFFF4;
constexpr u16 kView = 0xFFF5;
constexpr u16 kEncArrayCell = 0xFFF6;
constexpr u16 kEncObjectCell = 0xFFF7;
constexpr u16 kEncArrayEnd = 0xFFF8;
constexpr u16 kEncObjectEnd = 0xFFF9;

/// The ctor of a Json.Auto decoder node, `{ type id }` (unboxed Int), which elm/json's decoder interpreter
/// (elm-kernel-cpp JsonExports.cpp) runs and eco/system's `Json.Auto` kernel builds. It follows the 23 `DEC_*`
/// ctors of the interpreter.
constexpr u16 kDecAuto = 23;

static_assert(kInt == CTOR_RESERVED_MIN, "the Json block starts the reserved range (Heap.hpp)");
static_assert(kEncObjectEnd < CTOR_DYNAMIC, "the Json block ends below CTOR_DYNAMIC");

/// Returns whether `ctor` is one of the Json block's constructor tags.
inline bool isJsonCtor(u32 ctor) { return ctor >= kInt && ctor <= kEncObjectEnd; }

/// The null word.
inline uint64_t nullWord() { return nullConsWordFor(kNull); }

/// Returns whether `bits` is JSON null.
inline bool isNull(uint64_t bits) { return isNullConsBits(bits) && nullConsTagBits(bits) == kNull; }

/// What a Value word is.
enum class Kind : uint8_t { Null, Bool, Int, Float, String, Array, Object, View, Builder, Other };

/// Returns the kind of the Value word `bits`, and its Custom in `*obj` when it is one. A heap String is a
/// String; the Empty constant is the String ""; a boxed Int or Float heap object (a value passed through
/// `wrap` untyped) is an Int or Float; anything else is `Other`.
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

/// The Int a `kInt` Custom or boxed Int holds.
inline i64 intOf(uint64_t bits) {
    void* p = Allocator::resolveFast(hpFromBits(bits));
    if (static_cast<Header*>(p)->tag == Tag_Int) return static_cast<ElmInt*>(p)->value;
    return static_cast<const Custom*>(p)->values[0].i;
}

/// The Float a `kFloat` Custom or boxed Float holds.
inline f64 floatOf(uint64_t bits) {
    void* p = Allocator::resolveFast(hpFromBits(bits));
    if (static_cast<Header*>(p)->tag == Tag_Float) return static_cast<ElmFloat*>(p)->value;
    return static_cast<const Custom*>(p)->values[0].f;
}

/// Returns the number of elements of the array form `arr` (`kArray` or `kArrayChunked`).
inline u32 arrayLength(const Custom* arr) {
    if (arr->ctor == kArrayChunked) return static_cast<u32>(arr->values[1].i);
    return static_cast<ElmArray*>(Allocator::resolveFast(arr->values[0].p))->length;
}

/// Returns the word of element `i` (< `arrayLength`) of the array form `arr`. The chunk size is read from
/// chunk 0, which is full whenever there is more than one chunk.
inline uint64_t arrayAt(const Custom* arr, u32 i) {
    ElmArray* top = static_cast<ElmArray*>(Allocator::resolveFast(arr->values[0].p));
    if (arr->ctor != kArrayChunked) return hpBits(top->elements[i].p);
    const u32 F = static_cast<ElmArray*>(Allocator::resolveFast(top->elements[0].p))->length;
    ElmArray* chunk = static_cast<ElmArray*>(Allocator::resolveFast(top->elements[i / F].p));
    return hpBits(chunk->elements[i % F].p);
}

/// The keys and the values array forms of the object `obj`.
inline const Custom* objectKeys(const Custom* obj) {
    return static_cast<const Custom*>(Allocator::resolveFast(obj->values[0].p));
}
inline const Custom* objectValues(const Custom* obj) {
    return static_cast<const Custom*>(Allocator::resolveFast(obj->values[1].p));
}

/// Returns the number of members of the object `obj`.
inline u32 objectSize(const Custom* obj) { return arrayLength(objectKeys(obj)); }

/// Returns the most elements an ElmArray of a Value can hold while staying below the large-object threshold.
inline size_t chunkSize() {
    return (Allocator::instance().getLargeObjectThreshold() - 1 - sizeof(ElmArray)) / sizeof(Unboxable);
}

/// Returns whether the Float `d` is the Int it equals: integral, within i64 (-2^63 <= d < 2^63), and
/// not -0. Writes that Int to `*out`.
inline bool floatIsInt(f64 d, i64* out) {
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return false;  // also NaN
    if (std::trunc(d) != d) return false;
    if (d == 0.0 && std::signbit(d)) return false;
    *out = static_cast<i64>(d);
    return true;
}

/// The String object of the String word `bits`, or null for the Empty constant.
inline void* stringObj(uint64_t bits) {
    if (isConstantBits(bits)) return nullptr;
    return Allocator::resolveFast(hpFromBits(bits));
}

/// Returns whether two String words hold the same units (the Empty constant is "").
inline bool stringsEqual(uint64_t a, uint64_t b) {
    if (a == b) return true;
    void* pa = stringObj(a);
    void* pb = stringObj(b);
    if (!pa || !pb) return StringOps::length(pa ? pa : pb) == 0;
    return StringOps::equal(pa, pb);
}

/// Orders two String words by their units, as `StringOps::compare` does (the Empty constant is "").
inline int stringsCompare(uint64_t a, uint64_t b) {
    void* pa = stringObj(a);
    void* pb = stringObj(b);
    if (pa && StringOps::length(pa) == 0) pa = nullptr;
    if (pb && StringOps::length(pb) == 0) pb = nullptr;
    return StringOps::compare(pa, pb);
}

/// A hash of the units of the String word `bits` (FNV-1a over the UTF-16 units), whatever its form; "" for
/// the Empty constant. For grouping keys only: never stored.
inline uint64_t stringKeyHash(uint64_t bits) {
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

/// The array index a key names: "0" to "4294967294" without leading zeros, the keys a JavaScript object
/// lists first, in numeric order. Returns false for any other key.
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

/// `arrayIndexOf` over the String word `bits`.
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

/// The members of an object as JavaScript builds it from `n` (key, value) pairs given in insertion order:
/// a repeated key keeps its first position and takes its last value, and array-index keys come first,
/// ascending. `keyId[i]` identifies pair i's key (equal keys, equal ids) and `index[i]` is its array index or
/// `kNoIndex`. Fills `keyFrom` and `valueFrom` with, for each output member, the pair its key and its value
/// come from. Returns false, leaving both empty, when the pairs are already in that order with no repeat.
constexpr uint64_t kNoIndex = ~uint64_t{0};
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
    // For each key id, its first and last pair.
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

/// Returns whether the two numbers are mathematically equal (an Int and a Float compared exactly; -0 equals
/// 0; +-Infinity equals itself).
inline bool numbersEqual(bool aIsInt, i64 ai, f64 af, bool bIsInt, i64 bi, f64 bf) {
    if (aIsInt && bIsInt) return ai == bi;
    if (!aIsInt && !bIsInt) return af == bf;
    i64 asInt;
    const f64 f = aIsInt ? bf : af;
    const i64 i = aIsInt ? ai : bi;
    if (f == 0.0) return i == 0;  // -0 equals 0
    return floatIsInt(f, &asInt) && asInt == i;
}

}  // namespace json
}  // namespace Elm

#endif  // ECO_JSON_VALUE_H
