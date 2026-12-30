//===- JsonExports.cpp - C-linkage exports for Json module -----------------===//
//
// The kernel functions behind elm/json's Json.Decode and Json.Encode, for the compiler's native code. KernelExports.h
// says what each one does. This file also runs the decoders that Json.Auto makes.
//
// Two decisions shape the file.
//
// The first is that a `Json.Value` has one set of heap forms, whoever made it. JsonValue.hpp defines them. Decoding
// can then start from any Value, and three producers here make them:
//   - the *heap sink*, `HeapSink`, which builds Values from the events of the parser in JsonLex.hpp;
//   - the Json.Encode functions. An array or object starts as a chain of short-lived *builder cells*, one for each
//     element or member, newest first, and `Json.wrap` finishes the chain into a Value;
//   - a Json.Auto decoder. It reads a *tape*, a JSON document in C++ memory (JsonTape.hpp), and makes Values of the
//     parts of it that it must return as JSON.
// JsonWrite.cpp writes a Value as text.
//
// The second is that a `Decoder` is data: a Custom whose constructor index, one of the `DEC_*` constants, says what it
// decodes, and whose fields are its arguments. `json::kDecAuto` is one more such index, for a Json.Auto decoder. A
// decoder without arguments is the null-cons constant of its index. `runDecoder` interprets a decoder against a Value
// and returns an Elm `Result`.
//
// A *JSON view* is a Value that holds a typed Elm value in place of its JSON (JsonMapping.hpp). A decoder that looks
// inside an array or object reads a view through *nodes*, without converting it first. `runDecoderNode` is the
// interpreter for nodes. It repeats much of `runDecoder`, and the two must give the same results and errors, so a
// change to one usually needs the same change in the other.
//
// Much of the code is about rooting. A call that may run a collection is a *GC point* (HeapHelpers.hpp), and that
// includes every allocation on the Elm heap and every call of an Elm closure. Decoding does one or the other at almost
// every step, so each function roots the words that it needs afterwards, and takes raw pointers from them again.
// An Int, Float or Char is held *raw*, as its own bits, with a slot kind that says which it is: 1, 2 or 3. Kind 0 is
// a word, which is what the collector follows.
//
// This file is listed in the kernel licence manifest (`kernel-license-files.csv`), and any change to its
// bytes, comments included, fails the `kernel-license-check` build target until it is re-audited.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "JsonLex.hpp"
#include "JsonTape.hpp"
#include "JsonWrite.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/DynamicBuilder.hpp"
#include "allocator/JsonMapping.hpp"
#include "allocator/TypeGraph.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include <string>
#include <cstring>
#include <cmath>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cassert>
#include <vector>
#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::alloc;

// Declared in RuntimeExports.h, which has its contract.
extern "C" HPtr eco_apply_closure(HPtr closure, uint64_t* args, uint32_t num_args);

// The constructor indexes of a `Decoder`. The notes give the fields, in order. The decoders without fields are
// null-cons constants, and the others are Customs. All fields are words, except where a note says otherwise.
// `json::kDecAuto` continues the numbering, so a new index must differ from it.
static constexpr u16 DEC_STRING = 0;  ///< No fields.
static constexpr u16 DEC_BOOL = 1;  ///< No fields.
static constexpr u16 DEC_INT = 2;  ///< No fields.
static constexpr u16 DEC_FLOAT = 3;  ///< No fields.
static constexpr u16 DEC_NULL = 4;  ///< The value to give for null, which may be raw.
static constexpr u16 DEC_LIST = 5;  ///< The decoder of the elements.
static constexpr u16 DEC_ARRAY = 6;  ///< The decoder of the elements.
static constexpr u16 DEC_FIELD = 7;  ///< The name of the field, and the decoder of its value.
static constexpr u16 DEC_INDEX = 8;  ///< The index as a raw Int, and the decoder of that element.
static constexpr u16 DEC_KEYVALUE = 9;  ///< The decoder of the values.
static constexpr u16 DEC_VALUE = 10;  ///< No fields.
static constexpr u16 DEC_SUCCEED = 11;  ///< The value to give, which may be raw.
static constexpr u16 DEC_FAIL = 12;  ///< The message, a String.
static constexpr u16 DEC_ANDTHEN = 13;  ///< The callback, and the decoder to run first.
static constexpr u16 DEC_ONEOF = 14;  ///< The list of decoders to try.
static constexpr u16 DEC_MAP1 = 15;  ///< The callback, and one decoder.
static constexpr u16 DEC_MAP2 = 16;  ///< The callback, and two decoders.
static constexpr u16 DEC_MAP3 = 17;  ///< The callback, and three decoders.
static constexpr u16 DEC_MAP4 = 18;  ///< The callback, and four decoders.
static constexpr u16 DEC_MAP5 = 19;  ///< The callback, and five decoders.
static constexpr u16 DEC_MAP6 = 20;  ///< The callback, and six decoders.
static constexpr u16 DEC_MAP7 = 21;  ///< The callback, and seven decoders.
static constexpr u16 DEC_MAP8 = 22;  ///< The callback, and eight decoders.

//===----------------------------------------------------------------------===//
// Helper Functions
//===----------------------------------------------------------------------===//

/// Returns an Elm String of the UTF-8 text `str`. A GC point.
static HPointer allocElmString(const std::string& str) {
    return allocStringFromUTF8(str);
}

/// Returns the text of the Elm String whose word is `strEnc` as UTF-8, a lone surrogate being written as the three
/// bytes of its unit value. Not a GC point.
static std::string elmStringToStd(uint64_t strEnc) {
    void* p = json::stringObj(strEnc);
    return p ? StringOps::toStdString(p) : std::string();
}

/// Returns `Ok value`, with `value` boxed. A GC point. `value` must be current, and is kept so by the function itself.
static uint64_t makeOk(HPointer value) {
    size_t size = sizeof(Custom) + sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &value, sizeof(value));
    Custom* result = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&value, &roots[0], sizeof(value));
    result->header.size = 1;
    result->ctor = 0;  // Ok
    result->unboxed = 0;
    result->values[0].p = value;
    return Export::encode(Allocator::instance().wrap(result));
}


// The constructor indexes of elm/json's `Json.Decode.Error`, in the order it declares them. The "Expecting ..."
// messages of elm/json's own decoders are those of its JavaScript kernel, because `Json.Decode.errorToString` shows
// them.
static constexpr u16 ERR_FIELD = 0;  ///< A String, the name of the field, and the Error inside it.
static constexpr u16 ERR_INDEX = 1;  ///< A raw Int, the index of the element, and the Error inside it.
static constexpr u16 ERR_ONE_OF = 2;  ///< The list of the Errors of the alternatives.
static constexpr u16 ERR_FAILURE = 3;  ///< A String, the message, and the Value that was refused.

/// Returns `Err error`. A GC point.
static uint64_t makeErrResult(HPointer error) {
    return Export::encode(err(boxed(error), true));
}

/// Returns the `Error` in `result`, which must be the word of an `Err`. The result is not rooted. Not a GC point.
static HPointer getErrValue(uint64_t result) {
    return static_cast<Custom*>(Export::toPtr(result))->values[0].p;
}

/// Returns `Err (Failure message value)`, where `value` is the Value that was refused. A GC point.
static uint64_t makeFailure(const std::string& message, HPointer value) {
    StackRootGuard valueRoot(&value);
    HPointer msgStr = allocElmString(message);
    StackRootGuard msgRoot(&msgStr);
    HPointer failure = custom(ERR_FAILURE, { boxed(msgStr), boxed(value) }, 0);
    return makeErrResult(failure);
}

/// Returns `Err (Failure ("Expecting " ++ type) value)`. A GC point.
static uint64_t expecting(const std::string& type, HPointer value) {
    return makeFailure("Expecting " + type, value);
}

/// Returns `Err (Field key inner)`, where `innerResult` is the word of `Err inner`. A GC point.
static uint64_t wrapField(HPointer key, uint64_t innerResult) {
    HPointer inner = getErrValue(innerResult);
    StackRootGuard roots(&key, &inner);
    return makeErrResult(custom(ERR_FIELD, { boxed(key), boxed(inner) }, 0));
}

/// Returns `Err (Index index inner)`, where `innerResult` is the word of `Err inner`. A GC point.
static uint64_t wrapIndex(int64_t index, uint64_t innerResult) {
    HPointer inner = getErrValue(innerResult);
    StackRootGuard roots(&inner);
    return makeErrResult(custom(ERR_INDEX, { unboxedInt(index), boxed(inner) }, /*slot 0 Int*/ 0x1));
}


/// Returns whether `result`, the word of a `Result`, is an `Ok`.
static bool isOk(uint64_t result) {
    void* ptr = Export::toPtr(result);
    if (!ptr) return false;
    Custom* c = static_cast<Custom*>(ptr);
    return c->ctor == 0;
}

/// Returns `Ok v`, with `v` in a slot of kind `kind`. A GC point.
///
/// Compiled code reads the payload of a `Result Error Int`, for example, as a raw Int without looking at the kind, so
/// an Int, Float or Char must be given raw, with its own kind.
static uint64_t makeOkKinded(Unboxable v, u8 kind) {
    return Export::encode(alloc::custom1(0, v, static_cast<u8>(kind & 0x3)));
}

/// Writes the payload of `result`, which must be the word of an `Ok`, to `v`, and returns its slot kind. The copy of a
/// boxed payload is not rooted.
static u8 getOkSlot(uint64_t result, Unboxable& v) {
    Custom* c = static_cast<Custom*>(Export::toPtr(result));
    v = c->values[0];
    return static_cast<u8>(c->unboxed & 0x3);
}

/// Makes every element of `v` a root, with one record on the range stack of `rs` whatever the length of `v`.
///
/// The record refers to the buffer of `v`. The caller must save the range stack's point beforehand and restore it
/// afterwards, and must not resize or destroy `v` in between. The elements may be assigned. Pushes nothing if `v` is
/// empty.
static void rootBuffer(RootSet& rs, std::vector<HPointer>& v) {
    if (!v.empty()) rs.pushStackRootRange(v.data(), v.size(), ~0ULL);
}

/// Returns a JsArray of the `count` values of `elems` from `start` on, which must all be of slot kind `kind`
/// (asserted). A GC point.
static HPointer jsArrayFromValues(const alloc::RootedElems& elems, size_t start, size_t count, u8 kind) {
    HPointer jsArr = alloc::allocArray(count);
    void* arrObj = Allocator::resolveFast(jsArr);
    for (size_t i = 0; i < count; ++i) {
        assert(elems.kind(start + i) == kind && "jsArrayFromValues: elements of mixed kinds");
        if (kind == 0) {
            alloc::arrayPush(arrObj, elems.get(start + i), true);
        } else {
            alloc::arrayPushKind(arrObj, elems.get(start + i), kind);
        }
    }
    return jsArr;
}

/// Returns a JsArray of the `count` elements of `elems` from `start` on, stored with slot kind `kind`. A GC point.
///
/// For kind 0 the words are stored as they are. For kind 1, 2 or 3 each must refer to a boxed Int, Float or Char, whose
/// value is stored raw. The caller must have rooted `elems`, because it is read after the allocation.
static HPointer jsArrayFromSlice(std::vector<HPointer>& elems, size_t start, size_t count,
                                 u8 kind) {
    HPointer jsArr = alloc::allocArray(count);
    void* arrObj = Allocator::resolveFast(jsArr);
    for (size_t i = 0; i < count; ++i) {
        if (kind == 1) {
            ElmInt* ei = static_cast<ElmInt*>(Allocator::resolveFast(elems[start + i]));
            Unboxable u; u.i = ei->value;
            alloc::arrayPushKind(arrObj, u, 1);
        } else if (kind == 2) {
            ElmFloat* ef = static_cast<ElmFloat*>(Allocator::resolveFast(elems[start + i]));
            Unboxable u; u.f = ef->value;
            alloc::arrayPushKind(arrObj, u, 2);
        } else if (kind == 3) {
            ElmChar* ec = static_cast<ElmChar*>(Allocator::resolveFast(elems[start + i]));
            alloc::arrayPushKind(arrObj, alloc::unboxedChar(ec->value), 3);
        } else {
            Unboxable u; u.p = elems[start + i];
            alloc::arrayPush(arrObj, u, true);
        }
    }
    return jsArr;
}

/// Returns a node of an elm/core `Array`'s tree, with the JsArray `child`. A GC point.
///
/// `ctor` is 0 for a `SubTree` and 1 for a `Leaf`, their order in elm/core's Array.elm.
static HPointer makeArrayNode(u16 ctor, HPointer child) {
    size_t sz = (sizeof(Custom) + 1 * sizeof(Unboxable) + 7) & ~size_t{7};
    uint64_t roots[1];
    std::memcpy(&roots[0], &child, sizeof(child));
    Custom* node = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, sz, roots, 1, 0x1));
    std::memcpy(&child, &roots[0], sizeof(child));
    node->ctor = ctor;
    node->unboxed = 0;
    node->values[0].p = child;
    return Allocator::instance().wrap(node);
}

/// Returns an elm/core `Array` of `elements`, in order, which must all be of slot kind `elemKind`. A GC point.
///
/// elm/core's Array functions expect the shape that `Array.fromList` gives, so this builds the same one. The Array is
/// `Array_elm_builtin length startShift tree tail`. The tail holds the last `length % 32` elements. The others are in
/// `Leaf` nodes of 32 elements each. While a level of the tree has more than 32 nodes, they are grouped into `SubTree`
/// nodes, 32 to a node, and the last node may have fewer. `tree` is the JsArray of the nodes of the top level.
/// `startShift` is the larger of 5 and `5 * floor (log32 (n - 1))`, where `n` is the number of elements in leaves,
/// or 5 if there are none.
static HPointer buildElmArrayFromElements(const alloc::RootedElems& elements, u8 elemKind) {
    constexpr size_t kBranch = 32;
    auto& allocator = Allocator::instance();
    auto& rs = allocator.getRootSet();
    const size_t len = elements.size();
    const size_t tailLen = len % kBranch;
    const size_t tailStart = len - tailLen;
    const size_t numLeaves = tailStart / kBranch;

    size_t saved = rs.stackRangePoint();
    HPointer tailJsArr = jsArrayFromValues(elements, tailStart, tailLen, elemKind);
    rs.pushStackRootRange(&tailJsArr, 1, 1);

    // Each level's vector is rooted by a record that points into its buffer, so it must stay where it is until the
    // function returns. Adding a vector at the end of a std::deque does not move those already in it.
    std::deque<std::vector<HPointer>> levels;

    // Level 0: the Leaf nodes, in index order.
    levels.emplace_back(numLeaves, alloc::listNil());
    rootBuffer(rs, levels.back());
    for (size_t k = 0; k < numLeaves; ++k) {
        HPointer leafArr = jsArrayFromValues(elements, k * kBranch, kBranch, elemKind);
        levels.back()[k] = makeArrayNode(/*Leaf*/ 1, leafArr);
    }

    // Group into SubTree nodes while more than 32 nodes remain.
    while (levels.back().size() > kBranch) {
        std::vector<HPointer>& below = levels.back();
        const size_t groups = (below.size() + kBranch - 1) / kBranch;
        levels.emplace_back(groups, alloc::listNil());
        std::vector<HPointer>& above = levels.back();
        rootBuffer(rs, above);
        for (size_t g = 0; g < groups; ++g) {
            const size_t start = g * kBranch;
            const size_t count = std::min(kBranch, below.size() - start);
            HPointer sub = jsArrayFromSlice(below, start, count, /*boxed*/ 0);
            above[g] = makeArrayNode(/*SubTree*/ 0, sub);
        }
    }

    HPointer treeJsArr = jsArrayFromSlice(levels.back(), 0, levels.back().size(), /*boxed*/ 0);
    rs.pushStackRootRange(&treeJsArr, 1, 1);

    size_t startShift = 5;
    if (numLeaves > 0) {
        size_t v = numLeaves * kBranch - 1;   // treeLen - 1
        size_t depth = 0;
        while (v >= kBranch) { v /= kBranch; ++depth; }
        startShift = std::max<size_t>(5, 5 * depth);
    }

    size_t sz = (sizeof(Custom) + 4 * sizeof(Unboxable) + 7) & ~size_t{7};
    uint64_t roots[4] = {static_cast<uint64_t>(len), static_cast<uint64_t>(startShift), 0, 0};
    std::memcpy(&roots[2], &treeJsArr, sizeof(treeJsArr));
    std::memcpy(&roots[3], &tailJsArr, sizeof(tailJsArr));
    Custom* c = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, sz, roots, 4, 0xC));
    c->ctor = 0;       // Array_elm_builtin
    c->unboxed = 0x5;  // Int in slots 0 (length) and 1 (startShift)
    c->values[0].i = static_cast<i64>(roots[0]);
    c->values[1].i = static_cast<i64>(roots[1]);
    std::memcpy(&c->values[2].p, &roots[2], sizeof(HPointer));
    std::memcpy(&c->values[3].p, &roots[3], sizeof(HPointer));
    rs.restoreStackRangePoint(saved);
    return allocator.wrap(c);
}

//===----------------------------------------------------------------------===//
// Value forms - construction
//===----------------------------------------------------------------------===//

/// Returns JSON null. Not a GC point.
static HPointer makeJsonNull() {
    return hpFromBits(json::nullWord());
}

/// Returns the Value of the Int `val`. A GC point.
static HPointer makeJsonInt(i64 val) {
    return json::makeInt(val);
}

/// Returns the Value of the Float `val`, which is null if `val` is NaN. A GC point unless `val` is NaN.
static HPointer jsonFloat(f64 val) {
    return json::makeFloat(val);
}

using json::buildArrayForm;
using json::buildObjectForm;

/// Returns a Custom with constructor index `ctor` and the boxed fields `f`. It is what `alloc::custom` gives, made
/// without a `std::vector`. A GC point. `N` must be less than 64.
template <size_t N>
static HPointer customBoxed(u16 ctor, const HPointer (&f)[N]) {
    uint64_t roots[N];
    for (size_t i = 0; i < N; ++i) roots[i] = hpBits(f[i]);
    Custom* obj = static_cast<Custom*>(eco_alloc_with_roots(Tag_Custom, wideByteSize(Tag_Custom, N), roots,
                                                            static_cast<uint32_t>(N), (uint64_t{1} << N) - 1));
    obj->ctor = ctor;
    obj->unboxed = 0;
    for (size_t i = 0; i < N; ++i) obj->values[i].p = hpFromBits(roots[i]);
    return Allocator::instance().wrap(obj);
}

//===----------------------------------------------------------------------===//
// Parsing - the heap sink
//===----------------------------------------------------------------------===//

namespace {

/// A `JsonLex` sink that builds the `Json.Value` it is told of on the Elm heap.
///
/// The calls must describe one value, in the order `JsonLex::Parser` sets out; nothing checks it. When they are done,
/// `vals[0]` is the Value. The functions that return `bool` always return true, since this sink never refuses. Any
/// `on` call but `onNull` and `onBool`, and any `end` call, may be a GC point.
///
/// Within one sink, keys with the same text are one String, and objects with the same keys in the same order usually
/// share the array of their keys. A field lookup is then often a comparison of two words.
///
/// A sink holds roots, so it must be used and destroyed as `RootedSlots` describes.
class HeapSink {
public:
    /// The values made so far that no finished container holds: for each open container, its children up to now.
    RootedSlots vals;

    /// Creates a sink that has been told nothing.
    HeapSink() : vals(64), keyStrs(16) {}

    /// Adds a null.
    bool onNull() { vals.push(makeJsonNull()); return true; }
    /// Adds a Bool.
    bool onBool(bool b) { vals.push(b ? elmTrue() : elmFalse()); return true; }
    /// Adds an Int.
    bool onInt(int64_t v) { vals.push(makeJsonInt(v)); return true; }
    /// Adds a Float, or a null for NaN.
    bool onFloat(double v) { vals.push(jsonFloat(v)); return true; }
    /// Adds a String with a copy of the text of `s`.
    bool onString(const JsonLex::Str& s) { vals.push(makeString(s)); return true; }
    /// Sets the key of the member whose value comes next, copying the text of `s` if the key is new.
    bool onKey(const JsonLex::Str& s) { memberKeys.push_back(intern(s)); return true; }
    /// Opens an array. The values that follow become its elements.
    bool beginArray() { open.push_back(Open{vals.size(), memberKeys.size()}); return true; }
    /// Opens an object. The keys and values that follow become its members.
    bool beginObject() { open.push_back(Open{vals.size(), memberKeys.size()}); return true; }

    /// Closes the innermost open container, which must be an array, and adds the array's Value.
    bool endArray() {
        const Open o = open.back();
        open.pop_back();
        const size_t n = vals.size() - o.vals;
        HPointer arr = buildArrayForm(vals, o.vals, n);
        vals.truncate(o.vals);
        vals.push(arr);
        return true;
    }

    /// Closes the innermost open container, which must be an object, and adds the object's Value.
    ///
    /// The members are put in JavaScript's order, and a repeated key keeps its last value (`json::jsMemberOrder`). A
    /// `__proto__` key is kept like any other, as `JSON.parse` keeps it.
    bool endObject() {
        const Open o = open.back();
        open.pop_back();
        const size_t n = vals.size() - o.vals;
        const uint32_t* ids = memberKeys.data() + o.keys;
        indexBuf.resize(n);
        for (size_t i = 0; i < n; ++i) indexBuf[i] = keyIndex[ids[i]];
        size_t m = n;
        idBuf.assign(ids, ids + n);
        // Only a repeated key or an array-index key can make the order differ from that of the text.
        ++stamp;
        bool reorder = false;
        for (size_t i = 0; i < n && !reorder; ++i) {
            reorder = keySeen[ids[i]] == stamp || indexBuf[i] != json::kNoIndex;
            keySeen[ids[i]] = stamp;
        }
        if (reorder && json::jsMemberOrder(idBuf.data(), indexBuf.data(), n, keyFrom, valueFrom)) {
            // Nothing allocates while the values are permuted.
            tmp.resize(n);
            for (size_t i = 0; i < n; ++i) tmp[i] = vals[o.vals + i];
            m = keyFrom.size();
            for (size_t j = 0; j < m; ++j) vals[o.vals + j] = tmp[valueFrom[j]];
            vals.truncate(o.vals + m);
            for (size_t j = 0; j < m; ++j) idBuf[j] = ids[keyFrom[j]];
        }
        // A keys array can be shared because nothing writes to it once it is made. The hash only finds candidates:
        // `findShape` compares the ids.
        const uint64_t h = hashIds(idBuf.data(), m);
        const int32_t shape = findShape(h, m);
        HPointer obj;
        if (shape >= 0) {
            HPointer values = buildArrayForm(vals, o.vals, m);
            obj = json::buildObjectFormWithKeys(shapeKeys_[static_cast<size_t>(shape)], values);
        } else {
            for (size_t j = 0; j < m; ++j) vals.push(keyStrs[idBuf[j]]);
            obj = buildObjectForm(vals, o.vals, m);
            if (shapeIds_.size() < kMaxShapes) {
                const auto* c = static_cast<const Custom*>(Allocator::resolveFast(obj));
                shapeKeys_.push(c->values[0].p);
                shapeIds_.emplace_back(idBuf.begin(), idBuf.begin() + static_cast<std::ptrdiff_t>(m));
                shapeByHash_[h].push_back(static_cast<uint32_t>(shapeIds_.size() - 1));
            }
        }
        vals.truncate(o.vals);
        vals.push(obj);
        memberKeys.resize(o.keys);
        return true;
    }

private:
    /// An array or object that has begun and not ended.
    struct Open {
        size_t vals;  ///< The size of `vals` when it began.
        size_t keys;  ///< The size of `memberKeys` when it began.
    };
    std::vector<Open> open;            // Innermost last.

    // The keys. Each distinct text has an *intern id*, counted from 0, which is its index in `keyStrs`, `keyIndex`,
    // `keySeen` and `spans`.
    std::vector<uint32_t> memberKeys;  // The intern ids of the members of the open objects, outermost first.
    RootedSlots keyStrs;               // The key's String.
    std::vector<uint64_t> keyIndex;    // The key's array index, or `json::kNoIndex`.
    std::vector<uint64_t> keySeen;     // The `stamp` of the last object found to have the key, or 0.
    uint64_t stamp = 0;                // The number of objects ended so far.

    // The shapes. A *shape* is the sequence of an object's keys, after ordering, as intern ids.
    /// The most shapes that are recorded. An object whose shape is not recorded gets a keys array of its own, so a text
    /// whose objects all differ does not make the record grow without limit.
    static constexpr size_t kMaxShapes = 4096;
    RootedSlots shapeKeys_{16};                                        // The array form of each shape's keys.
    std::vector<std::vector<uint32_t>> shapeIds_;                      // Each shape's intern ids.
    std::unordered_map<uint64_t, std::vector<uint32_t>> shapeByHash_;  // From `hashIds` to positions in the two above.

    /// Returns a hash of the `m` intern ids at `ids`.
    static uint64_t hashIds(const uint32_t* ids, size_t m) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < m; ++i) h = (h ^ ids[i]) * 1099511628211ull;
        return h ^ m;
    }

    /// Returns the position of the recorded shape whose ids are the first `m` in `idBuf`, or -1 if there is none. `h`
    /// must be their `hashIds`.
    int32_t findShape(uint64_t h, size_t m) const {
        auto it = shapeByHash_.find(h);
        if (it == shapeByHash_.end()) return -1;
        for (uint32_t k : it->second) {
            const auto& ids = shapeIds_[k];
            if (ids.size() == m && std::equal(ids.begin(), ids.end(), idBuf.begin())) return static_cast<int32_t>(k);
        }
        return -1;
    }

    // The intern table, which finds the id of a text. It is a hash table with open addressing. Its size is a power of
    // 2, and it is at most half full between calls.
    /// One entry of the intern table: a key's intern id with the hash of its text. The entry is free if `id` is
    /// `UINT32_MAX`.
    struct Entry {
        uint64_t hash;
        uint32_t id;
    };
    std::vector<Entry> table = std::vector<Entry>(64, Entry{0, UINT32_MAX});
    std::vector<uint16_t> arena;                       // The UTF-16 units of all the keys, one after another.
    std::vector<std::pair<uint32_t, uint32_t>> spans;  // Each key's offset in `arena`, and its length.

    // Working storage for `endObject`, kept to save allocations. `tmp` is not rooted.
    std::vector<uint64_t> indexBuf;
    std::vector<uint32_t> idBuf, keyFrom, valueFrom;
    std::vector<HPointer> tmp;

    /// Returns a hash of the `n` units at `u`. It depends only on their values, so a text gives the same hash as ASCII
    /// bytes and as UTF-16 units.
    template <class Unit>
    static uint64_t hashUnits(const Unit* u, size_t n) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<uint16_t>(u[i])) * 1099511628211ull;
        return h ^ n;
    }

    /// Returns whether the key with intern id `id` is the `n` units at `u`.
    template <class Unit>
    bool sameUnits(uint32_t id, const Unit* u, size_t n) const {
        const auto [off, len] = spans[id];
        if (len != n) return false;
        for (size_t i = 0; i < n; ++i)
            if (arena[off + i] != static_cast<uint16_t>(u[i])) return false;
        return true;
    }

    /// Returns the intern id of the `n` units at `u`, whose `hashUnits` is `h`. If they have none, returns `UINT32_MAX`
    /// and sets `*slot` to the position in `table` of the free entry for them.
    template <class Unit>
    uint32_t probe(const Unit* u, size_t n, uint64_t h, size_t* slot) const {
        const size_t mask = table.size() - 1;
        size_t at = h & mask;
        while (table[at].id != UINT32_MAX) {
            if (table[at].hash == h && sameUnits(table[at].id, u, n)) return table[at].id;
            at = (at + 1) & mask;
        }
        *slot = at;
        return UINT32_MAX;
    }

    /// Gives the `n` units at `u` the next intern id, which it returns. `h` is their hash and `at` the free entry that
    /// `probe` found. The caller must then push the key's String on `keyStrs`, and call `rehash` if the table is more
    /// than half full.
    template <class Unit>
    uint32_t insert(const Unit* u, size_t n, uint64_t h, size_t at) {
        const uint32_t id = static_cast<uint32_t>(spans.size());
        spans.emplace_back(static_cast<uint32_t>(arena.size()), static_cast<uint32_t>(n));
        for (size_t i = 0; i < n; ++i) arena.push_back(static_cast<uint16_t>(u[i]));
        uint64_t index;
        keyIndex.push_back(json::arrayIndexOf(u, n, index) ? index : json::kNoIndex);
        keySeen.push_back(0);
        table[at] = Entry{h, id};
        return id;
    }

    /// Returns the intern id of the key `s`, whose `n` units are at `u`. A new key gets an id and a String, which makes
    /// the call a GC point.
    template <class Unit>
    uint32_t internUnits(const Unit* u, size_t n, const JsonLex::Str& s) {
        const uint64_t h = hashUnits(u, n);
        size_t at = 0;
        const uint32_t found = probe(u, n, h, &at);
        if (found != UINT32_MAX) return found;
        const uint32_t id = insert(u, n, h, at);
        keyStrs.push(makeString(s));
        if (spans.size() * 2 > table.size()) rehash();
        return id;
    }

public:
    /// Makes `name`, a String in any form, the String of every key with its text, unless that text has a String
    /// already. Not a GC point. `name` must be current.
    ///
    /// It is meant for the names of the fields that a decoder will look up, given before the parse. A key is then the
    /// same word as the name, and comparing the two is quick.
    void seed(HPointer name) {
        std::u16string u;
        if (void* p = json::stringObj(hpBits(name))) {
            StringOps::forEachSegmentEx(
                p, [&](const u16* x, size_t k) { u.append(reinterpret_cast<const char16_t*>(x), k); },
                [&](const u8* b, size_t k) {
                    for (size_t i = 0; i < k; ++i) u.push_back(static_cast<char16_t>(b[i]));
                });
        }
        const auto* units = reinterpret_cast<const uint16_t*>(u.data());
        const uint64_t h = hashUnits(units, u.size());
        size_t at = 0;
        if (probe(units, u.size(), h, &at) != UINT32_MAX) return;
        insert(units, u.size(), h, at);
        keyStrs.push(name);
        if (spans.size() * 2 > table.size()) rehash();
    }

private:

    /// Doubles the size of the intern table.
    void rehash() {
        std::vector<Entry> old;
        old.swap(table);
        table.assign(old.size() * 2, Entry{0, UINT32_MAX});
        const size_t mask = table.size() - 1;
        for (const Entry& e : old) {
            if (e.id == UINT32_MAX) continue;
            size_t at = e.hash & mask;
            while (table[at].id != UINT32_MAX) at = (at + 1) & mask;
            table[at] = e;
        }
    }

    /// Returns the intern id of the key `s`, giving it one if it is new. A GC point if it is.
    uint32_t intern(const JsonLex::Str& s) {
        return s.isBytes ? internUnits(s.bytes, s.len, s) : internUnits(s.units, s.len, s);
    }

    /// Returns an Elm String of the text of `s`: the Empty constant for no text, what
    /// `StringOps::makeUtf8LeafFromBytes` gives for bytes, and otherwise a String of UTF-16 units. A GC point unless
    /// the text is empty.
    static HPointer makeString(const JsonLex::Str& s) {
        if (s.len == 0) return emptyString();
        if (s.isBytes) return StringOps::makeUtf8LeafFromBytes(s.bytes, static_cast<u32>(s.len));
        BlankString b = allocStringBlank(s.len);
        std::memcpy(b.chars, s.units, s.len * sizeof(u16));
        return b.hp;
    }
};

/// The text of an Elm String, copied into C++ memory.
///
/// The parser keeps a pointer to its input, and a parse that builds Values may move the String, so the parser is given
/// this copy. If `wide`, the text is the UTF-16 units in `units`; otherwise it is the ASCII bytes in `bytes`. The other
/// vector is empty.
struct ParseInput {
    std::vector<u8> bytes;
    std::vector<u16> units;
    bool wide = false;

    /// Replaces the text with that of the String whose word is `strBits`. It is held as bytes if every segment of the
    /// String is in a UTF-8 form. Not a GC point.
    void load(uint64_t strBits) {
        bytes.clear();
        units.clear();
        wide = false;
        void* p = json::stringObj(strBits);
        if (!p) return;
        StringOps::forEachSegmentEx(p, [&](const u16*, size_t) { wide = true; }, [&](const u8*, size_t) {});
        if (wide) {
            units.reserve(static_cast<size_t>(StringOps::length(p)));
            StringOps::forEachSegmentEx(
                p, [&](const u16* u, size_t n) { units.insert(units.end(), u, u + n); },
                [&](const u8* b, size_t n) { units.insert(units.end(), b, b + n); });
        } else {
            bytes.reserve(static_cast<size_t>(StringOps::length(p)));
            StringOps::forEachSegmentEx(
                p, [&](const u16*, size_t) {}, [&](const u8* b, size_t n) { bytes.insert(bytes.end(), b, b + n); });
        }
    }

    /// Frees each buffer that has room for more than 64 MiB. A smaller one is kept for the next text.
    void release() {
        if (bytes.capacity() > (size_t{64} << 20)) std::vector<u8>().swap(bytes);
        if (units.capacity() > (size_t{32} << 20)) std::vector<u16>().swap(units);
    }
};

/// The buffers and the cache that the functions of this file keep between calls, one set for each thread.
///
/// Only a pointer to the set is thread-local, because a program that is loaded as a shared library has little room for
/// thread-local storage. The comments name the function that uses each group. Heap words left in these buffers are not
/// roots.
struct JsonScratch {
    ParseInput parseInput;                                     // `parseElmString`
    ParseInput tapeInput;                                      // `tapeOfElmString`
    std::vector<uint64_t> keys, values, index;                 // `finishObjectBuilder`
    std::vector<uint32_t> ids, idFirst, keyFrom, valueFrom;    // `finishObjectBuilder`
    std::unordered_map<uint32_t, std::string> unencodable;     // `unencodablePart`: its result, by type id.
    std::string encodeOut;                                     // The text that `Json.encode` writes.
};

/// Returns the calling thread's `JsonScratch`, made at the first call. The reference is valid until the thread ends.
JsonScratch& scratch() {
    static thread_local std::unique_ptr<JsonScratch> s;
    if (!s) s = std::make_unique<JsonScratch>();
    return *s;
}

}  // namespace

/// Appends to `names` the words of the field names that `decoder` is known to look up. Not a GC point, so the words are
/// current until the caller's next one.
///
/// It follows the decoders that `decoder` is made of. The decoder that an `andThen` callback will return is not known,
/// and a Json.Auto decoder has no names here. The search stops at 4,096 decoders or 1,024 names, so names may be
/// missing, and a name may be there more than once.
static void collectFieldNames(HPointer decoder, std::vector<uint64_t>& names) {
    std::vector<uint64_t> todo{hpBits(decoder)}, seen;
    while (!todo.empty() && seen.size() < 4096 && names.size() < 1024) {
        const uint64_t w = todo.back();
        todo.pop_back();
        if (isConstantBits(w) || std::find(seen.begin(), seen.end(), w) != seen.end()) continue;
        seen.push_back(w);
        const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(hpFromBits(w)));
        if (static_cast<const Header*>(static_cast<const void*>(c))->tag != Tag_Custom) continue;
        switch (c->ctor) {
            case DEC_FIELD:
                names.push_back(hpBits(c->values[0].p));
                todo.push_back(hpBits(c->values[1].p));
                break;
            case DEC_INDEX:
            case DEC_ANDTHEN:
                todo.push_back(hpBits(c->values[1].p));
                break;
            case DEC_LIST:
            case DEC_ARRAY:
            case DEC_KEYVALUE:
                todo.push_back(hpBits(c->values[0].p));
                break;
            case DEC_ONEOF:
                for (alloc::ListCursor l(c->values[0].p); !l.done(); l.next()) todo.push_back(hpBits(l.current().p));
                break;
            case DEC_MAP1: case DEC_MAP2: case DEC_MAP3: case DEC_MAP4:
            case DEC_MAP5: case DEC_MAP6: case DEC_MAP7: case DEC_MAP8:
                for (int i = 1; i <= c->ctor - DEC_MAP1 + 1; ++i) todo.push_back(hpBits(c->values[i].p));
                break;
            default:
                break;
        }
    }
}

/// Parses the text of the String whose word is `strBits` and returns whether it is valid JSON. If so, sets `out` to its
/// Value, which is not rooted; otherwise sets `error` to the parser's message. A GC point.
///
/// `seeds` are the words of Strings to use for the keys with the same text (`HeapSink::seed`). They must be current.
static bool parseElmString(uint64_t strBits, HPointer& out, std::string& error,
                           const std::vector<uint64_t>& seeds = {}) {
    ParseInput& input = scratch().parseInput;
    input.load(strBits);
    HeapSink sink;
    for (uint64_t name : seeds) sink.seed(hpFromBits(name));
    const bool ok = input.wide ? JsonLex::parseUnits(input.units.data(), input.units.size(), sink, error)
                               : JsonLex::parseBytes(input.bytes.data(), input.bytes.size(), JsonLex::Utf8::No,
                                                     sink, error);
    input.release();
    if (!ok) return false;
    out = sink.vals[0];
    return true;
}

/// Parses the `n` bytes of UTF-8 at `text` as `parseElmString` parses a String. A GC point.
static bool parseUtf8(const char* text, size_t n, HPointer& out, std::string& error,
                      const std::vector<uint64_t>& seeds = {}) {
    HeapSink sink;
    for (uint64_t name : seeds) sink.seed(hpFromBits(name));
    if (!JsonLex::parseBytes(reinterpret_cast<const uint8_t*>(text), n, JsonLex::Utf8::Yes, sink, error))
        return false;
    out = sink.vals[0];
    return true;
}

//===----------------------------------------------------------------------===//
// Json.Encode builders
//===----------------------------------------------------------------------===//

/// Returns the array Value for `b`, the newest of a chain of array builder cells (JsonValue.hpp). A GC point.
static HPointer finishArrayBuilder(HPointer b) {
    RootedSlots s;
    // Not a GC point until every cell has been read, so the raw pointers stay good.
    for (const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(b)); c->ctor == json::kEncArrayCell;
         c = static_cast<const Custom*>(Allocator::resolveFast(c->values[1].p))) {
        s.push(c->values[0].p);
    }
    const size_t n = s.size();
    for (size_t i = 0; i < n / 2; ++i) std::swap(s[i], s[n - 1 - i]);
    return buildArrayForm(s, 0, n);
}

/// Returns whether the String whose word is `bits` is "__proto__". Not a GC point.
static bool isProtoKey(uint64_t bits) {
    static constexpr char kProto[] = "__proto__";
    void* p = json::stringObj(bits);
    if (!p || StringOps::length(p) != 9) return false;
    size_t at = 0;
    bool same = true;
    StringOps::forEachSegmentEx(
        p,
        [&](const u16* u, size_t n) {
            for (size_t i = 0; i < n; ++i) same &= u[i] == static_cast<u16>(kProto[at++]);
        },
        [&](const u8* b, size_t n) {
            for (size_t i = 0; i < n; ++i) same &= b[i] == static_cast<u8>(kProto[at++]);
        });
    return same;
}

/// Returns the object Value for `b`, the newest of a chain of object builder cells (JsonValue.hpp). A GC point.
///
/// The members are in JavaScript's order, and a repeated key has its last value. A member named `__proto__` is dropped,
/// because elm/json's JavaScript assigns each member with `object[key] = value`, which for that key does not make a
/// member. The parser keeps such a member.
static HPointer finishObjectBuilder(HPointer b) {
    // This calls no Elm code, so no second call can use the buffers before it is done with them.
    JsonScratch& sc = scratch();
    std::vector<uint64_t>& keys = sc.keys;
    std::vector<uint64_t>& values = sc.values;
    std::vector<uint64_t>& index = sc.index;
    std::vector<uint32_t>& ids = sc.ids;
    std::vector<uint32_t>& idFirst = sc.idFirst;
    std::vector<uint32_t>& keyFrom = sc.keyFrom;
    std::vector<uint32_t>& valueFrom = sc.valueFrom;
    keys.clear();
    values.clear();
    for (const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(b)); c->ctor == json::kEncObjectCell;
         c = static_cast<const Custom*>(Allocator::resolveFast(c->values[2].p))) {
        if (isProtoKey(hpBits(c->values[0].p))) continue;
        keys.push_back(hpBits(c->values[0].p));
        values.push_back(hpBits(c->values[1].p));
    }
    std::reverse(keys.begin(), keys.end());
    std::reverse(values.begin(), values.end());
    const size_t n = keys.size();
    // Give equal keys equal ids. A small object compares its keys with each other; a larger one first groups them by
    // hash. Nothing up to the filling of `s` is a GC point, so the words in `keys` and `values` stay current.
    ids.resize(n);
    index.resize(n);
    idFirst.clear();  // The pair where each id's key was first seen.
    bool repeat = false, anyIndex = false;
    uint32_t nextId = 0;
    std::unordered_map<uint64_t, std::vector<uint32_t>> byHash;
    for (size_t i = 0; i < n; ++i) {
        uint32_t id = UINT32_MAX;
        if (n <= 16) {
            for (size_t j = 0; j < i && id == UINT32_MAX; ++j)
                if (json::stringsEqual(keys[j], keys[i])) id = ids[j];
        } else {
            auto& bucket = byHash[json::stringKeyHash(keys[i])];
            for (uint32_t cand : bucket)
                if (json::stringsEqual(keys[idFirst[cand]], keys[i])) id = cand;
            if (id == UINT32_MAX) bucket.push_back(nextId);
        }
        if (id == UINT32_MAX) {
            id = nextId++;
            idFirst.push_back(static_cast<uint32_t>(i));
        } else {
            repeat = true;
        }
        ids[i] = id;
        uint64_t ix;
        index[i] = json::stringArrayIndex(keys[i], ix) ? ix : json::kNoIndex;
        anyIndex |= index[i] != json::kNoIndex;
    }
    const bool reordered =
        (repeat || anyIndex) && json::jsMemberOrder(ids.data(), index.data(), n, keyFrom, valueFrom);
    const size_t m = reordered ? keyFrom.size() : n;
    RootedSlots s(2 * m + 2);
    for (size_t j = 0; j < m; ++j) s.push(hpFromBits(values[reordered ? valueFrom[j] : j]));
    for (size_t j = 0; j < m; ++j) s.push(hpFromBits(keys[reordered ? keyFrom[j] : j]));
    keys.clear();
    values.clear();
    return buildObjectForm(s, 0, m);
}

//===----------------------------------------------------------------------===//
// Decoder Creation Helpers
//===----------------------------------------------------------------------===//

/// Returns the decoder without fields whose index is `ctor`, a null-cons constant. Not a GC point.
static uint64_t makeDecoder0(u16 ctor) {
    return nullConsWordFor(ctor);
}

/// Writes to `slot` the value `v` as a heap field must hold it, and returns the slot kind. A boxed Int, Float or Char
/// gives its raw value and kind 1, 2 or 3. Anything else gives `v` and kind 0. Not a GC point.
///
/// Compiled code reads a field, list head or tuple member of type Int, Float or Char as raw bits. A decoded value
/// normally has its kind already, and this is for one that arrives boxed. Such boxes exist only where BoxPolicy.hpp
/// permits them.
static u8 decodedSlot(Allocator& allocator, HPointer v, Unboxable& slot) {
    slot.p = v;
    if (isEmbeddedConstant(v)) return 0;
    void* obj = Allocator::resolveFast(v);
    switch (getTag(obj)) {
        case Tag_Int:
            slot.i = static_cast<ElmInt*>(obj)->value;
            return 1;
        case Tag_Float:
            slot.f = static_cast<ElmFloat*>(obj)->value;
            return 2;
        case Tag_Char:
            slot = alloc::unboxedChar(static_cast<ElmChar*>(obj)->value);
            return 3;
        default:
            return 0;
    }
}

/// Returns a decoder with index `ctor` and the one field `arg`, a word. A GC point.
static uint64_t makeDecoder1(u16 ctor, uint64_t arg) {
    HPointer payload = Export::decode(arg);
    size_t size = sizeof(Custom) + sizeof(Unboxable);
    size = (size + 7) & ~7;
    uint64_t roots[1];
    std::memcpy(&roots[0], &payload, sizeof(payload));
    Custom* dec = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&payload, &roots[0], sizeof(payload));
    dec->header.size = 1;
    dec->ctor = ctor;
    dec->unboxed = 0;
    dec->values[0].p = payload;
    return Export::encode(Allocator::instance().wrap(dec));
}

/// Returns a decoder with index `ctor` and the one field `arg`, of slot kind `kind`. A GC point.
static uint64_t makeDecoder1Kinded(u16 ctor, Unboxable arg, u8 kind) {
    return Export::encode(alloc::custom1(ctor, arg, static_cast<u8>(kind & 0x3)));
}

/// Returns a decoder with index `ctor` and the fields `arg1` and `arg2`, both words. A GC point.
static uint64_t makeDecoder2(u16 ctor, uint64_t arg1, uint64_t arg2) {
    HPointer p0 = Export::decode(arg1);
    HPointer p1 = Export::decode(arg2);
    size_t size = sizeof(Custom) + 2 * sizeof(Unboxable);
    size = (size + 7) & ~7;
    uint64_t roots[2];
    std::memcpy(&roots[0], &p0, sizeof(p0));
    std::memcpy(&roots[1], &p1, sizeof(p1));
    Custom* dec = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 2, 0x3));
    std::memcpy(&p0, &roots[0], sizeof(p0));
    std::memcpy(&p1, &roots[1], sizeof(p1));
    dec->header.size = 2;
    dec->ctor = ctor;
    dec->unboxed = 0;
    dec->values[0].p = p0;
    dec->values[1].p = p1;
    return Export::encode(Allocator::instance().wrap(dec));
}

/// Returns a decoder with index `ctor`, whose first field is the raw Int `arg1` and whose second is the word `arg2`. A
/// GC point.
static uint64_t makeDecoder2ip(u16 ctor, int64_t arg1, uint64_t arg2) {
    HPointer p1 = Export::decode(arg2);
    size_t size = sizeof(Custom) + 2 * sizeof(Unboxable);
    size = (size + 7) & ~7;
    // Only roots[1] is an HPointer, so the mask is 0x2.
    uint64_t roots[2] = { static_cast<uint64_t>(arg1), 0 };
    std::memcpy(&roots[1], &p1, sizeof(p1));
    Custom* dec = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 2, 0x2));
    std::memcpy(&p1, &roots[1], sizeof(p1));
    dec->header.size = 2;
    dec->ctor = ctor;
    dec->unboxed = 1;  // Int in slot 0
    dec->values[0].i = arg1;
    dec->values[1].p = p1;
    return Export::encode(Allocator::instance().wrap(dec));
}

/// Writes the payload of `result`, which must be the word of an `Ok`, to `v` as a heap field must hold it, and returns
/// its slot kind: a boxed Int, Float or Char is made raw (`decodedSlot`). A boxed `v` is not rooted. Not a GC point.
static u8 okSlotCanonical(Allocator& allocator, uint64_t result, Unboxable& v) {
    u8 kind = getOkSlot(result, v);
    if (kind == 0) kind = decodedSlot(allocator, v.p, v);
    return kind;
}

/// Returns `Ok` of the first field of `decoder`, which must be a `DEC_SUCCEED` or `DEC_NULL`. A GC point.
static uint64_t okFromDecoderSlot(Allocator& allocator, Custom* decoder) {
    Unboxable v = decoder->values[0];
    u8 kind = static_cast<u8>(decoder->unboxed & 0x3);
    if (kind == 0) kind = decodedSlot(allocator, v.p, v);
    return makeOkKinded(v, kind);
}

/// Calls the Elm function `callbackHP` with the arguments `vals`, at most 8, each passed in its own slot kind. Writes
/// the result to `out` and returns its slot kind. A GC point, and a boxed `out` is not rooted. `callbackHP` must be
/// current.
///
/// If `boxedResult`, the result must be of a type that is always boxed, as a decoder is, and the kind is 0. Otherwise
/// the result is asked for in the kind that the closure returns, if `vals` are exactly the arguments it still needs. If
/// they are fewer, the result is a closure, which is boxed. If they are more, the closure does not say what the last
/// call will return, so the result is asked for boxed. If it is an Int, Float or Char, making the box aborts the
/// process unless boxes are permitted (BoxPolicy.hpp), and a permitted box is then made raw (`decodedSlot`).
static u8 applyDecoderCallback(HPointer callbackHP, const alloc::RootedElems& vals, bool boxedResult,
                               Unboxable& out) {
    auto& allocator = Allocator::instance();
    const size_t n = vals.size();
    EvalParamLayoutN<8> layout{};
    layout.num_params = static_cast<unsigned short>(n);
    int64_t args[8];
    for (size_t i = 0; i < n; i++) {
        const u8 k = vals.kind(i);
        const Unboxable v = vals.get(i);
        layout.kinds[i] = k;
        switch (k) {
            case 0: args[i] = static_cast<int64_t>(Export::encode(v.p)); break;
            case 1: args[i] = v.i; break;
            case 2: std::memcpy(&args[i], &v.f, sizeof(double)); break;
            default: args[i] = static_cast<int64_t>(v.c); break;
        }
    }
    u8 want = 0;
    if (!boxedResult) {
        auto* cl = static_cast<Closure*>(Allocator::resolveFast(callbackHP));
        if (static_cast<size_t>(cl->n_values) + n == static_cast<size_t>(cl->max_values)) {
            want = static_cast<u8>(cl->result_kind & 0x3);
        }
    }
    const HPtr closure = HPtr::fromBits(Export::encode(callbackHP));
    switch (want) {
        case 1: {
            int64_t r = 0;
            eco_apply_closure_eval(closure, args, static_cast<uint32_t>(n), asLayout(&layout), &r, 1);
            out.i = r;
            return 1;
        }
        case 2: {
            double r = 0;
            eco_apply_closure_eval(closure, args, static_cast<uint32_t>(n), asLayout(&layout), &r, 2);
            out.f = r;
            return 2;
        }
        case 3: {
            uint32_t r = 0;
            eco_apply_closure_eval(closure, args, static_cast<uint32_t>(n), asLayout(&layout), &r, 3);
            out = alloc::unboxedChar(r);
            return 3;
        }
        default: {
            HPtr r = HPtr::fromBits(0);
            eco_apply_closure_eval(closure, args, static_cast<uint32_t>(n), asLayout(&layout), &r, 0);
            out.p = Export::decode(r.toBits());
            if (boxedResult) return 0;
            return decodedSlot(allocator, out.p, out);
        }
    }
}

//===----------------------------------------------------------------------===//
// Json.Auto decoding (eco/experimental's Json.Auto.decoder, a `json::kDecAuto` node)
//===----------------------------------------------------------------------===//
//
// A Json.Auto decoder decodes JSON to a value of a type that it knows by its type id. If the Value is a JSON view of
// that very type, the typed value in it is the answer. If the type is Json.Value, the Value is. For any other type that
// can be decoded, the JSON is first put on a tape, and the typed value is then built from the tape with the builder in
// DynamicBuilder.hpp. The tape holds no heap words, so the builder can allocate while the tape is read.
//
// The mapping between types and JSON is the one JsonMapping.hpp defines, here in the other direction, except for a
// `Hash.Hashed` (`AutoDecode`). The two must be kept in agreement by hand. An error is a `Json.Decode.Error`, with the
// path to the part that failed.

namespace {

/// Returns the text of `s` as UTF-8, a lone surrogate being written as the three bytes of its unit value (WTF-8). Not a
/// GC point.
std::string utf8OfStr(const json::Str& s) {
    if (s.form == json::Str::Form::Word) return elmStringToStd(s.word);
    if (s.form == json::Str::Form::Utf8) return std::string(s.utf8, s.len);
    std::u16string u;
    json::appendUnits(s, u);
    std::string out;
    for (char16_t c : u) {
        const uint32_t cp = c;
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    // Each unit was written by itself, so a surrogate pair is now two sequences of three bytes. Join them into one.
    std::string joined;
    for (size_t i = 0; i < out.size();) {
        const auto b = [&](size_t k) { return static_cast<unsigned char>(out[k]); };
        if (b(i) == 0xED && i + 5 < out.size() + 0 && b(i + 1) >= 0xA0 && b(i + 1) <= 0xAF && b(i + 3) == 0xED &&
            b(i + 4) >= 0xB0) {
            const uint32_t hi = 0xD000u | ((b(i + 1) & 0x3Fu) << 6) | (b(i + 2) & 0x3Fu);
            const uint32_t lo = 0xD000u | ((b(i + 4) & 0x3Fu) << 6) | (b(i + 5) & 0x3Fu);
            const uint32_t cp = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
            joined.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            joined.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            joined.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            joined.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            i += 6;
        } else {
            joined.push_back(out[i]);
            ++i;
        }
    }
    return joined;
}

/// Returns the UTF-16 units of `s`, which must be UTF-8 or WTF-8; nothing checks it.
std::u16string unitsOfUtf8(const std::string& s) {
    std::u16string u;
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    for (size_t i = 0; i < s.size();) {
        uint32_t c = p[i];
        size_t k = 1;
        if (c >= 0xF0 && i + 3 < s.size()) {
            c = ((c & 0x07u) << 18) | ((p[i + 1] & 0x3Fu) << 12) | ((p[i + 2] & 0x3Fu) << 6) | (p[i + 3] & 0x3Fu);
            k = 4;
        } else if (c >= 0xE0 && i + 2 < s.size()) {
            c = ((c & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
            k = 3;
        } else if (c >= 0xC0 && i + 1 < s.size()) {
            c = ((c & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
            k = 2;
        }
        if (c >= 0x10000) {
            u.push_back(static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10)));
            u.push_back(static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF)));
        } else {
            u.push_back(static_cast<char16_t>(c));
        }
        i += k;
    }
    return u;
}

/// Returns an Elm String of `text`, which is UTF-8 or WTF-8, as the strings of a tape are. A GC point unless `text` is
/// empty.
HPointer stringOfWtf8(const std::string& text) {
    for (unsigned char c : text)
        if (c >= 0x80) return allocString(unitsOfUtf8(text));
    return allocElmString(text);
}

/// Fills the document of `b` with the JSON of `root`, as `json::Cursor` reads it. A word that is no Value becomes a
/// null. Not a GC point. `root` must be current, and the document empty.
void emitTape(const json::Node& root, JsonTape::Document::Builder& b) {
    /// An array or object being written, with the position among its children.
    struct Frame {
        /// Starts at the first child of `n`, which must be an array or object.
        explicit Frame(const json::Node& n) : cursor(n), obj(n.kind == json::NodeKind::Object) {}
        json::Cursor cursor;
        bool obj;
    };
    std::vector<std::unique_ptr<Frame>> stack;
    json::Node cur = root;
    for (;;) {
        switch (cur.kind) {
        case json::NodeKind::Null:
        case json::NodeKind::Other: b.onNull(); break;
        case json::NodeKind::Bool: b.onBool(cur.boolean); break;
        case json::NodeKind::Int: b.onInt(cur.integer); break;
        case json::NodeKind::Float: b.onFloat(cur.number); break;
        case json::NodeKind::String: b.onStringUtf8(utf8OfStr(cur.str)); break;
        case json::NodeKind::Array:
            b.beginArray();
            stack.push_back(std::make_unique<Frame>(cur));
            break;
        case json::NodeKind::Object:
            b.beginObject();
            stack.push_back(std::make_unique<Frame>(cur));
            break;
        }
        for (;;) {
            if (stack.empty()) return;
            Frame& f = *stack.back();
            json::Str key;
            json::Node v;
            if (!f.cursor.next(f.obj ? &key : nullptr, &v)) {
                if (f.obj) b.endObject();
                else b.endArray();
                stack.pop_back();
                continue;
            }
            if (f.obj) b.onKeyUtf8(utf8OfStr(key));
            cur = v;
            break;
        }
    }
}

/// Returns the Value of the node `root` of `d`, which must not be a member node. A GC point.
HPointer valueOfTape(const JsonTape::Document& d, uint32_t root) {
    HeapSink sink;
    /// An array or object being read. `next` is its next child, or `JsonTape::kNone`.
    struct Frame {
        uint32_t next;
        bool obj;
    };
    std::vector<Frame> stack;
    // The result points into `u`, which must outlive it.
    auto str = [](const std::u16string& u) {
        JsonLex::Str s;
        s.isBytes = false;
        s.units = reinterpret_cast<const uint16_t*>(u.data());
        s.len = u.size();
        return s;
    };
    uint32_t cur = root;
    for (;;) {
        const JsonTape::Node& n = d.at(cur);
        switch (n.type) {
        case JsonTape::Type::Null: sink.onNull(); break;
        case JsonTape::Type::Bool: sink.onBool(n.boolean); break;
        case JsonTape::Type::Int: sink.onInt(n.integer); break;
        case JsonTape::Type::Float: sink.onFloat(n.number); break;
        case JsonTape::Type::String: {
            const std::u16string u = unitsOfUtf8(n.text);
            sink.onString(str(u));
            break;
        }
        case JsonTape::Type::Array:
            sink.beginArray();
            stack.push_back(Frame{n.first, false});
            break;
        case JsonTape::Type::Object:
            sink.beginObject();
            stack.push_back(Frame{n.first, true});
            break;
        }
        for (;;) {
            if (stack.empty()) return sink.vals[0];
            Frame& f = stack.back();
            if (f.next == JsonTape::kNone) {
                if (f.obj) sink.endObject();
                else sink.endArray();
                stack.pop_back();
                continue;
            }
            const uint32_t idx = f.next;
            const JsonTape::Node& child = d.at(idx);
            f.next = child.next;
            if (f.obj) {
                const std::u16string u = unitsOfUtf8(child.text);
                sink.onKey(str(u));
                cur = child.first;  // a member node holds its key; the value is its child
            } else {
                cur = idx;
            }
            break;
        }
    }
}

/// Returns whether `type` is the id of the primitive type `k`.
bool isPrimType(uint32_t type, EcoPrimKind k) {
    if (!tg::valid(type)) return false;
    const EcoTypeInfo& t = tg::info(type);
    return t.kind == EcoTypeKind::Primitive && t.data.primitive.prim_kind == k;
}

/// Returns the name of a part of the type `type` that is of a kind without JSON, or "" if it finds none. The parts are
/// the type itself and the types that its values can contain.
///
/// Functions, Bytes, Dynamic, Witness, Type, type variables and the types that `tg::isOpaque` gives have none. Any
/// other custom type that the type graph lists no constructors for is not found, though the mapping has no JSON for it
/// either. A Json.Value is taken to have JSON, whatever it holds and wherever it is. Results are kept for the life of
/// the thread, by type id, and registering another type graph does not discard them.
std::string unencodablePart(uint32_t type) {
    std::unordered_map<uint32_t, std::string>& cache = scratch().unencodable;
    if (auto it = cache.find(type); it != cache.end()) return it->second;
    std::vector<uint32_t> todo{type};
    std::vector<uint32_t> seen;
    std::string found;
    while (!todo.empty() && found.empty()) {
        const uint32_t id = todo.back();
        todo.pop_back();
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
        seen.push_back(id);
        if (!tg::valid(id)) {
            found = "a type variable";
            break;
        }
        const EcoBuiltin b = tg::builtinOf(id);
        if (b == EcoBuiltin::JsonValue) continue;
        const EcoTypeInfo& t = tg::info(id);
        if (t.kind == EcoTypeKind::Function || t.kind == EcoTypeKind::Polymorphic || b == EcoBuiltin::Dynamic ||
            b == EcoBuiltin::Witness || b == EcoBuiltin::Type || b == EcoBuiltin::Bytes || tg::isOpaque(id)) {
            tg::appendTypeName(id, found);
            break;
        }
        switch (t.kind) {
        case EcoTypeKind::List: todo.push_back(t.data.list.elem_type_id); break;
        case EcoTypeKind::Tuple:
            for (uint32_t i = 0; i < t.data.tuple.arity; ++i) todo.push_back(tg::fieldType(t.data.tuple.first_field + i));
            break;
        case EcoTypeKind::Record:
            for (uint32_t i = 0; i < t.data.record.field_count; ++i)
                todo.push_back(tg::fieldType(t.data.record.first_field + i));
            break;
        case EcoTypeKind::Custom:
        case EcoTypeKind::Wrapper:
        case EcoTypeKind::Nullable:
        case EcoTypeKind::Tagged:
            if (b == EcoBuiltin::Array) {
                todo.push_back(tg::arrayElemType(id));
            } else if (b == EcoBuiltin::Dict) {
                todo.push_back(tg::dictKeyType(id));
                todo.push_back(tg::dictValueType(id));
            } else if (b == EcoBuiltin::Set) {
                todo.push_back(tg::dictKeyType(tg::setDictType(id)));
            } else if (t.kind == EcoTypeKind::Nullable) {
                todo.push_back(t.data.nullable.field_type_id);
            } else {
                for (uint32_t c = 0; c < t.data.custom.ctor_count; ++c) {
                    const EcoCtorInfo* ci = tg::ctorAt(t, c);
                    if (!ci) continue;
                    for (uint32_t f = 0; f < tg::ctorFieldCount(ci); ++f) todo.push_back(tg::ctorFieldType(ci, f));
                }
            }
            break;
        default: break;
        }
    }
    cache.emplace(type, found);
    return found;
}

/// One decoding of a tape to a value of a given type, by the inverse of the mapping in JsonMapping.hpp.
///
/// A `Hash.Hashed` is an exception. It is decoded as an ordinary custom type, from an object with a "tag", and not from
/// the JSON that the mapping writes for it.
///
/// It keeps a reference to the document, which must outlive it and not change. It is for one call of `run`. It holds
/// roots, so it must be used and destroyed as `RootedSlots` describes.
///
/// It accepts more JSON than the mapping writes. A record may lack a field whose type is a Maybe, which is then
/// `Nothing`. Members that the type does not call for, and elements beyond those of a tuple, of a constructor's fields
/// or of a Dict's pair, are ignored. An Int may be written as a whole number with a fraction or exponent.
///
/// Decoding works through a stack of steps instead of recursing.
class AutoDecode {
public:
    /// Prepares to decode parts of `d`, to which it keeps a reference.
    explicit AutoDecode(const JsonTape::Document& d) : d_(d) {}

    /// Decodes node `root` to the type `type` and returns whether it could. A GC point.
    ///
    /// On success the value is in `*out`, which is not rooted, and an Int, Float or Char is raw. On failure `*out`
    /// means nothing, and `path`, `expecting` and `failNode` describe the failure.
    bool run(uint32_t root, uint32_t type, tg::Slot* out) {
        ops_.push_back(Op{OpKind::Decode, root, type, {}, 0});
        while (!ops_.empty()) {
            Op op = std::move(ops_.back());
            ops_.pop_back();
            bool ok = true;
            switch (op.kind) {
            case OpKind::Decode: ok = decode(op.node, op.type); break;
            case OpKind::End: ok = b_.end() || builderFailed(op.node); break;
            case OpKind::Select: ok = b_.selectSlot(static_cast<uint32_t>(op.index)) || builderFailed(op.node); break;
            case OpKind::Nothing: ok = b_.beginMaybe(op.type, false) || builderFailed(op.node); break;
            case OpKind::PutKey:
                ok = b_.putString(stringOfWtf8(std::string(op.text))) || builderFailed(op.node);
                break;
            case OpKind::Field: path.push_back(Step{true, op.text, 0}); break;
            case OpKind::Index: path.push_back(Step{false, {}, op.index}); break;
            case OpKind::Pop: path.pop_back(); break;
            }
            if (!ok) return false;
        }
        if (!b_.finishSlot(out)) return builderFailed(0);
        return true;
    }

    /// One level of the path to a failure: the member `name` of an object if `field`, and otherwise element `index` of
    /// an array. `name` refers to text of the tape, the type graph or a string literal.
    struct Step {
        bool field;
        std::string_view name;
        int64_t index;
    };
    std::vector<Step> path;  ///< Where `failNode` is, from the outermost level in.
    std::string expecting;   ///< What the failing node should have been, to follow "Expecting ".
    uint32_t failNode = 0;

private:
    /// The kinds of step.
    ///
    /// `Decode` decodes `node` to `type`. `End` ends the builder's innermost container. `Select` chooses the record
    /// field in slot `index` for the value that comes next. `Nothing` gives `Nothing` of the Maybe type `type`.
    /// `PutKey` gives the String `text` as the key of a Dict. The others keep `path` at the node being decoded: `Field`
    /// adds the member `text`, `Index` adds the element `index`, and `Pop` removes the last level.
    enum class OpKind : uint8_t { Decode, End, Select, Nothing, PutKey, Field, Index, Pop };
    /// A step to be done. `node` is also the node to blame if the builder refuses the step. The other members mean
    /// something only for the kinds that name them. `text` refers to text of the tape, the type graph or a string
    /// literal.
    struct Op {
        OpKind kind;
        uint32_t node;
        uint32_t type;
        std::string_view text;
        int64_t index;
    };

    const JsonTape::Document& d_;  // The caller's. It must outlive this object.
    dyn::Builder b_;
    std::vector<Op> ops_;          // The steps still to be done. The last is done next.

    /// Records that `node` should have been `what`, and returns false.
    bool fail(uint32_t node, std::string what) {
        expecting = std::move(what);
        failNode = node;
        return false;
    }
    /// Records at `node` that the builder refused a call, with its reason, and returns false.
    bool builderFailed(uint32_t node) { return fail(node, "a value Json.Auto can build: " + b_.error()); }

    /// Adds a step, to be done before all those already waiting.
    void push(OpKind k, uint32_t node = 0, uint32_t type = 0, std::string_view text = {}, int64_t index = 0) {
        ops_.push_back(Op{k, node, type, text, index});
    }
    /// Adds the steps that decode `node` to `type` as element `i` of an array. They are done before all those already
    /// waiting.
    void element(uint32_t node, uint32_t type, int64_t i) {
        push(OpKind::Pop);
        push(OpKind::Decode, node, type);
        push(OpKind::Index, 0, 0, {}, i);
    }
    /// Adds the steps that decode the first `count` elements of `arr` to `elem`, or all if it has fewer, first to last.
    /// They are done before all those already waiting.
    void elements(const JsonTape::Node& arr, uint32_t elem, uint32_t count) {
        std::vector<uint32_t> kids;
        for (uint32_t c = arr.first; c != JsonTape::kNone && kids.size() < count; c = d_.at(c).next) kids.push_back(c);
        for (size_t i = kids.size(); i-- > 0;) element(kids[i], elem, static_cast<int64_t>(i));
    }

    /// Decodes `node` to `type`, and returns false if it has recorded a failure. A GC point.
    ///
    /// A Json.Value, a value of a primitive type, a `Nothing` and a constructor without fields are given to the builder
    /// at once. For any other value, this begins it in the builder and adds the steps for its parts, so a true result
    /// does not mean that the parts are good.
    bool decode(uint32_t node, uint32_t type) {
        const JsonTape::Node& n = d_.at(node);
        if (!tg::valid(type)) return fail(node, "a value of a known type");
        const EcoBuiltin bi = tg::builtinOf(type);
        if (bi == EcoBuiltin::JsonValue) {
            HPointer v = valueOfTape(d_, node);
            return b_.putValue(v) || builderFailed(node);
        }
        const EcoTypeInfo& t = tg::info(type);
        switch (t.kind) {
        case EcoTypeKind::Primitive:
            switch (t.data.primitive.prim_kind) {
            case EcoPrimKind::Int: {
                i64 v;
                if (n.type == JsonTape::Type::Int) return b_.putInt(n.integer) || builderFailed(node);
                if (n.type == JsonTape::Type::Float && (n.number == 0.0 || json::floatIsInt(n.number, &v)))
                    return b_.putInt(n.number == 0.0 ? 0 : v) || builderFailed(node);
                return fail(node, "an INT");
            }
            case EcoPrimKind::Float:
                if (n.type == JsonTape::Type::Int) return b_.putFloat(static_cast<double>(n.integer)) || builderFailed(node);
                if (n.type == JsonTape::Type::Float) return b_.putFloat(n.number) || builderFailed(node);
                if (n.type == JsonTape::Type::Null) return b_.putFloat(std::nan("")) || builderFailed(node);
                return fail(node, "a FLOAT");
            case EcoPrimKind::Char: {
                if (n.type == JsonTape::Type::String) {
                    const std::u16string u = unitsOfUtf8(n.text);
                    if (u.size() == 1 && !(u[0] >= 0xD800 && u[0] <= 0xDFFF)) return b_.putChar(u[0]) || builderFailed(node);
                    if (u.size() == 2 && u[0] >= 0xD800 && u[0] <= 0xDBFF && u[1] >= 0xDC00 && u[1] <= 0xDFFF)
                        return b_.putChar(0x10000 + ((u[0] - 0xD800u) << 10) + (u[1] - 0xDC00u)) || builderFailed(node);
                    if (u.size() == 1) return b_.putChar(u[0]) || builderFailed(node);
                }
                return fail(node, "a CHAR (a string of one character)");
            }
            case EcoPrimKind::Bool:
                if (n.type == JsonTape::Type::Bool) return b_.putBool(n.boolean) || builderFailed(node);
                return fail(node, "a BOOL");
            case EcoPrimKind::String:
                if (n.type == JsonTape::Type::String) return b_.putString(stringOfWtf8(n.text)) || builderFailed(node);
                return fail(node, "a STRING");
            case EcoPrimKind::Unit:
                if (n.type == JsonTape::Type::Null) return b_.putUnit() || builderFailed(node);
                return fail(node, "null");
            }
            return fail(node, "a value");
        case EcoTypeKind::List:
            if (n.type != JsonTape::Type::Array) return fail(node, "a LIST");
            if (!b_.beginList(type)) return builderFailed(node);
            push(OpKind::End, node);
            elements(n, t.data.list.elem_type_id, n.count);
            return true;
        case EcoTypeKind::Tuple: {
            const uint32_t arity = t.data.tuple.arity;
            if (n.type != JsonTape::Type::Array) return fail(node, "an ARRAY");
            if (n.count < arity)
                return fail(node, "a LONGER array. Need index " + std::to_string(n.count) + " but only see " +
                                      std::to_string(n.count) + " entries");
            if (!b_.beginTuple(type)) return builderFailed(node);
            push(OpKind::End, node);
            std::vector<uint32_t> kids;
            for (uint32_t c = n.first; c != JsonTape::kNone && kids.size() < arity; c = d_.at(c).next) kids.push_back(c);
            for (size_t i = kids.size(); i-- > 0;)
                element(kids[i], tg::fieldType(t.data.tuple.first_field + static_cast<uint32_t>(i)), static_cast<int64_t>(i));
            return true;
        }
        case EcoTypeKind::Record: {
            if (n.type != JsonTape::Type::Object) return fail(node, "an OBJECT");
            const uint32_t nf = t.data.record.field_count;
            struct F {
                const char* name;
                uint32_t slot;
                uint32_t type;
                uint32_t member;
            };
            std::vector<F> fields(nf);
            for (uint32_t k = 0; k < nf; ++k) {
                const uint32_t slot = tg::recordSlotInNameOrder(type, k);
                const char* name = tg::fieldName(t.data.record.first_field + slot);
                fields[k] = F{name ? name : "", slot, tg::fieldType(t.data.record.first_field + slot), JsonTape::kNone};
            }
            // Json.Auto writes the members in field-name order, so first compare them with the fields one to one. That
            // is used only if all match and there is no other member: a repeated key, of which the last value counts,
            // would otherwise be missed.
            bool probed = n.count == nf;
            uint32_t m = n.first;
            for (uint32_t k = 0; probed && k < nf; ++k) {
                if (m == JsonTape::kNone || d_.at(m).text != fields[k].name) {
                    probed = false;
                    break;
                }
                fields[k].member = d_.at(m).first;
                m = d_.at(m).next;
            }
            if (!probed) {
                for (F& f : fields) f.member = d_.member(n, f.name);
            }
            for (const F& f : fields)
                if (f.member == JsonTape::kNone && tg::builtinOf(f.type) != EcoBuiltin::Maybe)
                    return fail(node, std::string("an OBJECT with a field named `") + f.name + "`");
            if (!b_.beginRecord(type)) return builderFailed(node);
            push(OpKind::End, node);
            for (size_t k = fields.size(); k-- > 0;) {
                const F& f = fields[k];
                push(OpKind::Pop);
                if (f.member == JsonTape::kNone) {
                    push(OpKind::Nothing, node, f.type);
                } else {
                    push(OpKind::Decode, f.member, f.type);
                }
                push(OpKind::Select, node, 0, {}, f.slot);
                push(OpKind::Field, 0, 0, f.name);
            }
            return true;
        }
        case EcoTypeKind::Custom:
        case EcoTypeKind::Wrapper:
        case EcoTypeKind::Nullable:
        case EcoTypeKind::Tagged:
            return decodeCustom(node, n, type, t, bi);
        case EcoTypeKind::Function:
        case EcoTypeKind::Polymorphic: break;
        }
        return fail(node, "a value of a type Json.Auto can decode");
    }

    /// Does what `decode` does for a type of the kinds `Custom`, `Wrapper`, `Nullable` and `Tagged`, which include
    /// Maybe, Dict, Set and Array. `n`, `t` and `bi` must be the node, the type's description and its builtin.
    bool decodeCustom(uint32_t node, const JsonTape::Node& n, uint32_t type, const EcoTypeInfo& t, EcoBuiltin bi) {
        if (bi == EcoBuiltin::Maybe) {
            const uint32_t payload = json::maybePayloadType(type);
            if (json::bracketsPayload(payload)) {
                if (n.type != JsonTape::Type::Array || n.count > 1)
                    return fail(node, "an ARRAY of at most one element ([] for Nothing, [x] for Just x)");
                if (n.count == 0) return b_.beginMaybe(type, false) || builderFailed(node);
                if (!b_.beginMaybe(type, true)) return builderFailed(node);
                push(OpKind::End, node);
                element(n.first, payload, 0);
                return true;
            }
            if (n.type == JsonTape::Type::Null) return b_.beginMaybe(type, false) || builderFailed(node);
            if (!b_.beginMaybe(type, true)) return builderFailed(node);
            push(OpKind::End, node);
            push(OpKind::Decode, node, payload);
            return true;
        }
        if (bi == EcoBuiltin::Dict) {
            const uint32_t kt = tg::dictKeyType(type), vt = tg::dictValueType(type);
            if (isPrimType(kt, EcoPrimKind::String)) {
                if (n.type != JsonTape::Type::Object) return fail(node, "an OBJECT");
                if (!b_.beginDict(type)) return builderFailed(node);
                push(OpKind::End, node);
                std::vector<uint32_t> members;
                for (uint32_t c = n.first; c != JsonTape::kNone; c = d_.at(c).next) members.push_back(c);
                for (size_t i = members.size(); i-- > 0;) {
                    const JsonTape::Node& m = d_.at(members[i]);
                    push(OpKind::Pop);
                    push(OpKind::Decode, m.first, vt);
                    push(OpKind::PutKey, node, 0, m.text);
                    push(OpKind::Field, 0, 0, m.text);
                }
                return true;
            }
            if (n.type != JsonTape::Type::Array) return fail(node, "an ARRAY of [key, value] pairs");
            if (!b_.beginDict(type)) return builderFailed(node);
            push(OpKind::End, node);
            std::vector<uint32_t> pairs;
            for (uint32_t c = n.first; c != JsonTape::kNone; c = d_.at(c).next) pairs.push_back(c);
            for (size_t i = pairs.size(); i-- > 0;) {
                const JsonTape::Node& p = d_.at(pairs[i]);
                if (p.type != JsonTape::Type::Array || p.count < 2) {
                    path.push_back(Step{false, {}, static_cast<int64_t>(i)});
                    return fail(pairs[i], "an ARRAY of two elements, a key and a value");
                }
                push(OpKind::Pop);
                element(d_.at(p.first).next, vt, 1);
                element(p.first, kt, 0);
                push(OpKind::Index, 0, 0, {}, static_cast<int64_t>(i));
            }
            return true;
        }
        if (bi == EcoBuiltin::Set) {
            if (n.type != JsonTape::Type::Array) return fail(node, "an ARRAY");
            if (!b_.beginSet(type)) return builderFailed(node);
            push(OpKind::End, node);
            elements(n, tg::dictKeyType(tg::setDictType(type)), n.count);
            return true;
        }
        if (bi == EcoBuiltin::Array) {
            if (n.type != JsonTape::Type::Array) return fail(node, "an ARRAY");
            if (!b_.beginArray(type)) return builderFailed(node);
            push(OpKind::End, node);
            elements(n, tg::arrayElemType(type), n.count);
            return true;
        }
        // Any other custom type is {"tag": name}, with a member "contents" if the constructor has fields.
        if (n.type != JsonTape::Type::Object) return fail(node, "an OBJECT with a field named `tag`");
        const uint32_t tagNode = d_.member(n, "tag");
        if (tagNode == JsonTape::kNone || d_.at(tagNode).type != JsonTape::Type::String)
            return fail(node, "an OBJECT with a field named `tag`");
        const std::string& tag = d_.at(tagNode).text;
        const EcoCtorInfo* ctor = nullptr;
        for (uint32_t i = 0; i < t.data.custom.ctor_count && !ctor; ++i) {
            const EcoCtorInfo* c = tg::ctorAt(t, i);
            if (c && tg::ctorName(c) && tag == tg::ctorName(c)) ctor = c;
        }
        if (!ctor) {
            std::string names;
            for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
                const EcoCtorInfo* c = tg::ctorAt(t, i);
                if (!c || !tg::ctorName(c)) continue;
                if (!names.empty()) names += ", ";
                names += tg::ctorName(c);
            }
            path.push_back(Step{true, "tag", 0});
            return fail(tagNode, "one of the tags " + names);
        }
        const uint32_t nargs = tg::ctorFieldCount(ctor);
        if (!b_.beginCtor(type, tag)) return builderFailed(node);
        if (nargs == 0) return true;
        const uint32_t contents = d_.member(n, "contents");
        if (contents == JsonTape::kNone) return fail(node, "an OBJECT with a field named `contents`");
        push(OpKind::End, node);
        push(OpKind::Pop);
        if (nargs == 1) {
            push(OpKind::Decode, contents, tg::ctorFieldType(ctor, 0));
        } else {
            const JsonTape::Node& c = d_.at(contents);
            if (c.type != JsonTape::Type::Array || c.count < nargs) {
                path.push_back(Step{true, "contents", 0});
                return fail(contents, "an ARRAY of " + std::to_string(nargs) + " elements");
            }
            std::vector<uint32_t> kids;
            for (uint32_t k = c.first; k != JsonTape::kNone && kids.size() < nargs; k = d_.at(k).next) kids.push_back(k);
            for (size_t i = kids.size(); i-- > 0;)
                element(kids[i], tg::ctorFieldType(ctor, static_cast<uint32_t>(i)), static_cast<int64_t>(i));
        }
        push(OpKind::Field, 0, 0, "contents");
        return true;
    }
};

}  // namespace

/// Decodes the whole of `doc` to the type `typeId` and returns the `Result`. A GC point.
///
/// An error is a `Failure` holding the part that failed, inside a `Field` or `Index` for each level of the path to it.
static uint64_t decodeAutoTape(uint32_t typeId, const JsonTape::Document& doc) {
    AutoDecode ad(doc);
    tg::Slot out{};
    if (ad.run(0, typeId, &out)) {
        Unboxable slot;
        std::memcpy(&slot, &out.bits, sizeof slot);
        const u8 kind = out.kind != 0 ? static_cast<u8>(out.kind)
                                      : decodedSlot(Allocator::instance(), slot.p, slot);
        return makeOkKinded(slot, kind);
    }
    HPointer failed = valueOfTape(doc, ad.failNode);
    HPointer result = hpFromBits(makeFailure("Expecting " + ad.expecting, failed));
    StackRootGuard resultRoot(&result);
    for (size_t i = ad.path.size(); i-- > 0;) {
        const AutoDecode::Step& st = ad.path[i];
        if (st.field) {
            HPointer key = stringOfWtf8(std::string(st.name));
            result = hpFromBits(wrapField(key, hpBits(result)));
        } else {
            result = hpFromBits(wrapIndex(st.index, hpBits(result)));
        }
    }
    return hpBits(result);
}

/// Returns the `Result` of the Json.Auto decoder for the type `typeId` on the Value `valueHP`. A GC point. If
/// `unencodablePart` finds a part of the type, the result is an `Err` that names it, unless `valueHP` is a view of the
/// type itself.
static uint64_t decodeAuto(uint32_t typeId, HPointer valueHP) {
    StackRootGuard valueRoot(&valueHP);
    const Custom* c = nullptr;
    // A view of the type itself holds the answer.
    if (json::classify(hpBits(valueHP), &c) == json::Kind::View && static_cast<uint32_t>(c->values[0].i) == typeId)
        return makeOk(c->values[1].p);
    const std::string part = unencodablePart(typeId);
    if (!part.empty()) {
        std::string name;
        tg::appendTypeName(typeId, name);
        return makeFailure("Json.Auto cannot decode " + name + ": it contains " + part, valueHP);
    }
    if (tg::builtinOf(typeId) == EcoBuiltin::JsonValue) return makeOk(valueHP);
    JsonTape::Document doc;
    {
        JsonTape::Document::Builder tb{doc};
        emitTape(json::nodeOfWord(hpBits(valueHP)), tb);
    }
    return decodeAutoTape(typeId, doc);
}

//===----------------------------------------------------------------------===//
// Decoder Execution
//===----------------------------------------------------------------------===//

/// The field cache of one call of `Json.run` or `Json.runOnString`: where its `field` decoders last found their names.
///
/// Objects of one parse with the same keys in the same order usually share the array of their keys, and records of one
/// type have the same fields. A decoder that is run on many of them therefore often needs to search only once. An entry
/// says at which index a decoder found its name in an array of keys, or in the fields of a record type.
///
/// Decoders and arrays of keys are compared as words. Equal words are the same object. Different words may be equal
/// values, so a miss means only that the caller must search.
///
/// An object makes itself `current` for the thread and puts the previous one back when destroyed, so a run started by
/// an Elm callback does not use the outer run's cache. It holds roots, so it must be used and destroyed as
/// `RootedSlots` describes. It cannot be copied.
struct DecodeCtx {
    /// The number of entries of each of the two kinds. When all are used, the oldest is replaced.
    static constexpr uint32_t kEntries = 32;
    /// The thread's innermost cache, or null if there is none. It is on the stack of the call that made it.
    static thread_local DecodeCtx* current;

    // Entries for plain objects
    RootedSlots words;  ///< Two for each entry: the decoder, and the array form of the keys. No C++ memory until used.
    uint32_t index[kEntries] = {};
    uint32_t count = 0, next = 0;  ///< The entries in use, and the one to replace next once all are.
    DecodeCtx* saved;  ///< The `current` to put back, which outlives this object, or null.

    /// Creates an empty cache and makes it `current`.
    DecodeCtx() : saved(current) { current = this; }
    ~DecodeCtx() { current = saved; }
    DecodeCtx(const DecodeCtx&) = delete;
    DecodeCtx& operator=(const DecodeCtx&) = delete;

    /// Returns the index at which the decoder `node` found its name in the keys `keys`, an array form, or `UINT32_MAX`
    /// if the cache has no entry for the two words.
    uint32_t find(uint64_t node, uint64_t keys) const {
        for (uint32_t e = 0; e < count; ++e)
            if (hpBits(words[2 * e]) == node && hpBits(words[2 * e + 1]) == keys) return index[e];
        return UINT32_MAX;
    }

    // Entries for records in JSON views. Type ids are not heap words, so they are kept apart from the roots.
    RootedSlots typedWords;  ///< The decoder of each entry.
    uint32_t typedType[kEntries] = {}, typedIndex[kEntries] = {};
    uint32_t typedCount = 0, typedNext = 0;  ///< As `count` and `next`.

    /// Returns the position, in field-name order, at which the decoder `node` found its name among the fields of the
    /// record type `type`, or `UINT32_MAX` if the cache has no entry for the two.
    uint32_t findTyped(uint64_t node, uint32_t type) const {
        for (uint32_t e = 0; e < typedCount; ++e)
            if (typedType[e] == type && hpBits(typedWords[e]) == node) return typedIndex[e];
        return UINT32_MAX;
    }

    /// Records that the decoder `node` found its name at position `k`, in field-name order, of the record type `type`.
    /// Not a GC point.
    void storeTyped(uint64_t node, uint32_t type, uint32_t k) {
        uint32_t e;
        if (typedCount < kEntries) {
            e = typedCount++;
            typedWords.push(hpFromBits(node));
        } else {
            e = typedNext;
            typedNext = (typedNext + 1) % kEntries;
            typedWords[e] = hpFromBits(node);
        }
        typedType[e] = type;
        typedIndex[e] = k;
    }

    /// Records that the decoder `node` found its name at index `i` of the keys `keys`, an array form. Not a GC point.
    void store(uint64_t node, uint64_t keys, uint32_t i) {
        uint32_t e;
        if (count < kEntries) {
            e = count++;
            words.push(hpFromBits(node));
            words.push(hpFromBits(keys));
        } else {
            e = next;
            next = (next + 1) % kEntries;
            words[2 * e] = hpFromBits(node);
            words[2 * e + 1] = hpFromBits(keys);
        }
        index[e] = i;
    }
};

thread_local DecodeCtx* DecodeCtx::current = nullptr;

// Defined below, with its comment. It and the functions before it call each other.
static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn);

// elm/json decodes the elements of an array and the members of an object from the first to the last, and reports the
// first failure. For plain arrays and objects, `list` and `keyValuePairs` below decode from the last, which suits
// building a list. After a failure they call one of the next two functions, which decode again from the front to find
// the error to report. That relies on the decoder failing again on the same Value.

/// Returns `Err (Index i e)` for the first element `i` of `arrayHP` on which the decoder `elemDecHP` fails, where `e`
/// is its error. A GC point.
///
/// `arrayHP` must be an array form of `len` elements, and the decoder must fail on one of them (asserted). In a build
/// without assertions the error is otherwise a general one.
static uint64_t firstFailingElement(HPointer elemDecHP, HPointer arrayHP, u32 len) {
    StackRootGuard roots(&elemDecHP, &arrayHP);
    for (u32 i = 0; i < len; i++) {
        const Custom* array = static_cast<const Custom*>(Allocator::resolveFast(arrayHP));
        uint64_t result = runDecoder(elemDecHP, json::arrayAt(array, i));
        if (!isOk(result)) return wrapIndex(i, result);
    }
    assert(false && "firstFailingElement: no element fails on the rescan");
    return makeFailure("Expecting a LIST", arrayHP);
}

/// Returns `Err (Field key e)` for the first member of `objectHP` on whose value the decoder `valDecHP` fails, where
/// `key` is the member's key and `e` the decoder's error. A GC point.
///
/// `objectHP` must be a `json::kObject`, and the decoder must fail on one of its values (asserted). In a build without
/// assertions the error is otherwise a general one.
static uint64_t firstFailingField(HPointer valDecHP, HPointer objectHP) {
    StackRootGuard roots(&valDecHP, &objectHP);
    const u32 n = json::objectSize(static_cast<const Custom*>(Allocator::resolveFast(objectHP)));
    for (u32 i = 0; i < n; i++) {
        const Custom* obj = static_cast<const Custom*>(Allocator::resolveFast(objectHP));
        uint64_t result = runDecoder(valDecHP, json::arrayAt(json::objectValues(obj), i));
        if (!isOk(result)) {
            obj = static_cast<const Custom*>(Allocator::resolveFast(objectHP));
            return wrapField(hpFromBits(json::arrayAt(json::objectKeys(obj), i)), result);
        }
    }
    assert(false && "firstFailingField: no member fails on the rescan");
    return makeFailure("Expecting an OBJECT", objectHP);
}

// ---- Decoding JSON views in place -------------------------------------------------------------------------
//
// A decoder that looks inside a JSON view reads its children as nodes (JsonMapping.hpp), so that no Value has to be
// made for each child. A node holds heap words that are not rooted. The two classes below keep nodes across GC points:
// they root the words, and give the nodes back with the words brought up to date. The bits of a slot of a kind other
// than 0 are raw. The collector must never see them, so they are kept as they are.

namespace {

/// A node that stays usable across GC points.
///
/// It holds roots until it is destroyed, so it nests with other guards as `StackRootGuard` describes. It cannot be
/// copied or moved.
class RootedNode {
public:
    /// Keeps a copy of `n`, which must be current.
    explicit RootedNode(const json::Node& n)
        : n_(n),
          w_(hpFromBits(n.word != 0 ? n.word : hpBits(listNil()))),
          a_(hpFromBits(n.slot.kind == 0 && n.slot.bits != 0 ? n.slot.bits : hpBits(listNil()))),
          b_(hpFromBits(n.slot2.kind == 0 && n.slot2.bits != 0 ? n.slot2.bits : hpBits(listNil()))),
          guard_(&w_, &a_, &b_) {}

    /// Returns the node with its words brought up to date. They are stale again after the next GC point.
    json::Node get() const {
        json::Node n = n_;
        if (n_.word != 0) n.word = hpBits(w_);
        if (n.str.form == json::Str::Form::Word && n_.word != 0) n.str.word = n.word;
        if (n_.slot.kind == 0 && n_.slot.bits != 0) n.slot.bits = hpBits(a_);
        if (n_.slot2.kind == 0 && n_.slot2.bits != 0) n.slot2.bits = hpBits(b_);
        return n;
    }

private:
    json::Node n_;           // As given. Its heap words may be stale.
    HPointer w_, a_, b_;     // The words of `word`, `slot` and `slot2`, or `[]` for one that has none.
    StackRootGuard guard_;
};

/// The children of a node, which stay usable across GC points. A `json::Cursor` does not.
///
/// It holds roots, so it must be used and destroyed as `RootedSlots` describes.
class NodeChildren {
public:
    /// Copies the children of `n`, and the keys if `n` is an object. `n` must be current. Not a GC point.
    explicit NodeChildren(const json::Node& n) : roots_(16) {
        json::Cursor c(n);
        json::Str k;
        json::Node v;
        while (c.next(&k, &v)) {
            Entry e;
            e.key = k;
            e.node = v;
            if (k.form == json::Str::Form::Word && k.word != 0) e.rKey = root(k.word);
            if (v.word != 0) e.rWord = root(v.word);
            if (v.src != json::Node::Src::Scalar && v.src != json::Node::Src::Word) {
                if (v.slot.kind == 0 && v.slot.bits != 0) e.rSlot = root(v.slot.bits);
                if (v.slot2.kind == 0 && v.slot2.bits != 0) e.rSlot2 = root(v.slot2.bits);
            }
            entries_.push_back(e);
        }
    }

    /// Returns the number of children.
    size_t size() const { return entries_.size(); }

    /// Returns child `i`, which must be less than `size()`. Its heap words are stale after the next GC point.
    json::Node node(size_t i) const {
        const Entry& e = entries_[i];
        json::Node n = e.node;
        if (e.rWord != SIZE_MAX) {
            n.word = hpBits(roots_[e.rWord]);
            if (n.str.form == json::Str::Form::Word) n.str.word = n.word;
        }
        if (e.rSlot != SIZE_MAX) n.slot.bits = hpBits(roots_[e.rSlot]);
        if (e.rSlot2 != SIZE_MAX) n.slot2.bits = hpBits(roots_[e.rSlot2]);
        return n;
    }
    /// Returns the key of child `i`, which must be less than `size()`, if the children are those of an object. A heap
    /// word in it is stale after the next GC point.
    json::Str key(size_t i) const {
        json::Str k = entries_[i].key;
        if (entries_[i].rKey != SIZE_MAX) k.word = hpBits(roots_[entries_[i].rKey]);
        return k;
    }

private:
    /// One child as the cursor gave it, and the positions in `roots_` of its heap words, `SIZE_MAX` for one it lacks.
    struct Entry {
        json::Str key;
        json::Node node;
        size_t rKey = SIZE_MAX, rWord = SIZE_MAX, rSlot = SIZE_MAX, rSlot2 = SIZE_MAX;
    };
    std::vector<Entry> entries_;
    RootedSlots roots_;

    /// Roots `w` and returns its position in `roots_`.
    size_t root(uint64_t w) {
        roots_.push(hpFromBits(w));
        return roots_.size() - 1;
    }
};

/// Returns an Elm String of the text of `s`: the String itself if `s` refers to one, and otherwise a new one. A GC
/// point.
HPointer stringOfStr(const json::Str& s) {
    json::Node n;
    n.kind = json::NodeKind::String;
    n.str = s;
    if (s.form == json::Str::Form::Word) n.word = s.word;
    return json::valueOf(n);
}

}  // namespace

// Defined below, with its comment.
static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn);

/// Returns the `Ok` of the decoder `decoderHP` on the node `n`, or 0 if this function does not handle the two. A GC
/// point if the result is not 0. `n` must be current.
///
/// It is a shortcut past `runDecoderNode` for the decoders `string`, `int`, `float` and `bool`. It gives 0 for any
/// other decoder, for a node that the decoder would refuse, and for some that it would accept, such as a whole Float
/// for `int`.
static uint64_t decodeScalarNode(HPointer decoderHP, const json::Node& n) {
    if (decoderHP.ptr_ind == 0 || !isNullConsBits(hpBits(decoderHP)) || n.src != json::Node::Src::Scalar) return 0;
    Unboxable u;
    switch (nullConsTagBits(hpBits(decoderHP))) {
        case DEC_STRING:
            if (n.kind != json::NodeKind::String || n.str.form != json::Str::Form::Word) return 0;
            return makeOk(hpFromBits(n.str.word));
        case DEC_INT:
            if (n.kind != json::NodeKind::Int) return 0;
            u.i = n.integer;
            return makeOkKinded(u, 1);
        case DEC_FLOAT:
            if (n.kind == json::NodeKind::Float) u.f = n.number;
            else if (n.kind == json::NodeKind::Int) u.f = static_cast<f64>(n.integer);
            else return 0;
            return makeOkKinded(u, 2);
        case DEC_BOOL:
            if (n.kind != json::NodeKind::Bool) return 0;
            return makeOk(n.boolean ? elmTrue() : elmFalse());
        default:
            return 0;
    }
}

/// Returns the `Result` of the decoder `decoderHP` on the node `nodeIn`, which must be current. A GC point.
///
/// Except for a Maybe in a `Hash.Hashed`, which `json::valueOf` describes, it is what `runDecoder` gives for the node's
/// Value.
static uint64_t runDecoderNode(HPointer decoderHP, const json::Node& nodeIn) {
    auto& allocator = Allocator::instance();
    if (nodeIn.src == json::Node::Src::Word) return runDecoder(decoderHP, nodeIn.word);
    StackRootGuard decRoot(&decoderHP);
    RootedNode in(nodeIn);
    const json::Node n0 = in.get();
    // The node's Value, for the decoders and errors that need one. A GC point.
    auto value = [&]() -> HPointer { return json::valueOf(in.get()); };
    const u16 dctor = decoderHP.ptr_ind != 0 ? static_cast<u16>(isNullConsBits(hpBits(decoderHP)) ? nullConsTagBits(hpBits(decoderHP)) : 0)
                                             : static_cast<Custom*>(Allocator::resolveFast(decoderHP))->ctor;
    switch (dctor) {
        case DEC_STRING:
            if (n0.kind != json::NodeKind::String) return expecting("a STRING", value());
            return makeOk(stringOfStr(n0.str));
        case DEC_BOOL:
            if (n0.kind != json::NodeKind::Bool) return expecting("a BOOL", value());
            return makeOk(n0.boolean ? elmTrue() : elmFalse());
        case DEC_INT: {
            i64 v;
            if (n0.kind == json::NodeKind::Int) {
                v = n0.integer;
            } else if (n0.kind == json::NodeKind::Float && (n0.number == 0.0 || json::floatIsInt(n0.number, &v))) {
                if (n0.number == 0.0) v = 0;
            } else {
                return expecting("an INT", value());
            }
            Unboxable u;
            u.i = v;
            return makeOkKinded(u, 1);
        }
        case DEC_FLOAT: {
            if (n0.kind != json::NodeKind::Int && n0.kind != json::NodeKind::Float) return expecting("a FLOAT", value());
            Unboxable u;
            u.f = n0.kind == json::NodeKind::Int ? static_cast<f64>(n0.integer) : n0.number;
            return makeOkKinded(u, 2);
        }
        case DEC_NULL:
            if (n0.kind != json::NodeKind::Null) return expecting("null", value());
            return okFromDecoderSlot(allocator, static_cast<Custom*>(Allocator::resolveFast(decoderHP)));
        case DEC_VALUE:
            return makeOk(value());
        case DEC_FIELD: {
            HPointer nameHP = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[0].p;
            HPointer nestedHP = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[1].p;
            StackRootGuard roots(&nameHP, &nestedHP);
            auto missing = [&]() {
                return "an OBJECT with a field named `" + elmStringToStd(hpBits(nameHP)) + "`";
            };
            if (n0.kind != json::NodeKind::Object) return expecting(missing(), value());
            // Finding the member is not a GC point. The fields of a record are compared by name before any node is made
            // for them.
            json::Node child;
            bool found = false;
            if (n0.src == json::Node::Src::Typed) {
                const tg::View v = tg::view(n0.slot);
                if (v.form == tg::Form::Record) {
                    DecodeCtx* ctx = DecodeCtx::current;
                    uint32_t k = ctx ? ctx->findTyped(hpBits(decoderHP), n0.slot.type) : UINT32_MAX;
                    if (k == UINT32_MAX) {
                        for (uint32_t j = 0; j < v.count && k == UINT32_MAX; ++j)
                            if (json::strEqualWord(json::Str::ofUtf8(tg::childName(v, j)), hpBits(nameHP))) k = j;
                        if (k != UINT32_MAX && ctx) ctx->storeTyped(hpBits(decoderHP), n0.slot.type, k);
                    }
                    if (k == UINT32_MAX) return expecting(missing(), value());
                    child = json::nodeOfSlot(tg::child(v, k));
                    found = true;
                }
            }
            if (!found) {
                json::Cursor c(n0);
                json::Str k;
                json::Node v;
                while (!found && c.next(&k, &v)) {
                    if (json::strEqualWord(k, hpBits(nameHP))) {
                        child = v;
                        found = true;
                    }
                }
            }
            if (!found) return expecting(missing(), value());
            if (uint64_t fast = decodeScalarNode(nestedHP, child)) return fast;
            uint64_t result = runDecoderNode(nestedHP, child);
            return isOk(result) ? result : wrapField(nameHP, result);
        }
        case DEC_INDEX: {
            const int64_t index = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[0].i;
            HPointer nestedHP = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[1].p;
            StackRootGuard roots(&nestedHP);
            if (n0.kind != json::NodeKind::Array) return expecting("an ARRAY", value());
            json::Node child;
            int64_t count = 0;
            {
                json::Cursor c(n0);
                json::Node v;
                while (c.next(nullptr, &v)) {
                    if (count == index) child = v;
                    ++count;
                }
            }
            if (index < 0 || index >= count)
                return expecting("a LONGER array. Need index " + std::to_string(index) + " but only see " +
                                     std::to_string(count) + " entries",
                                 value());
            uint64_t result = runDecoderNode(nestedHP, child);
            return isOk(result) ? result : wrapIndex(index, result);
        }
        case DEC_LIST:
        case DEC_ARRAY: {
            if (n0.kind != json::NodeKind::Array) return expecting(dctor == DEC_LIST ? "a LIST" : "an ARRAY", value());
            HPointer elemDecHP = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[0].p;
            StackRootGuard roots(&elemDecHP);
            NodeChildren kids(n0);
            alloc::RootedElems out(kids.size());
            for (size_t i = 0; i < kids.size(); ++i) {
                uint64_t r = decodeScalarNode(elemDecHP, kids.node(i));
                if (r == 0) r = runDecoderNode(elemDecHP, kids.node(i));
                if (!isOk(r)) return wrapIndex(static_cast<int64_t>(i), r);
                Unboxable slot;
                const u8 kind = okSlotCanonical(allocator, r, slot);
                out.push(slot, kind);
            }
            if (dctor == DEC_LIST) return makeOk(alloc::listFromUnboxables(out));
            return makeOk(buildElmArrayFromElements(out, out.size() > 0 ? out.kind(0) : u8{0}));
        }
        case DEC_KEYVALUE: {
            if (n0.kind != json::NodeKind::Object) return expecting("an OBJECT", value());
            HPointer valDecHP = static_cast<Custom*>(Allocator::resolveFast(decoderHP))->values[0].p;
            StackRootGuard roots(&valDecHP);
            NodeChildren kids(n0);
            alloc::RootedSlots pairs(kids.size());
            for (size_t i = 0; i < kids.size(); ++i) {
                uint64_t r = runDecoderNode(valDecHP, kids.node(i));
                if (!isOk(r)) return wrapField(stringOfStr(kids.key(i)), r);
                HPointer rHP = hpFromBits(r);
                StackRootGuard rRoot(&rHP);
                HPointer key = stringOfStr(kids.key(i));
                StackRootGuard keyRoot(&key);
                Unboxable slot;
                const u8 kind = okSlotCanonical(allocator, hpBits(rHP), slot);
                HPointer tup = tuple2(boxed(key), slot, static_cast<u64>(kind) << 2);
                pairs.push(tup);
            }
            return makeOk(listFromPointers(pairs));
        }
        case DEC_MAP1:
        case DEC_MAP2:
        case DEC_MAP3:
        case DEC_MAP4:
        case DEC_MAP5:
        case DEC_MAP6:
        case DEC_MAP7:
        case DEC_MAP8: {
            const Custom* d = static_cast<Custom*>(Allocator::resolveFast(decoderHP));
            const int n = d->ctor - DEC_MAP1 + 1;
            HPointer held[9];
            for (int i = 0; i <= n; i++) held[i] = d->values[i].p;
            StackRootRangeGuard heldRoots(held, static_cast<size_t>(n + 1), ~uint64_t{0});
            alloc::RootedElems vals(static_cast<size_t>(n));
            for (int i = 0; i < n; i++) {
                uint64_t r = runDecoderNode(held[i + 1], in.get());
                if (!isOk(r)) return r;
                Unboxable v;
                u8 k = okSlotCanonical(allocator, r, v);
                vals.push(v, k);
            }
            Unboxable out;
            const u8 outKind = applyDecoderCallback(held[0], vals, /*boxedResult=*/false, out);
            return makeOkKinded(out, outKind);
        }
        default: {
            // The other decoders take their input whole, so they get the node's Value.
            HPointer v = value();
            return runDecoder(decoderHP, hpBits(v));
        }
    }
}

/// Returns the `Result` of the decoder `decoderHP` on the Value whose word is `jvalEncIn`. A GC point: it allocates,
/// and it may call Elm functions.
///
/// The errors have the form that elm/json gives them. For a list, an array or key-value pairs, the error is that of the
/// first element or member that fails, inside an `Index` or `Field`. The decoders of a `mapN` run in the order of the
/// arguments, and the first error is returned as it is. `oneOf` gives the first success, or a `OneOf` with the errors
/// of all its decoders in order.
///
/// Within the function, `decoderHP` and `jvalHP` are rooted throughout. The raw pointers `decoder` and `jval` are good
/// only until the first GC point. `jvalEncIn` is a copy that is not rooted, so it must not be used after one either.
static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn) {
    auto& allocator = Allocator::instance();

    HPointer jvalHP = Export::decode(jvalEncIn);
    StackRootGuard topRoots(&decoderHP, &jvalHP);

    // Gives null for a constant, which is a decoder without fields.
    auto resolveDecoder = [&]() -> Custom* {
        if (decoderHP.ptr_ind != 0) return nullptr;
        return static_cast<Custom*>(Allocator::resolveFast(decoderHP));
    };
    // To be used only when the Value is an array or object.
    auto resolveJval = [&]() -> const Custom* {
        return static_cast<const Custom*>(Allocator::resolveFast(jvalHP));
    };

    Custom* decoder = resolveDecoder();
    // A constant that is not null-cons, which no decoder is, is taken for index 0.
    const u16 dctor = decoder ? decoder->ctor
                              : static_cast<u16>(isNullConsBits(hpBits(decoderHP))
                                                     ? nullConsTagBits(hpBits(decoderHP))
                                                     : 0);
    const Custom* jval = nullptr;
    json::Kind jkind = json::classify(hpBits(jvalHP), &jval);

    // These five decoders read a view's children as nodes. The others, a Json.Auto decoder included, get the view
    // itself.
    if (jkind == json::Kind::View && (dctor == DEC_LIST || dctor == DEC_ARRAY || dctor == DEC_FIELD ||
                                      dctor == DEC_INDEX || dctor == DEC_KEYVALUE)) {
        return runDecoderNode(decoderHP, json::nodeOfWord(hpBits(jvalHP)));
    }

    switch (dctor) {
        case DEC_STRING: {
            if (jkind != json::Kind::String) {
                return expecting("a STRING", jvalHP);
            }
            return makeOk(jvalHP);
        }

        case DEC_BOOL: {
            if (jkind != json::Kind::Bool) {
                return expecting("a BOOL", jvalHP);
            }
            return makeOk(jvalHP);
        }

        case DEC_INT: {
            // elm/json accepts any number that JavaScript's `Number.isInteger` does, so 1.0 and 1e3 decode, and -0.0
            // decodes to 0. A number outside the 64-bit range is refused, unlike in JavaScript, because an Int here
            // cannot hold it.
            i64 n;
            if (jkind == json::Kind::Int) {
                n = json::intOf(hpBits(jvalHP));
            } else if (jkind == json::Kind::Float) {
                const f64 d = json::floatOf(hpBits(jvalHP));
                if (d == 0.0) {
                    n = 0;
                } else if (!json::floatIsInt(d, &n)) {
                    return expecting("an INT", jvalHP);
                }
            } else {
                return expecting("an INT", jvalHP);
            }
            Unboxable u;
            u.i = n;
            return makeOkKinded(u, 1);
        }

        case DEC_FLOAT: {
            f64 d;
            if (jkind == json::Kind::Float) {
                d = json::floatOf(hpBits(jvalHP));
            } else if (jkind == json::Kind::Int) {
                d = static_cast<f64>(json::intOf(hpBits(jvalHP)));
            } else {
                return expecting("a FLOAT", jvalHP);
            }
            Unboxable u;
            u.f = d;
            return makeOkKinded(u, 2);
        }

        case DEC_NULL: {
            if (jkind != json::Kind::Null) {
                return expecting("null", jvalHP);
            }
            return okFromDecoderSlot(allocator, decoder);
        }

        case DEC_VALUE: {
            return makeOk(jvalHP);
        }

        case DEC_LIST: {
            if (jkind != json::Kind::Array) {
                return expecting("a LIST", jvalHP);
            }

            // Every element has the list's element type, so all the decoded values have one slot kind.
            HPointer elemDecHP = decoder->values[0].p;
            u8 elemConsKind = 0;  // 0 = boxed

            const u32 len = json::arrayLength(jval);

            // When lists are built in chunks, the values are pushed on the runtime's scratch stack, which roots them,
            // and `eco_scratch_finish` makes one list of them. It puts the last one pushed first, so decoding runs from
            // the last element to the first, as it does below.
            if (eco_g_list_chunks) {
                StackRootGuard decRoots(&elemDecHP);
                int64_t mark = eco_scratch_mark();
                for (i64 i = static_cast<i64>(len) - 1; i >= 0; i--) {
                    uint64_t elemResult = runDecoder(elemDecHP, json::arrayAt(resolveJval(), static_cast<u32>(i)));
                    if (!isOk(elemResult)) {
                        eco_scratch_abandon(mark);
                        return firstFailingElement(elemDecHP, jvalHP, len);
                    }
                    Unboxable slot;
                    u8 kind = okSlotCanonical(allocator, elemResult, slot);
                    if (i == static_cast<i64>(len) - 1) elemConsKind = kind;
                    if (kind != 0) {
                        eco_scratch_push_scalar(static_cast<uint64_t>(slot.i), kind);
                    } else {
                        eco_scratch_push_boxed(HPtr::fromBits(hpBits(slot.p)));
                    }
                }
                HPtr chunked = eco_scratch_finish(
                    mark, HPtr::fromBits(hpBits(listNil())), elemConsKind);
                return makeOk(chunked.toHPointer());
            }

            // Decoding from the last element lets each head be prepended.
            HPointer result = listNil();
            StackRootGuard listRoots(&result, &elemDecHP);

            for (i64 i = static_cast<i64>(len) - 1; i >= 0; i--) {
                uint64_t elemResult = runDecoder(elemDecHP, json::arrayAt(resolveJval(), static_cast<u32>(i)));
                if (!isOk(elemResult)) {
                    return firstFailingElement(elemDecHP, jvalHP, len);
                }
                Unboxable headSlot;
                elemConsKind = okSlotCanonical(allocator, elemResult, headSlot);
                if (elemConsKind == 0) {
                    StackRootGuard headRoot(&headSlot.p);
                    result = cons(headSlot, result, /*head_kind=*/(u8)0);
                } else {
                    result = cons(headSlot, result, /*head_kind=*/elemConsKind);
                }
            }
            return makeOk(result);
        }

        case DEC_ARRAY: {
            if (jkind != json::Kind::Array) {
                return expecting("an ARRAY", jvalHP);
            }

            HPointer elemDecHP = decoder->values[0].p;

            const u32 len = json::arrayLength(jval);

            StackRootGuard decRoot(&elemDecHP);
            alloc::RootedElems elements(len);

            for (u32 i = 0; i < len; i++) {
                uint64_t elemResult = runDecoder(elemDecHP, json::arrayAt(resolveJval(), i));
                if (!isOk(elemResult)) {
                    return wrapIndex(i, elemResult);
                }
                Unboxable slot;
                u8 kind = okSlotCanonical(allocator, elemResult, slot);
                elements.push(slot, kind);
            }

            const u8 elemKind = len > 0 ? elements.kind(0) : u8{0};
            HPointer resultArr = buildElmArrayFromElements(elements, elemKind);
            return makeOk(resultArr);
        }

        case DEC_FIELD: {
            const uint64_t nameBits = hpBits(decoder->values[0].p);
            if (jkind != json::Kind::Object) {
                return expecting("an OBJECT with a field named `" + elmStringToStd(nameBits) + "`", jvalHP);
            }
            // Finding the member is not a GC point, so the raw pointers stay good until `runDecoder` is called.
            const Custom* keys = json::objectKeys(jval);
            const uint64_t keysBits = hpBits(jval->values[0].p);
            const u32 n = json::arrayLength(keys);
            const uint32_t cached = DecodeCtx::current ? DecodeCtx::current->find(hpBits(decoderHP), keysBits) : UINT32_MAX;
            for (u32 i = cached != UINT32_MAX ? cached : 0; i < n; ++i) {
                if (cached == UINT32_MAX && !json::stringsEqual(json::arrayAt(keys, i), nameBits)) continue;
                if (cached == UINT32_MAX && DecodeCtx::current) DecodeCtx::current->store(hpBits(decoderHP), keysBits, i);
                HPointer fieldNameHP = decoder->values[0].p;
                HPointer nestedDecHP = decoder->values[1].p;
                const uint64_t valBits = json::arrayAt(json::objectValues(jval), i);
                StackRootGuard fieldRoots(&fieldNameHP);
                uint64_t result = runDecoder(nestedDecHP, valBits);
                return isOk(result) ? result : wrapField(fieldNameHP, result);
            }
            return expecting("an OBJECT with a field named `" + elmStringToStd(nameBits) + "`", jvalHP);
        }

        case DEC_INDEX: {
            if (jkind != json::Kind::Array) {
                return expecting("an ARRAY", jvalHP);
            }

            int64_t index = decoder->values[0].i;
            HPointer nestedDecHP = decoder->values[1].p;
            const u32 len = json::arrayLength(jval);

            if (index < 0 || static_cast<u64>(index) >= len) {
                return expecting("a LONGER array. Need index " + std::to_string(index) +
                                     " but only see " + std::to_string(len) + " entries",
                                 jvalHP);
            }

            uint64_t result = runDecoder(nestedDecHP, json::arrayAt(jval, static_cast<u32>(index)));
            return isOk(result) ? result : wrapIndex(index, result);
        }

        case DEC_KEYVALUE: {
            if (jkind != json::Kind::Object) {
                return expecting("an OBJECT", jvalHP);
            }

            // The list is built by prepending, so it starts from the last member.
            HPointer valDecHP = decoder->values[0].p;
            HPointer result = listNil();
            HPointer keyStr = listNil();
            HPointer valHP = listNil();
            StackRootGuard kvRoots(&valDecHP, &result, &keyStr, &valHP);
            const u32 n = json::objectSize(jval);

            for (i64 i = static_cast<i64>(n) - 1; i >= 0; i--) {
                const Custom* obj = resolveJval();
                keyStr = hpFromBits(json::arrayAt(json::objectKeys(obj), static_cast<u32>(i)));
                uint64_t valResult = runDecoder(valDecHP, json::arrayAt(json::objectValues(obj), static_cast<u32>(i)));
                if (!isOk(valResult)) {
                    return firstFailingField(valDecHP, jvalHP);
                }

                Unboxable valSlot;
                u8 valKind = okSlotCanonical(allocator, valResult, valSlot);
                if (valKind == 0) valHP = valSlot.p;
                HPointer resTup = tuple2(boxed(keyStr), valKind == 0 ? boxed(valHP) : valSlot,
                                         static_cast<u64>(valKind) << 2);
                valHP = listNil();
                StackRootGuard tupRoot(&resTup);
                result = cons(boxed(resTup), result, true);
            }
            return makeOk(result);
        }

        case DEC_SUCCEED: {
            return okFromDecoderSlot(allocator, decoder);
        }

        case DEC_FAIL: {
            std::string msg = elmStringToStd(hpBits(decoder->values[0].p));
            return makeFailure(msg, jvalHP);
        }

        case DEC_ANDTHEN: {
            HPointer innerDecHP = decoder->values[1].p;
            HPointer callbackHP = decoder->values[0].p;

            uint64_t innerResult;
            {
                StackRootGuard guard(&callbackHP);
                innerResult = runDecoder(innerDecHP, hpBits(jvalHP));
            }
            if (!isOk(innerResult)) return innerResult;

            HPointer newDecHP;
            {
                StackRootGuard guard(&callbackHP);
                alloc::RootedElems vals(1);
                Unboxable v;
                u8 k = okSlotCanonical(allocator, innerResult, v);
                vals.push(v, k);
                Unboxable out;
                applyDecoderCallback(callbackHP, vals, /*boxedResult=*/true, out);
                newDecHP = out.p;
            }

            return runDecoder(newDecHP, hpBits(jvalHP));
        }

        case DEC_ONEOF: {
            // `RootedSlots` uses one root record for all the errors, however many decoders there are.
            alloc::RootedListCursor decs(decoder->values[0].p);
            Unboxable decHead;
            u8 decKind;
            Elm::alloc::RootedSlots errors;

            while (decs.read(decHead, decKind)) {
                uint64_t result = runDecoder(decHead.p, hpBits(jvalHP));
                if (isOk(result)) {
                    return result;
                }
                errors.push(getErrValue(result));
                decs.advance();
            }

            HPointer errorList = listFromPointers(errors);
            StackRootGuard listRoot(&errorList);
            return makeErrResult(custom(ERR_ONE_OF, { boxed(errorList) }, 0));
        }

        case DEC_MAP1:
        case DEC_MAP2:
        case DEC_MAP3:
        case DEC_MAP4:
        case DEC_MAP5:
        case DEC_MAP6:
        case DEC_MAP7:
        case DEC_MAP8: {
            const int n = decoder->ctor - DEC_MAP1 + 1;

            // The callback, then the decoders.
            HPointer held[9];
            for (int i = 0; i <= n; i++) held[i] = decoder->values[i].p;
            StackRootRangeGuard heldRoots(held, static_cast<size_t>(n + 1), ~uint64_t{0});
            alloc::RootedElems vals(static_cast<size_t>(n));
            for (int i = 0; i < n; i++) {
                uint64_t r = runDecoder(held[i + 1], hpBits(jvalHP));
                if (!isOk(r)) return r;
                Unboxable v;
                u8 k = okSlotCanonical(allocator, r, v);
                vals.push(v, k);
            }
            Unboxable out;
            const u8 outKind = applyDecoderCallback(held[0], vals, /*boxedResult=*/false, out);
            return makeOkKinded(out, outKind);
        }

        case json::kDecAuto:
            return decodeAuto(static_cast<uint32_t>(decoder->values[0].i), jvalHP);

        default:
            return makeFailure("Unknown decoder type", jvalHP);
    }
}

extern "C" {

//===----------------------------------------------------------------------===//
// Primitive Decoders
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_Json_decodeString() {
    return HPtr::fromBits(makeDecoder0(DEC_STRING));
}

HPtr Elm_Kernel_Json_decodeBool() {
    return HPtr::fromBits(makeDecoder0(DEC_BOOL));
}

HPtr Elm_Kernel_Json_decodeInt() {
    return HPtr::fromBits(makeDecoder0(DEC_INT));
}

HPtr Elm_Kernel_Json_decodeFloat() {
    return HPtr::fromBits(makeDecoder0(DEC_FLOAT));
}

HPtr Elm_Kernel_Json_decodeNull(HPtr fallback) {
    return HPtr::fromBits(makeDecoder1(DEC_NULL, fallback.toBits()));
}

HPtr Elm_Kernel_Json_decodeNull_Int(int64_t fallback) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_NULL, alloc::unboxedInt(fallback), 1));
}

HPtr Elm_Kernel_Json_decodeNull_Float(double fallback) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_NULL, alloc::unboxedFloat(fallback), 2));
}

HPtr Elm_Kernel_Json_decodeNull_Char(uint64_t fallback_raw) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_NULL, alloc::unboxedChar(static_cast<u32>(fallback_raw & 0xFFFFFFFFu)), 3));
}

HPtr Elm_Kernel_Json_decodeList(HPtr decoder) {
    return HPtr::fromBits(makeDecoder1(DEC_LIST, decoder.toBits()));
}

HPtr Elm_Kernel_Json_decodeArray(HPtr decoder) {
    return HPtr::fromBits(makeDecoder1(DEC_ARRAY, decoder.toBits()));
}

HPtr Elm_Kernel_Json_decodeField(HPtr fieldName, HPtr decoder) {
    return HPtr::fromBits(makeDecoder2(DEC_FIELD, fieldName.toBits(), decoder.toBits()));
}

HPtr Elm_Kernel_Json_decodeIndex(int64_t index, HPtr decoder) {
    return HPtr::fromBits(makeDecoder2ip(DEC_INDEX, index, decoder.toBits()));
}

HPtr Elm_Kernel_Json_decodeKeyValuePairs(HPtr decoder) {
    return HPtr::fromBits(makeDecoder1(DEC_KEYVALUE, decoder.toBits()));
}

HPtr Elm_Kernel_Json_decodeValue() {
    return HPtr::fromBits(makeDecoder0(DEC_VALUE));
}

//===----------------------------------------------------------------------===//
// Decoder Combinators
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_Json_succeed(HPtr value) {
    return HPtr::fromBits(makeDecoder1(DEC_SUCCEED, value.toBits()));
}

HPtr Elm_Kernel_Json_succeed_Int(int64_t value) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_SUCCEED, alloc::unboxedInt(value), 1));
}

HPtr Elm_Kernel_Json_succeed_Float(double value) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_SUCCEED, alloc::unboxedFloat(value), 2));
}

HPtr Elm_Kernel_Json_succeed_Char(uint64_t value_raw) {
    return HPtr::fromBits(makeDecoder1Kinded(DEC_SUCCEED, alloc::unboxedChar(static_cast<u32>(value_raw & 0xFFFFFFFFu)), 3));
}

HPtr Elm_Kernel_Json_fail(HPtr message) {
    return HPtr::fromBits(makeDecoder1(DEC_FAIL, message.toBits()));
}

HPtr Elm_Kernel_Json_andThen(HPtr closure, HPtr decoder) {
    return HPtr::fromBits(makeDecoder2(DEC_ANDTHEN, closure.toBits(), decoder.toBits()));
}

HPtr Elm_Kernel_Json_oneOf(HPtr decoders) {
    return HPtr::fromBits(makeDecoder1(DEC_ONEOF, decoders.toBits()));
}

//===----------------------------------------------------------------------===//
// Map Functions
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_Json_map1(HPtr closure, HPtr d1) {
    return HPtr::fromBits(makeDecoder2(DEC_MAP1, closure.toBits(), d1.toBits()));
}

/// Returns a decoder with index `ctor`, whose `nFields` fields are the words `args`: the callback, then the decoders. A
/// GC point. `args` must have exactly `nFields` entries.
static uint64_t buildMapDecoder(u16 ctor, u32 nFields, std::initializer_list<uint64_t> args) {
    std::vector<uint64_t> roots;
    roots.reserve(args.size());
    for (uint64_t a : args) {
        HPointer hp = Export::decode(a);
        uint64_t b;
        std::memcpy(&b, &hp, sizeof(b));
        roots.push_back(b);
    }

    size_t size = sizeof(Custom) + nFields * sizeof(Unboxable);
    size = (size + 7) & ~7;
    uint64_t mask = (roots.size() >= 64) ? ~uint64_t{0}
                                         : ((uint64_t{1} << roots.size()) - 1);
    Custom* dec = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots.data(),
                             static_cast<uint32_t>(roots.size()), mask));
    dec->header.size = nFields;
    dec->ctor = ctor;
    dec->unboxed = 0;
    for (size_t i = 0; i < roots.size(); ++i) {
        std::memcpy(&dec->values[i].p, &roots[i], sizeof(HPointer));
    }
    return Export::encode(Allocator::instance().wrap(dec));
}

HPtr Elm_Kernel_Json_map2(HPtr closure, HPtr d1, HPtr d2) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP2, 3,
        { closure.toBits(), d1.toBits(), d2.toBits() }));
}

HPtr Elm_Kernel_Json_map3(HPtr closure, HPtr d1, HPtr d2, HPtr d3) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP3, 4,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits() }));
}

HPtr Elm_Kernel_Json_map4(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP4, 5,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits(), d4.toBits() }));
}

HPtr Elm_Kernel_Json_map5(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP5, 6,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits(), d4.toBits(), d5.toBits() }));
}

HPtr Elm_Kernel_Json_map6(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP6, 7,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits(), d4.toBits(), d5.toBits(), d6.toBits() }));
}

HPtr Elm_Kernel_Json_map7(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6, HPtr d7) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP7, 8,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits(), d4.toBits(), d5.toBits(), d6.toBits(), d7.toBits() }));
}

HPtr Elm_Kernel_Json_map8(HPtr closure, HPtr d1, HPtr d2, HPtr d3, HPtr d4, HPtr d5, HPtr d6, HPtr d7, HPtr d8) {
    return HPtr::fromBits(buildMapDecoder(DEC_MAP8, 9,
        { closure.toBits(), d1.toBits(), d2.toBits(), d3.toBits(), d4.toBits(), d5.toBits(), d6.toBits(), d7.toBits(), d8.toBits() }));
}

/// Returns `result`, the word of a `Result` that is about to be given to compiled code. Not a GC point.
///
/// In an `ECO_HEAP_VALIDATE` build it aborts if `result` is an `Ok` with a boxed Int, Float or Char. Compiled code goes
/// by the type alone, so it would read the word of the box as the number. Other builds check nothing.
static uint64_t rewrapEscapingResult(uint64_t result) {
#if ECO_HEAP_VALIDATE
    void* ptr = Export::toPtr(result);
    if (ptr) {
        Custom* c = static_cast<Custom*>(ptr);
        if (c->ctor == 0 && c->header.size == 1 && (c->unboxed & 0x3) == 0 && !isConstant(c->values[0].p)) {
            u32 tag = static_cast<Header*>(Allocator::resolveFast(c->values[0].p))->tag;
            if (tag == Tag_Int || tag == Tag_Float || tag == Tag_Char) {
                std::fprintf(stderr, "[heap-validate] G3 (HEAP_046): a decoder result leaves with a boxed "
                             "primitive (tag %u) in its Ok slot\n", tag);
                std::fflush(stderr);
                std::abort();
            }
        }
    }
#endif
    return result;
}

/// Parses the text of the String whose word is `strBits` into `doc`, replacing what it held, and returns whether it is
/// valid JSON. If not, `doc` is empty and `error` is the parser's message. Not a GC point.
static bool tapeOfElmString(uint64_t strBits, JsonTape::Document& doc, std::string& error) {
    ParseInput& input = scratch().tapeInput;
    input.load(strBits);
    doc.nodes.clear();
    JsonTape::Document::Builder b{doc};
    const bool ok = input.wide ? JsonLex::parseUnits(input.units.data(), input.units.size(), b, error)
                               : JsonLex::parseBytes(input.bytes.data(), input.bytes.size(), JsonLex::Utf8::No, b,
                                                     error);
    input.release();
    if (!ok) doc.nodes.clear();
    return ok;
}

// Only a null-cons constant or a heap object is run as a decoder. Any other constant gives `Err` with the message
// "Invalid decoder".
HPtr Elm_Kernel_Json_run(HPtr decoder, HPtr value) {
    // A constant or a Json.Auto decoder looks up no field, so it needs no cache.
    std::optional<DecodeCtx> ctx;
    if (!isConstantBits(decoder.toBits()) &&
        static_cast<const Custom*>(Export::toPtr(decoder.toBits()))->ctor != json::kDecAuto)
        ctx.emplace();
    HPointer decoderHP = Export::decode(decoder.toBits());
    if (!isNullConsBits(decoder.toBits()) &&
        (decoderHP.ptr_ind != 0 ||
         !Allocator::resolveFast(decoderHP))) {
        return HPtr::fromBits(makeFailure("Invalid decoder", Export::decode(value.toBits())));
    }
    return HPtr::fromBits(rewrapEscapingResult(runDecoder(decoderHP, value.toBits())));
}

HPtr Elm_Kernel_Json_runOnString(HPtr decoder, HPtr jsonString) {
    DecodeCtx ctx;
    HPointer decoderHP = Export::decode(decoder.toBits());
    HPointer strHP = Export::decode(jsonString.toBits());
    // A Json.Auto decoder can read the text straight into a tape, without a Value being made of it. `id` is a type id
    // only if `dc` is such a decoder.
    if (decoderHP.ptr_ind == 0 && !isConstantBits(hpBits(decoderHP))) {
        const Custom* dc = static_cast<const Custom*>(Allocator::resolveFast(decoderHP));
        const uint32_t id = static_cast<uint32_t>(dc->values[0].i);
        if (dc->ctor == json::kDecAuto && tg::builtinOf(id) != EcoBuiltin::JsonValue && unencodablePart(id).empty()) {
            JsonTape::Document doc;
            std::string tapeError;
            if (tapeOfElmString(hpBits(strHP), doc, tapeError))
                return HPtr::fromBits(rewrapEscapingResult(decodeAutoTape(id, doc)));
            return HPtr::fromBits(makeFailure("This is not valid JSON! " + tapeError, strHP));
        }
    }
    HPointer value = makeJsonNull();
    std::string parseError;
    bool ok;
    {
        StackRootGuard guard(&decoderHP, &strHP);
        std::vector<uint64_t> seeds;
        collectFieldNames(decoderHP, seeds);
        ok = parseElmString(hpBits(strHP), value, parseError, seeds);
        if (!ok) return HPtr::fromBits(makeFailure("This is not valid JSON! " + parseError, strHP));
    }
    return HPtr::fromBits(rewrapEscapingResult(runDecoder(decoderHP, hpBits(value))));
}

// A C++ exception must not unwind through compiled code, so one that the writer throws, such as `std::bad_alloc`, ends
// the process with a message.
HPtr Elm_Kernel_Json_encode(int64_t indent, HPtr value) {
    std::string& out = scratch().encodeOut;
    out.clear();
    try {
        JsonWrite::write(value.toBits(), static_cast<int>(std::clamp<int64_t>(indent, 0, 10)), out);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Elm runtime error: Json.Encode.encode failed: %s\n", e.what());
        std::abort();
    }
    HPointer result = allocElmString(out);
    if (out.capacity() > (size_t{64} << 20)) std::string().swap(out);
    return HPtr::fromBits(Export::encode(result));
}

// The encoders `list`, `array`, `set`, `object` and `dict` all end with a call of this function, so it is where a chain
// of builder cells is finished.
HPtr Elm_Kernel_Json_wrap(HPtr value) {
    uint64_t valueEnc = value.toBits();
    if (isConstantBits(valueEnc)) return value;
    void* ptr = Export::toPtr(valueEnc);
    if (!ptr) return value;
    Header* header = static_cast<Header*>(ptr);
    switch (header->tag) {
        case Tag_Int:
            return HPtr::fromBits(hpBits(makeJsonInt(static_cast<ElmInt*>(ptr)->value)));
        case Tag_Float:
            return HPtr::fromBits(hpBits(jsonFloat(static_cast<ElmFloat*>(ptr)->value)));
        case Tag_Char:
            return HPtr::fromBits(hpBits(StringOps::fromChar(static_cast<ElmChar*>(ptr)->value)));
        case Tag_Custom: {
            const u16 ctor = static_cast<Custom*>(ptr)->ctor;
            if (ctor == json::kEncArrayCell || ctor == json::kEncArrayEnd)
                return HPtr::fromBits(hpBits(finishArrayBuilder(Export::decode(valueEnc))));
            if (ctor == json::kEncObjectCell || ctor == json::kEncObjectEnd)
                return HPtr::fromBits(hpBits(finishObjectBuilder(Export::decode(valueEnc))));
            return value;
        }
        default:
            return value;
    }
}

HPtr Elm_Kernel_Json_wrap_Int(int64_t value) {
    return HPtr::fromBits(hpBits(makeJsonInt(value)));
}

HPtr Elm_Kernel_Json_wrap_Float(double value) {
    return HPtr::fromBits(hpBits(jsonFloat(value)));
}

HPtr Elm_Kernel_Json_wrap_Char(uint64_t value_raw) {
    return HPtr::fromBits(hpBits(StringOps::fromChar(static_cast<uint32_t>(value_raw & 0xFFFFFFFFu))));
}

HPtr Elm_Kernel_Json_encodeNull() {
    return HPtr::fromBits(json::nullWord());
}

// The end of a chain of array cells. The unit is there only because a Custom without fields must not be allocated.
HPtr Elm_Kernel_Json_emptyArray() {
    return HPtr::fromBits(hpBits(custom1(json::kEncArrayEnd, boxed(unit()), 0)));
}

HPtr Elm_Kernel_Json_emptyObject() {
    return HPtr::fromBits(hpBits(custom1(json::kEncObjectEnd, boxed(unit()), 0)));
}

// The new cell goes in front of `array`, so the chain is newest first. `Json.wrap` reverses it.
HPtr Elm_Kernel_Json_addEntry(HPtr func, HPtr entry, HPtr array) {
    HPointer arrayHP = Export::decode(array.toBits());
    HPointer encodedHP;
    {
        StackRootGuard guard(&arrayHP);
        uint64_t args[] = { entry.toBits() };
        encodedHP = Export::decode(eco_apply_closure(func, args, 1).toBits());
    }
    return HPtr::fromBits(hpBits(customBoxed(json::kEncArrayCell, {encodedHP, arrayHP})));
}

/// Does what `Json.addEntry` does, for an entry of slot kind `kind` whose raw bits are `bits`. `func` is given the
/// entry in that kind, so no box is made for it, unless the closure's own parameter is boxed. A GC point.
static HPtr addEntryRaw(HPtr func, uint64_t bits, u8 kind, HPtr array) {
    HPointer arrayHP = Export::decode(array.toBits());
    HPointer encodedHP;
    {
        StackRootGuard guard(&arrayHP);
        EvalParamLayoutN<1> lb{};
        lb.num_params = 1;
        lb.kinds[0] = kind;
        int64_t args[1] = { static_cast<int64_t>(bits) };
        uint64_t slot = 0;
        eco_apply_closure_eval(func, args, 1, asLayout(&lb), &slot, 0);
        encodedHP = Export::decode(slot);
    }
    return HPtr::fromBits(hpBits(customBoxed(json::kEncArrayCell, {encodedHP, arrayHP})));
}

HPtr Elm_Kernel_Json_addEntry_Int(HPtr func, int64_t entry, HPtr array) {
    return addEntryRaw(func, static_cast<uint64_t>(entry), 1, array);
}

HPtr Elm_Kernel_Json_addEntry_Float(HPtr func, double entry, HPtr array) {
    uint64_t bits;
    std::memcpy(&bits, &entry, sizeof bits);
    return addEntryRaw(func, bits, 2, array);
}

HPtr Elm_Kernel_Json_addEntry_Char(HPtr func, uint64_t entry_raw, HPtr array) {
    return addEntryRaw(func, entry_raw & 0xFFFFFFFFull, 3, array);
}

// The new cell goes in front of `object`, so the chain is newest first. `Json.wrap` reverses it.
HPtr Elm_Kernel_Json_addField(HPtr key, HPtr value, HPtr object) {
    return HPtr::fromBits(hpBits(customBoxed(json::kEncObjectCell, {Export::decode(key.toBits()),
                                                                    Export::decode(value.toBits()),
                                                                    Export::decode(object.toBits())})));
}

} // extern "C"
