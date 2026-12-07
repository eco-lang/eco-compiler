//===- JsonExports.cpp - C-linkage exports for Json module -----------------===//
//
// The native implementation of elm/json: the kernel functions behind Json.Decode and Json.Encode.
// plans/json-value-native-representation.md describes the design; HEAP_093 the Value forms.
//
// A `Json.Value` has one representation, whoever built it (allocator/JsonValue.hpp): null is a null-cons
// word, booleans the Bool constants, a string the Elm String itself, a number a one-field `json::kInt` or
// `json::kFloat` Custom, an array an ElmArray of values in a `json::kArray` Custom (chunked above the
// large-object threshold), an object a `json::kObject` Custom over a keys array and a values array with
// its members in JavaScript's order (array-index keys first, ascending, then insertion order; a repeated key
// keeps its first position and takes its last value). The parser (JsonLex.hpp, with the heap sink here)
// builds those forms directly; Json.Encode's builders make short-lived cells that `Json.wrap` finishes into
// them; the writer (JsonWrite.cpp) prints them as `JSON.stringify` does.
//
// A `Decoder` is a heap value too: a `DEC_*` Custom (ctors 0-22) whose fields are its arguments, or,
// for a decoder with no arguments, a null-cons constant. `runDecoder` interprets one against a Value and
// returns an Elm `Result`.
//
// Most of the decoder is rooting. Any allocation and any call to an Elm closure may move heap objects
// (the rule `elm-kernel-cpp/ExportHelpers` states), and decoding allocates at almost every step, so
// each function roots the handles it still needs after an allocation and re-derives raw pointers
// from them afterwards.
//
// The *escape points* are `Json.run` and `Json.runOnString`, where a `Result` leaves this file for
// compiled Elm code; `rewrapEscapingResult` checks there that a primitive `Ok` payload is unboxed.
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

// Applies an Elm closure to `num_args` encoded words. A GC point.
extern "C" HPtr eco_apply_closure(HPtr closure, uint64_t* args, uint32_t num_args);

// The ctors of a `Decoder`, one per kernel constructor function below. A decoder with no arguments
// (`DEC_STRING`, `DEC_BOOL`, `DEC_INT`, `DEC_FLOAT`, `DEC_VALUE`) is the null-cons constant for its
// ctor; every other is a heap Custom whose fields are its arguments in the order the export takes
// them.
static constexpr u16 DEC_STRING = 0;
static constexpr u16 DEC_BOOL = 1;
static constexpr u16 DEC_INT = 2;
static constexpr u16 DEC_FLOAT = 3;
static constexpr u16 DEC_NULL = 4;
static constexpr u16 DEC_LIST = 5;
static constexpr u16 DEC_ARRAY = 6;
static constexpr u16 DEC_FIELD = 7;
static constexpr u16 DEC_INDEX = 8;
static constexpr u16 DEC_KEYVALUE = 9;
static constexpr u16 DEC_VALUE = 10;
static constexpr u16 DEC_SUCCEED = 11;
static constexpr u16 DEC_FAIL = 12;
static constexpr u16 DEC_ANDTHEN = 13;
static constexpr u16 DEC_ONEOF = 14;
static constexpr u16 DEC_MAP1 = 15;
static constexpr u16 DEC_MAP2 = 16;
static constexpr u16 DEC_MAP3 = 17;
static constexpr u16 DEC_MAP4 = 18;
static constexpr u16 DEC_MAP5 = 19;
static constexpr u16 DEC_MAP6 = 20;
static constexpr u16 DEC_MAP7 = 21;
static constexpr u16 DEC_MAP8 = 22;

//===----------------------------------------------------------------------===//
// Helper Functions
//===----------------------------------------------------------------------===//

// Allocates an Elm String holding the UTF-8 text `str`. A GC point.
static HPointer allocElmString(const std::string& str) {
    return allocStringFromUTF8(str);
}

// Returns the text of the Elm String word `strEnc`, of any string form, as UTF-8. Does not allocate on the
// GC heap.
static std::string elmStringToStd(uint64_t strEnc) {
    void* p = json::stringObj(strEnc);
    return p ? StringOps::toStdString(p) : std::string();
}

// Allocates `Ok value`, with `value` in a boxed slot. `value` is rooted across the allocation, so a
// caller may pass a handle it has not rooted itself.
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


// The constructor tags of elm/json's `Json.Decode.Error`, in declaration order:
//
//     type Error
//         = Field String Error      -- tag 0
//         | Index Int Error         -- tag 1, the Int stored unboxed
//         | OneOf (List Error)      -- tag 2
//         | Failure String Value    -- tag 3
//
// The fields keep their declared order. The errors below are built as elm/json's JavaScript kernel
// builds them (`_Json_runHelp`), so `errorToString` gives the same text.
static constexpr u16 ERR_FIELD = 0;
static constexpr u16 ERR_INDEX = 1;
static constexpr u16 ERR_ONE_OF = 2;
static constexpr u16 ERR_FAILURE = 3;

// Allocates `Err error`, rooting `error` across the allocation.
static uint64_t makeErrResult(HPointer error) {
    return Export::encode(err(boxed(error), true));
}

// Returns the `Error` inside the `Err` result `result`. Does not allocate; the handle is unrooted.
static HPointer getErrValue(uint64_t result) {
    return static_cast<Custom*>(Export::toPtr(result))->values[0].p;
}

// Allocates `Err (Failure message value)`, where `value` is the decoder-family value, a heap
// Custom or the null constant, that the decoder failed on.
static uint64_t makeFailure(const std::string& message, HPointer value) {
    StackRootGuard valueRoot(&value);
    HPointer msgStr = allocElmString(message);
    StackRootGuard msgRoot(&msgStr);
    HPointer failure = custom(ERR_FAILURE, { boxed(msgStr), boxed(value) }, 0);
    return makeErrResult(failure);
}

// Allocates `Err (Failure ("Expecting " ++ type) value)`, as elm/json's `_Json_expecting` does.
static uint64_t expecting(const std::string& type, HPointer value) {
    return makeFailure("Expecting " + type, value);
}

// Allocates `Err (Field key inner)`, where `innerResult` is `Err inner`.
static uint64_t wrapField(HPointer key, uint64_t innerResult) {
    HPointer inner = getErrValue(innerResult);
    StackRootGuard roots(&key, &inner);
    return makeErrResult(custom(ERR_FIELD, { boxed(key), boxed(inner) }, 0));
}

// Allocates `Err (Index index inner)`, where `innerResult` is `Err inner`.
static uint64_t wrapIndex(int64_t index, uint64_t innerResult) {
    HPointer inner = getErrValue(innerResult);
    StackRootGuard roots(&inner);
    return makeErrResult(custom(ERR_INDEX, { unboxedInt(index), boxed(inner) }, /*slot 0 Int*/ 0x1));
}


// Returns whether the `Result` word `result` is an `Ok`.
static bool isOk(uint64_t result) {
    void* ptr = Export::toPtr(result);
    if (!ptr) return false;
    Custom* c = static_cast<Custom*>(ptr);
    return c->ctor == 0;
}

// Allocates `Ok v`, `v` in a slot of kind `kind`: 0 boxed, 1 to 3 a raw Int, Float or Char. This is the
// layout compiled code reads for `Result Error Int` and the like (HEAP_046), so a result can leave the
// decoder as it is (G3, plans/eco-span-02-canonical-kinds.md). A boxed `v` is rooted across the allocation.
static uint64_t makeOkKinded(Unboxable v, u8 kind) {
    return Export::encode(alloc::custom1(0, v, static_cast<u8>(kind & 0x3)));
}

// Writes the payload of `result`, which must be an `Ok` as built by `makeOk` or `makeOkKinded`, to `v`,
// and returns its slot kind. A boxed payload is an unrooted handle.
static u8 getOkSlot(uint64_t result, Unboxable& v) {
    Custom* c = static_cast<Custom*>(Export::toPtr(result));
    v = c->values[0];
    return static_cast<u8>(c->unboxed & 0x3);
}

// Roots every element of `v` with one range record on the range stack of `rs`, whatever its length,
// since an all-ones mask makes every slot of a range a root (`stackRangeSlotIsRoot`).
//
// The record points into `v`'s buffer, so `v` must not be resized or destroyed until the caller has
// restored the range stack to a point saved before this call. An empty `v` pushes nothing.
static void rootBuffer(RootSet& rs, std::vector<HPointer>& v) {
    if (!v.empty()) rs.pushStackRootRange(v.data(), v.size(), ~0ULL);
}

// Allocates a JsArray holding elems[start, start+count), with slot kind `kind` (0 boxed, 1 Int, 2
// Float). For kind 1 or 2 each element must be a boxed Int or Float, whose number is stored
// unboxed; for kind 0 the handles are stored as they are.
//
// `elems` must be rooted by the caller; it is read only after the one allocation. Every caller
// passes `count` of at most 32.
// Allocates a JsArray of the `count` values of `elems` from `start`, all of slot kind `kind` (G1: an Int,
// Float or Char raw). The boxed values are read after the allocation, from `elems`, which roots them. A GC
// point.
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

// Allocates an elm/core Array `Node` with ctor `ctor` around the JsArray `child`, which is rooted
// across the allocation. Ctor 0 is `SubTree` and 1 is `Leaf`, their order in elm/core's Array.elm.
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

// Allocates an elm/core `Array` holding `elements` in order, with slot kind `elemKind` for its
// leaves (as `jsArrayFromSlice` takes it).
//
// The result has the shape elm/core's `Array.fromList` gives the same elements, because elm/core's
// Array functions read that shape: `Array_elm_builtin length startShift tree tail`. The tail holds the
// last `len % 32` elements, and is empty when `len` is a multiple of 32. Every full run of 32
// elements before it is a `Leaf`. While more than 32 nodes remain at a level they are grouped, 32 at
// a time, into `SubTree` nodes, and the top level is a JsArray of at most 32 nodes. `startShift` is
// `max 5 (5 * floor (log32 (treeLen - 1)))`, where treeLen is the number of elements in leaves.
// Every JsArray built here holds at most 32 elements.
//
// `elements` must be rooted by the caller (with `rootBuffer`) and is not resized.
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

    // Each level's vector is rooted by a range record that points into its buffer, so it must stay in
    // place until the function returns. Growing a std::deque at its end never moves the vectors
    // already in it, as growing a std::vector of vectors could.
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

// Returns JSON null, the null-cons word of `json::kNull`. Does not allocate.
static HPointer makeJsonNull() {
    return hpFromBits(json::nullWord());
}

// The number `val` as an Int Value. A GC point.
static HPointer makeJsonInt(i64 val) {
    return json::makeInt(val);
}

// The number `val` as a Float Value, or null for NaN, which JSON cannot hold (every Float-to-Value path goes
// through `json::makeFloat`). A GC point.
static HPointer jsonFloat(f64 val) {
    return json::makeFloat(val);
}

using json::buildArrayForm;
using json::buildObjectForm;

// Allocates a Custom of ctor `ctor` with the `N` boxed fields `f`, rooted across the allocation: what
// `alloc::custom` gives, without its vectors. A GC point.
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

// Builds Values from the lexer's events (JsonLex.hpp). Every value made so far sits on `vals`, one rooted
// buffer; a container is allocated once, at its closing bracket, from the top of it. Object keys are
// interned for the parse: each distinct key text is one String, and repeats are found by intern id.
class HeapSink {
public:
    RootedSlots vals;

    HeapSink() : vals(64), keyStrs(16) {}

    bool onNull() { vals.push(makeJsonNull()); return true; }
    bool onBool(bool b) { vals.push(b ? elmTrue() : elmFalse()); return true; }
    bool onInt(int64_t v) { vals.push(makeJsonInt(v)); return true; }
    bool onFloat(double v) { vals.push(jsonFloat(v)); return true; }
    bool onString(const JsonLex::Str& s) { vals.push(makeString(s)); return true; }
    bool onKey(const JsonLex::Str& s) { memberKeys.push_back(intern(s)); return true; }
    bool beginArray() { open.push_back(Open{vals.size(), memberKeys.size()}); return true; }
    bool beginObject() { open.push_back(Open{vals.size(), memberKeys.size()}); return true; }

    bool endArray() {
        const Open o = open.back();
        open.pop_back();
        const size_t n = vals.size() - o.vals;
        HPointer arr = buildArrayForm(vals, o.vals, n);
        vals.truncate(o.vals);
        vals.push(arr);
        return true;
    }

    bool endObject() {
        const Open o = open.back();
        open.pop_back();
        const size_t n = vals.size() - o.vals;
        const uint32_t* ids = memberKeys.data() + o.keys;
        indexBuf.resize(n);
        for (size_t i = 0; i < n; ++i) indexBuf[i] = keyIndex[ids[i]];
        size_t m = n;
        idBuf.assign(ids, ids + n);
        // A key seen twice in this object, or an array-index key, needs JavaScript's member order.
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
        // Objects of one parse with the same final keys share one keys array form (step 7.1.1), which nothing
        // writes after it is made; a candidate is accepted on its id sequence, never on a word.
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
    struct Open {
        size_t vals;
        size_t keys;
    };
    std::vector<Open> open;
    std::vector<uint32_t> memberKeys;  // the intern id of each member of the open objects
    RootedSlots keyStrs;               // intern id -> its String
    std::vector<uint64_t> keyIndex;    // intern id -> its array index, or json::kNoIndex
    std::vector<uint64_t> keySeen;     // intern id -> the `stamp` of the last object that held it
    uint64_t stamp = 0;
    // Shapes (step 7.1.1): each recorded keys array form, its intern-id sequence, and the shapes by the
    // sequence's hash. At most `kMaxShapes` are recorded, so a document of all-distinct objects costs no more.
    static constexpr size_t kMaxShapes = 4096;
    RootedSlots shapeKeys_{16};
    std::vector<std::vector<uint32_t>> shapeIds_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> shapeByHash_;

    static uint64_t hashIds(const uint32_t* ids, size_t m) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < m; ++i) h = (h ^ ids[i]) * 1099511628211ull;
        return h ^ m;
    }

    // The shape whose id sequence is `idBuf[0, m)`, or -1.
    int32_t findShape(uint64_t h, size_t m) const {
        auto it = shapeByHash_.find(h);
        if (it == shapeByHash_.end()) return -1;
        for (uint32_t k : it->second) {
            const auto& ids = shapeIds_[k];
            if (ids.size() == m && std::equal(ids.begin(), ids.end(), idBuf.begin())) return static_cast<int32_t>(k);
        }
        return -1;
    }
    // The intern table: open addressing over (hash, id); each id's units are in `arena`.
    struct Entry {
        uint64_t hash;
        uint32_t id;
    };
    std::vector<Entry> table = std::vector<Entry>(64, Entry{0, UINT32_MAX});
    std::vector<uint16_t> arena;
    std::vector<std::pair<uint32_t, uint32_t>> spans;  // id -> (offset, length) in `arena`
    // Scratch for `endObject`.
    std::vector<uint64_t> indexBuf;
    std::vector<uint32_t> idBuf, keyFrom, valueFrom;
    std::vector<HPointer> tmp;

    template <class Unit>
    static uint64_t hashUnits(const Unit* u, size_t n) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<uint16_t>(u[i])) * 1099511628211ull;
        return h ^ n;
    }

    template <class Unit>
    bool sameUnits(uint32_t id, const Unit* u, size_t n) const {
        const auto [off, len] = spans[id];
        if (len != n) return false;
        for (size_t i = 0; i < n; ++i)
            if (arena[off + i] != static_cast<uint16_t>(u[i])) return false;
        return true;
    }

    // Finds the units `u` in the intern table: their id, or UINT32_MAX with `*slot` the free entry for them.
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

    // Records the units `u` as a new key at the free entry `at`, its String still to be pushed on `keyStrs`.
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
    // Interns the String `name` (any form) as the key String of its text, so that a key of the same text is that
    // very object (step 7.1.2: a decoder's field names, so `field` matches by its `a == b` test). A name already
    // interned is skipped. Allocates nothing on the Elm heap: `name` must be current.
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

    uint32_t intern(const JsonLex::Str& s) {
        return s.isBytes ? internUnits(s.bytes, s.len, s) : internUnits(s.units, s.len, s);
    }

    // A String of the lexer's string: a UTF-8 leaf for ASCII bytes, UTF-16 otherwise; "" is Empty.
    static HPointer makeString(const JsonLex::Str& s) {
        if (s.len == 0) return emptyString();
        if (s.isBytes) return StringOps::makeUtf8LeafFromBytes(s.bytes, static_cast<u32>(s.len));
        BlankString b = allocStringBlank(s.len);
        std::memcpy(b.chars, s.units, s.len * sizeof(u16));
        return b.hp;
    }
};

// The input of one parse, copied out of the Elm heap so that the lexer's pointers survive the parse's
// allocations: bytes when every segment of the String is in a UTF-8 (ASCII) form, else UTF-16 units.
struct ParseInput {
    std::vector<u8> bytes;
    std::vector<u16> units;
    bool wide = false;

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

    void release() {
        if (bytes.capacity() > (size_t{64} << 20)) std::vector<u8>().swap(bytes);
        if (units.capacity() > (size_t{32} << 20)) std::vector<u16>().swap(units);
    }
};

}  // namespace

// Appends to `names` the words of the field names the decoder `decoder` reads, through its static tree
// (step 7.1.2): `field` nodes and the decoders under `index`, `list`, `array`, `keyValuePairs`, `oneOf`,
// `map1`-`map8` and `andThen` (its inner decoder; a callback's decoders are not known). `null`'s argument is a
// value, not a decoder, and a Json.Auto node has none. At most 4,096 nodes and 1,024 names. Allocates nothing, so
// the words stay current until the caller next allocates.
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

// Parses the Elm String word `strBits` into a Value, its keys seeded with the String words `seeds` (current:
// read with no allocation since). Returns true with the Value in `out`, or false with the parser's message in
// `error`. A GC point.
static bool parseElmString(uint64_t strBits, HPointer& out, std::string& error,
                           const std::vector<uint64_t>& seeds = {}) {
    static thread_local ParseInput input;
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

// Parses `n` bytes of host UTF-8 into a Value, as `parseElmString` does. A GC point.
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

// Finishes the array builder `b` (a chain of `json::kEncArrayCell`s, newest first, ending in
// `json::kEncArrayEnd`) into an array Value. A GC point.
static HPointer finishArrayBuilder(HPointer b) {
    RootedSlots s;
    // Nothing allocates on the Elm heap while the cells are read.
    for (const Custom* c = static_cast<const Custom*>(Allocator::resolveFast(b)); c->ctor == json::kEncArrayCell;
         c = static_cast<const Custom*>(Allocator::resolveFast(c->values[1].p))) {
        s.push(c->values[0].p);
    }
    const size_t n = s.size();
    for (size_t i = 0; i < n / 2; ++i) std::swap(s[i], s[n - 1 - i]);
    return buildArrayForm(s, 0, n);
}

// Returns whether the String word `bits` is "__proto__". Does not allocate.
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

// Finishes the object builder `b` (a chain of `json::kEncObjectCell`s, newest first, ending in
// `json::kEncObjectEnd`) into an object Value in JavaScript's member order. A `__proto__` field is dropped,
// as elm/json's `object[key] = value` assigns it to the object's prototype in JavaScript (the parser keeps
// one, as JSON.parse does). A GC point.
static HPointer finishObjectBuilder(HPointer b) {
    // Scratch kept per thread (this never re-enters itself: it calls no Elm code).
    static thread_local std::vector<uint64_t> keys, values, index;
    static thread_local std::vector<uint32_t> ids, idFirst, keyFrom, valueFrom;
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
    // Key ids by content (equal keys, equal ids) and array indices; nothing allocates on the Elm heap. A small
    // object compares its keys pairwise; a large one groups them by a content hash first.
    ids.resize(n);
    index.resize(n);
    idFirst.clear();  // id -> a pair holding that key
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
    // `s` holds the words now; the scratch keeps none past the call.
    keys.clear();
    values.clear();
    return buildObjectForm(s, 0, m);
}

//===----------------------------------------------------------------------===//
// Decoder Creation Helpers
//===----------------------------------------------------------------------===//

// Returns the decoder with no arguments for `ctor`, the null-cons constant for that ctor. Does not
// allocate.
static uint64_t makeDecoder0(u16 ctor) {
    return nullConsWordFor(ctor);
}

// Writes to `slot` the form the decoded value `v` takes in a heap field, and returns that slot's kind
// (0 boxed, 1 Int, 2 Float, 3 Char). A boxed Int, Float or Char gives its number and kind; anything
// else gives `v` itself and kind 0. Does not allocate.
//
// Compiled code reads a list head or tuple field of type Int, Float or Char as an unboxed number. A
// decoded value carries its kind (`getOkSlot`); this is the fallback for one that still arrives boxed,
// such as the result of a callback applied past its stage arity, whose kind is read off the value.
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

// Allocates a decoder with ctor `ctor` and the one boxed argument `arg`, rooted across the allocation.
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

// Allocates a decoder with ctor `ctor` and the one argument `arg`, of slot kind `kind` (1 to 3: a raw Int,
// Float or Char; G3). Nothing needs rooting.
static uint64_t makeDecoder1Kinded(u16 ctor, Unboxable arg, u8 kind) {
    return Export::encode(alloc::custom1(ctor, arg, static_cast<u8>(kind & 0x3)));
}

// Allocates a decoder with ctor `ctor` and the two boxed arguments `arg1` and `arg2`, in that order,
// both rooted across the allocation.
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

// Allocates a decoder with ctor `ctor`, the unboxed Int `arg1` in slot 0 and the boxed `arg2` in slot
// 1, which is rooted across the allocation.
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

// Writes the payload of the `Ok` word `result` to `v` and returns its slot kind; a boxed Int, Float or Char
// payload is given its primitive kind (`decodedSlot`), so every decoded value is canonical (G1, G3). A
// boxed `v` is an unrooted handle. Does not allocate.
static u8 okSlotCanonical(Allocator& allocator, uint64_t result, Unboxable& v) {
    u8 kind = getOkSlot(result, v);
    if (kind == 0) kind = decodedSlot(allocator, v.p, v);
    return kind;
}

// Returns `Ok` of the one argument of the decoder `decoder` (`succeed`'s value, `null`'s fallback), with
// the kind its slot was built with (`makeDecoder1Kinded`), or a boxed one's primitive kind. A GC point.
static uint64_t okFromDecoderSlot(Allocator& allocator, Custom* decoder) {
    Unboxable v = decoder->values[0];
    u8 kind = static_cast<u8>(decoder->unboxed & 0x3);
    if (kind == 0) kind = decodedSlot(allocator, v.p, v);
    return makeOkKinded(v, kind);
}

// Applies the decoder callback `callbackHP` to the values in `vals`, each passed in its own kind (an Int,
// Float or Char raw), writes the result to `out` and returns its slot kind (G3). A callback the call
// saturates is asked for its result in the kind its closure returns, which is its Elm type's (G2); any
// other result, and every result when `boxedResult` is set (an `andThen` callback returns a decoder), is
// taken boxed, and a boxed Int, Float or Char is then given its primitive kind. `callbackHP` must be rooted
// by the caller. A GC point.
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
// Json.Auto decoding (eco/system's Json.Auto.decoder, a `json::kDecAuto` node)
//===----------------------------------------------------------------------===//
//
// A decoder at type T (plans/json-value-native-representation.md steps 5-6). A JSON view of T itself gives
// its value back at once. Any other Value (parsed, built, a view of another type) is read through the
// Json.Auto mapping (runtime JsonMapping.hpp) into an off-heap tape, and T is built from the tape with the
// Dynamic builder (runtime DynamicBuilder.hpp) by the mapping's inverse; the tape holds no heap words, so the
// builder's allocations move nothing it reads. Errors are Json.Decode errors with their field and index path.

namespace {

// The UTF-8 text (WTF-8 for a lone surrogate) of a mapping string.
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
    // A surrogate pair was written as two three-byte sequences; join it.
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

// The UTF-16 units of WTF-8 text.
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

// A String of WTF-8 text (a tape's string, which keeps a lone surrogate as its three bytes). A GC point.
HPointer stringOfWtf8(const std::string& text) {
    for (unsigned char c : text)
        if (c >= 0x80) return allocString(unitsOfUtf8(text));
    return allocElmString(text);
}

// Fills the tape builder `b` with the JSON of the node `root`, read through the mapping. Allocates nothing on
// the Elm heap.
void emitTape(const json::Node& root, JsonTape::Document::Builder& b) {
    struct Frame {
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

// The Value of tape node `root`, built with the parser's heap sink. A GC point.
HPointer valueOfTape(const JsonTape::Document& d, uint32_t root) {
    HeapSink sink;
    struct Frame {
        uint32_t next;
        bool obj;
    };
    std::vector<Frame> stack;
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

bool isPrimType(uint32_t type, EcoPrimKind k) {
    if (!tg::valid(type)) return false;
    const EcoTypeInfo& t = tg::info(type);
    return t.kind == EcoTypeKind::Primitive && t.data.primitive.prim_kind == k;
}

// The text of the first part of the type `type` that has no JSON (a function, a kernel type, Dynamic,
// Witness, Type, Bytes), or "" when every part has one (decision O4). Kept per thread.
std::string unencodablePart(uint32_t type) {
    static thread_local std::unordered_map<uint32_t, std::string> cache;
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

// Builds a value of a type from a tape, by the inverse of the Json.Auto mapping.
class AutoDecode {
public:
    explicit AutoDecode(const JsonTape::Document& d) : d_(d) {}

    // Builds the type `type` from tape node `root`. Returns true with the boxed value in `*out`, or false with
    // `expecting`, `failNode` and `path` set.
    bool run(uint32_t root, uint32_t type, HPointer* out) {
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
        if (!b_.finish(out)) return builderFailed(0);
        return true;
    }

    // One level of the path to a failure. `name` points into the tape, the type table or a literal, all of
    // which outlive the decode.
    struct Step {
        bool field;
        std::string_view name;
        int64_t index;
    };
    std::vector<Step> path;
    std::string expecting;
    uint32_t failNode = 0;

private:
    enum class OpKind : uint8_t { Decode, End, Select, Nothing, PutKey, Field, Index, Pop };
    // `text` (a key or field name) points into the tape or the type table, which outlive the decode; `index` is
    // an element index, or for `Select` the field's slot.
    struct Op {
        OpKind kind;
        uint32_t node;
        uint32_t type;
        std::string_view text;
        int64_t index;
    };

    const JsonTape::Document& d_;
    dyn::Builder b_;
    std::vector<Op> ops_;

    bool fail(uint32_t node, std::string what) {
        expecting = std::move(what);
        failNode = node;
        return false;
    }
    bool builderFailed(uint32_t node) { return fail(node, "a value Json.Auto can build: " + b_.error()); }

    void push(OpKind k, uint32_t node = 0, uint32_t type = 0, std::string_view text = {}, int64_t index = 0) {
        ops_.push_back(Op{k, node, type, text, index});
    }
    // Queues the decoding of `node` at `type` as element `i`, to run after the ops queued before it.
    void element(uint32_t node, uint32_t type, int64_t i) {
        push(OpKind::Pop);
        push(OpKind::Decode, node, type);
        push(OpKind::Index, 0, 0, {}, i);
    }
    // Queues the elements of the array node `arr` at `elem`, in order.
    void elements(const JsonTape::Node& arr, uint32_t elem, uint32_t count) {
        std::vector<uint32_t> kids;
        for (uint32_t c = arr.first; c != JsonTape::kNone && kids.size() < count; c = d_.at(c).next) kids.push_back(c);
        for (size_t i = kids.size(); i-- > 0;) element(kids[i], elem, static_cast<int64_t>(i));
    }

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
            // The members in field-name order, one after the other (as Json.Auto.encode writes them), are matched
            // with one compare each (step 7.1.4). The probe is trusted only when it matches every field and the
            // object has no other member, so a repeated key (whose last value counts) cannot be missed.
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
        // Any other custom type: {"tag": name} and its "contents" (decision O1).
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

// Builds the type `typeId` from the tape `doc` (node 0) and returns the `Result`. A GC point.
static uint64_t decodeAutoTape(uint32_t typeId, const JsonTape::Document& doc) {
    AutoDecode ad(doc);
    HPointer out = makeJsonNull();
    if (ad.run(0, typeId, &out)) {
        Unboxable slot;
        const u8 kind = decodedSlot(Allocator::instance(), out, slot);
        return makeOkKinded(slot, kind);
    }
    // Failure at the failing node, wrapped in its path from the inside out.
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

// Runs the Json.Auto decoder at the type `typeId` on the Value `valueHP`. A GC point.
static uint64_t decodeAuto(uint32_t typeId, HPointer valueHP) {
    StackRootGuard valueRoot(&valueHP);
    const Custom* c = nullptr;
    // A view of the type itself: its value, at once (plans/json-value-native-representation.md step 5.6).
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

// The field cache of one call of the interpreter (step 7.1.3): for a `field` decoder node, the keys array form it
// last searched and the index it found there. Objects of one parse with the same keys share their keys array
// (step 7.1.1), so a list of rows looks each field up once. Owned by `Json.run`, `Json.runOnString` and
// `eco_json_run_on_utf8` on their stacks, so it is C++ memory dropped when they return (no heap object is ever
// written); a callback that runs a decoder again installs its own. Its words are rooted in one record, so a
// collection moves them together with the objects; a hit needs both words equal, which means the same objects
// (FORBID_HEAP_005: unequal words prove nothing, so a miss falls back to the search).
struct DecodeCtx {
    static constexpr uint32_t kEntries = 32;
    static thread_local DecodeCtx* current;

    RootedSlots words;  // reserves nothing until a field is cached: a call that reads no field costs no malloc
    uint32_t index[kEntries] = {};
    uint32_t count = 0, next = 0;
    DecodeCtx* saved;

    DecodeCtx() : saved(current) { current = this; }
    ~DecodeCtx() { current = saved; }
    DecodeCtx(const DecodeCtx&) = delete;
    DecodeCtx& operator=(const DecodeCtx&) = delete;

    // The index the node `node` found in the keys array `keys`, or UINT32_MAX.
    uint32_t find(uint64_t node, uint64_t keys) const {
        for (uint32_t e = 0; e < count; ++e)
            if (hpBits(words[2 * e]) == node && hpBits(words[2 * e + 1]) == keys) return index[e];
        return UINT32_MAX;
    }

    // The same for a JSON view's record (step 7.3): the slot, in field-name order, that the `field` node `node`
    // found in a record of the type `type`. Type ids are not heap words, so they are kept apart from `words`.
    RootedSlots typedWords;
    uint32_t typedType[kEntries] = {}, typedIndex[kEntries] = {};
    uint32_t typedCount = 0, typedNext = 0;

    uint32_t findTyped(uint64_t node, uint32_t type) const {
        for (uint32_t e = 0; e < typedCount; ++e)
            if (typedType[e] == type && hpBits(typedWords[e]) == node) return typedIndex[e];
        return UINT32_MAX;
    }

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

    // Records that `node` found its key at `i` in `keys`, replacing the oldest entry once all are used.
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

static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn);

// elm/json decodes a list, an array or an object's values from the first to the last and reports
// the first that fails, wrapped in `Index` or `Field`. The list and key-value decoders below decode
// from the last, so on a failure they decode again from the front with these two, which return that
// error. Decoders are pure, so the same element fails again; only the error path pays for the rescan.

// Allocates `Err (Index i e)` for the first element `i` of the array Value `arrayHP`, of `len`
// elements, that `elemDecHP` fails on with `e`. A GC point.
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

// Allocates `Err (Field key e)` for the first member `key` of the object Value `objectHP` whose value
// `valDecHP` fails on with `e`. A GC point.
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

// ---- Decoding JSON views in place (step 7.3) ---------------------------------------------------------------
//
// A decoder that takes a JSON view (Json.Auto) apart reads the view's children where they are, through the
// mapping's nodes (runtime JsonMapping.hpp), instead of making a Value per child. A node holds raw heap words; each
// function below roots the boxed ones (a node's `word`, and its slot words of kind 0) and re-reads them after every
// GC point. Unboxed slot bits (kinds 1-3) are kept as they are and never rooted: an unboxed Int must not be traced.

namespace {

// The boxed words of one node, rooted for the life of the object, and the node brought up to date from them.
class RootedNode {
public:
    explicit RootedNode(const json::Node& n)
        : n_(n),
          w_(hpFromBits(n.word != 0 ? n.word : hpBits(listNil()))),
          a_(hpFromBits(n.slot.kind == 0 && n.slot.bits != 0 ? n.slot.bits : hpBits(listNil()))),
          b_(hpFromBits(n.slot2.kind == 0 && n.slot2.bits != 0 ? n.slot2.bits : hpBits(listNil()))),
          guard_(&w_, &a_, &b_) {}

    json::Node get() const {
        json::Node n = n_;
        if (n_.word != 0) n.word = hpBits(w_);
        if (n.str.form == json::Str::Form::Word && n_.word != 0) n.str.word = n.word;
        if (n_.slot.kind == 0 && n_.slot.bits != 0) n.slot.bits = hpBits(a_);
        if (n_.slot2.kind == 0 && n_.slot2.bits != 0) n.slot2.bits = hpBits(b_);
        return n;
    }

private:
    json::Node n_;
    HPointer w_, a_, b_;
    StackRootGuard guard_;
};

// The children of a node, copied out of its cursor (whose raw addresses a collection would leave stale) with their
// boxed words rooted in one buffer. Filling it allocates nothing on the Elm heap.
class NodeChildren {
public:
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

    size_t size() const { return entries_.size(); }

    // Child `i` and its key, brought up to date.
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
    json::Str key(size_t i) const {
        json::Str k = entries_[i].key;
        if (entries_[i].rKey != SIZE_MAX) k.word = hpBits(roots_[entries_[i].rKey]);
        return k;
    }

private:
    struct Entry {
        json::Str key;
        json::Node node;
        size_t rKey = SIZE_MAX, rWord = SIZE_MAX, rSlot = SIZE_MAX, rSlot2 = SIZE_MAX;
    };
    std::vector<Entry> entries_;
    RootedSlots roots_;

    size_t root(uint64_t w) {
        roots_.push(hpFromBits(w));
        return roots_.size() - 1;
    }
};

// A String of a mapping string (a key or a scalar): the word itself, or a new String. A GC point.
HPointer stringOfStr(const json::Str& s) {
    json::Node n;
    n.kind = json::NodeKind::String;
    n.str = s;
    if (s.form == json::Str::Form::Word) n.word = s.word;
    return json::valueOf(n);
}

}  // namespace

static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn);

// The `Ok` of a scalar decoder (`string`, `int`, `float`, `bool`) on a scalar node it accepts, or 0 for any other
// pair, which the caller runs in full (errors included). A GC point when it answers.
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

// Runs the decoder `decoderHP` on the node `nodeIn` (a JSON view's contents or anything it reaches), as
// `runDecoder` runs it on the node's Value, with the same results and errors. A GC point.
static uint64_t runDecoderNode(HPointer decoderHP, const json::Node& nodeIn) {
    auto& allocator = Allocator::instance();
    if (nodeIn.src == json::Node::Src::Word) return runDecoder(decoderHP, nodeIn.word);
    StackRootGuard decRoot(&decoderHP);
    RootedNode in(nodeIn);
    const json::Node n0 = in.get();
    // The node's Value, for `value`, failures and the decoders that pass their input on. A GC point.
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
            // The member, found without allocating; then only it is decoded. A record's fields are matched by
            // name before their nodes are made.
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
            // As runDecoder's `mapN`, each argument decoder on the node itself.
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
            // Everything else passes its input on whole (succeed, fail, andThen, oneOf, Json.Auto): it gets the
            // node's Value, a view for an array or object (O(1)).
            HPointer v = value();
            return runDecoder(decoderHP, hpBits(v));
        }
    }
}

// Runs the decoder `decoderHP` on the Value `jvalEncIn` and returns the `Result`. A GC point: it allocates
// and may call Elm closures.
//
// The errors are elm/json's. A list, array or key-value decoder fails with the first element, in
// JSON order, that fails, wrapped in `Index` or `Field`; `mapN` decoders run in argument order and
// return the first failure. `oneOf` returns the first success, and if none succeeds, `OneOf` of every
// alternative's error in order.
//
// Implementation: both arguments are rooted (as `decoderHP` and `jvalHP`) for the whole body, and the
// raw `decoder` and `jval` pointers are valid only until the first GC point; after one, re-derive
// them through `resolveDecoder` and `resolveJval`. A recursive call must be passed
// `hpBits(jvalHP)`, not `jvalEncIn`, which is an unrooted copy.
static uint64_t runDecoder(HPointer decoderHP, uint64_t jvalEncIn) {
    auto& allocator = Allocator::instance();

    HPointer jvalHP = Export::decode(jvalEncIn);
    StackRootGuard topRoots(&decoderHP, &jvalHP);

    // Null for a constant: a decoder with no arguments.
    auto resolveDecoder = [&]() -> Custom* {
        if (decoderHP.ptr_ind != 0) return nullptr;
        return static_cast<Custom*>(Allocator::resolveFast(decoderHP));
    };
    // The Value's Custom (an array or object form), re-read after a GC point.
    auto resolveJval = [&]() -> const Custom* {
        return static_cast<const Custom*>(Allocator::resolveFast(jvalHP));
    };

    Custom* decoder = resolveDecoder();
    // A constant that is not null-cons gives ctor 0.
    const u16 dctor = decoder ? decoder->ctor
                              : static_cast<u16>(isNullConsBits(hpBits(decoderHP))
                                                     ? nullConsTagBits(hpBits(decoderHP))
                                                     : 0);
    const Custom* jval = nullptr;
    json::Kind jkind = json::classify(hpBits(jvalHP), &jval);

    // A JSON view (Json.Auto) read by a decoder that takes it apart is read in place, through the mapping's nodes
    // (step 7.3, `runDecoderNode`); every other decoder gets the view word itself.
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
            // Elm accepts any number for which `Number.isInteger` holds, so an integral float such
            // as 1.0 or 1e3 decodes too (-0.0 as 0). One outside the i64 range fails, a documented
            // divergence: Elm would answer with a double that eco's 64-bit Int cannot hold.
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

            // Each head takes the kind its decoded value carries (okSlotCanonical). Every element has the
            // list's element type, so the kinds agree, and the chunk path takes the first one's.
            HPointer elemDecHP = decoder->values[0].p;
            u8 elemConsKind = 0;  // 0 = boxed

            const u32 len = json::arrayLength(jval);

            // When the runtime builds lists from chunks, the heads go on its rooted scratch stack and
            // `eco_scratch_finish` builds one chunked list from them, instead of `len` cons cells. It
            // decodes in the same order as the cell path below, so both report the same failure, and
            // `eco_scratch_finish` reverses what was pushed, so both give the same list.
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
                // A boxed head is a handle and must be rooted across `cons`; an unboxed one is a number.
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

            // Each element keeps the kind its decoded value carries; `elements` roots the boxed ones.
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

            // As for a list, `array (field "v" int)` gives an Array Int too. Every element has the one
            // element type, so the first decides.
            const u8 elemKind = len > 0 ? elements.kind(0) : u8{0};
            HPointer resultArr = buildElmArrayFromElements(elements, elemKind);
            return makeOk(resultArr);
        }

        case DEC_FIELD: {
            const uint64_t nameBits = hpBits(decoder->values[0].p);
            if (jkind != json::Kind::Object) {
                return expecting("an OBJECT with a field named `" + elmStringToStd(nameBits) + "`", jvalHP);
            }
            // Keys are compared as Strings, in place; nothing allocates until the match is decoded. The call's
            // field cache (step 7.1.3) answers first for an object whose keys array this node searched before.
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

            // Each tuple's value slot takes the kind its decoded value carries (okSlotCanonical). The list is
            // built by prepending from the last member.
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
            // A rooted cursor, because each recursive call is a GC point. Every alternative's error is
            // kept, in order, for `OneOf`; they cross later decodes, so `RootedSlots` roots them all
            // with one record.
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

            // The callback and the sub-decoders, rooted in one fixed buffer; every decoded value stays current
            // across the later sub-decoders and the closure call in `vals`, with its kind.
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


//===----------------------------------------------------------------------===//
// Payload check (PORT_009)
//===----------------------------------------------------------------------===//
//
// `eco_json_check_payload` tells, on any thread and without the Elm heap, whether JSON text decodes
// with the decoder the compiler builds for a port or flags payload type (`Compiler.LocalOpt.Typed.Port`),
// so that a host send or a program's flags can be refused when they are given rather than after the
// eco thread has failed to decode them. The type comes as a descriptor (`Mono.payloadSchema`):
//
//   i Int    f Float    b Bool    s String    u unit (null)    v anything (Json.Value)
//   M<x> Maybe    L<x> List    A<x> Array    (<x><y>) and (<x><y><z>) tuples
//   {<n>:<name><x>...} a record, one entry per field: the name's length in bytes, `:`, the name, its type
//
// The rules are the native decoders' (`runDecoder`): an Int is a JSON integer or an integral float in
// the i64 range, a Float any number, a Maybe `null` or its contents, a tuple an array with at least its
// arity of elements, a record an object with every field (others are ignored). The text is parsed by the
// lexer `Elm_Kernel_Json_runOnString` uses, into a tape (JsonTape.hpp).

namespace {

/** Checks one JSON value against a descriptor, reading the descriptor as it goes. */
class PayloadChecker {
public:
    PayloadChecker(const JsonTape::Document& doc, const char* schema) : doc_(doc), at_(schema) {}

    // Returns whether node `vi` matches the descriptor at the current position, and moves past it either
    // way. On a mismatch, `problem` says where and why.
    bool check(uint32_t vi) {
        using JsonTape::Type;
        const JsonTape::Node& v = doc_.at(vi);
        const char c = *at_++;
        switch (c) {
            case 'v': return true;
            case 'i': return isInt(v) || fail(vi, "an INT");
            case 'f': return v.type == Type::Int || v.type == Type::Float || fail(vi, "a FLOAT");
            case 'b': return v.type == Type::Bool || fail(vi, "a BOOL");
            case 's': return v.type == Type::String || fail(vi, "a STRING");
            case 'u': return v.type == Type::Null || fail(vi, "null");
            case 'M': {
                if (v.type == Type::Null) {
                    skip();
                    return true;
                }
                return check(vi);
            }
            case 'L':
            case 'A': {
                if (v.type != Type::Array) {
                    skip();
                    return fail(vi, c == 'L' ? "a LIST" : "an ARRAY");
                }
                const char* elem = at_;
                uint32_t i = 0;
                for (uint32_t e = v.first; e != JsonTape::kNone; e = doc_.at(e).next, ++i) {
                    at_ = elem;
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!check(e)) return false;
                    path_.pop_back();
                }
                if (v.count == 0) skip();
                return true;
            }
            case '(': {
                size_t arity = 0;
                for (const char* p = at_; *p != ')' && *p; p = skipFrom(p)) ++arity;
                if (v.type != Type::Array) {
                    while (*at_ != ')') skip();
                    ++at_;
                    return fail(vi, "an ARRAY");
                }
                for (size_t i = 0; i < arity; ++i) {
                    if (i >= v.count) {
                        while (*at_ != ')') skip();
                        ++at_;
                        return fail(vi, "a LONGER array. Need index " + std::to_string(i) + " but only see " +
                                            std::to_string(v.count) + " entries");
                    }
                    path_.push_back("[" + std::to_string(i) + "]");
                    if (!check(doc_.element(v, static_cast<uint32_t>(i)))) return false;
                    path_.pop_back();
                }
                ++at_;  // ')'
                return true;
            }
            case '{': {
                while (*at_ != '}') {
                    const std::string name = readName();
                    const uint32_t m = v.type == Type::Object ? doc_.member(v, name) : JsonTape::kNone;
                    if (m == JsonTape::kNone) {
                        skip();
                        while (*at_ != '}') {
                            (void)readName();
                            skip();
                        }
                        ++at_;
                        return fail(vi, "an OBJECT with a field named `" + name + "`");
                    }
                    path_.push_back("." + name);
                    if (!check(m)) return false;
                    path_.pop_back();
                }
                ++at_;  // '}'
                return true;
            }
            default:
                // Not a descriptor this checker knows: accept, and leave the decoding to the eco thread.
                unknown_ = true;
                return true;
        }
    }

    bool unknown() const { return unknown_; }
    const std::string& problem() const { return problem_; }

private:
    // Whether `v` decodes as an Int: DEC_INT in `runDecoder`.
    static bool isInt(const JsonTape::Node& v) {
        if (v.type == JsonTape::Type::Int) return true;
        if (v.type != JsonTape::Type::Float) return false;
        i64 n;
        return v.number == 0.0 || json::floatIsInt(v.number, &n);
    }

    // Returns the position just past the descriptor at `p`.
    static const char* skipFrom(const char* p) {
        switch (*p++) {
            case 'M':
            case 'L':
            case 'A':
                return skipFrom(p);
            case '(':
                while (*p != ')' && *p) p = skipFrom(p);
                return *p ? p + 1 : p;
            case '{':
                while (*p != '}' && *p) {
                    size_t n = 0;
                    while (*p >= '0' && *p <= '9') n = n * 10 + static_cast<size_t>(*p++ - '0');
                    p += 1 + n;  // ':' and the name
                    p = skipFrom(p);
                }
                return *p ? p + 1 : p;
            default:
                return p;
        }
    }

    void skip() { at_ = skipFrom(at_); }

    std::string readName() {
        size_t n = 0;
        while (*at_ >= '0' && *at_ <= '9') n = n * 10 + static_cast<size_t>(*at_++ - '0');
        ++at_;  // ':'
        std::string name(at_, n);
        at_ += n;
        return name;
    }

    bool fail(uint32_t vi, const std::string& expecting) {
        std::string where = "json";
        for (const auto& step : path_) where += step;
        std::string shown = doc_.print(vi, 4, 500);
        if (shown.size() > 500) shown = shown.substr(0, 500) + "...";
        std::string indented = "    ";
        for (char ch : shown) {
            indented += ch;
            if (ch == '\n') indented += "    ";
        }
        problem_ = (path_.empty() ? std::string("Problem with the given value:")
                                  : "Problem with the value at " + where + ":") +
                   "\n\n" + indented + "\n\nExpecting " + expecting;
        return false;
    }

    const JsonTape::Document& doc_;
    const char* at_;
    std::vector<std::string> path_;
    std::string problem_;
    bool unknown_ = false;
};

}  // namespace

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

// The Int, Float and Char variants of `null` and `succeed` (G3): the value arrives raw, and the decoder
// holds it raw with its kind, which the result it gives keeps.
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

// Allocates a `mapN` decoder with ctor `ctor` and `nFields` boxed fields, the closure followed by the
// decoders, from `args` in that order. Every argument is rooted across the allocation. `args` must
// hold exactly `nFields` words.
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

// Checks, in ECO_HEAP_VALIDATE builds, that a `Result` leaving the decoder at an escape point has the
// layout compiled code reads: compiled code decides a heap field's layout from the field's type alone, and
// reads the `Ok` payload of a `Result Error Int` as an unboxed Int without looking at the header's kind
// bits. Every decoded value carries its kind (`makeOkKinded`, `okSlotCanonical`; G3), so an `Ok` whose
// boxed payload is an Int, Float or Char is a defect and aborts. Returns `result` unchanged.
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

// Parses the Elm String word `strBits` into the tape `doc`, as `parseElmString` parses it into a Value. Returns
// false with the parser's message in `error`. Does not allocate on the Elm heap.
static bool tapeOfElmString(uint64_t strBits, JsonTape::Document& doc, std::string& error) {
    static thread_local ParseInput input;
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

// Implementation: a decoder must be a null-cons constant or a heap object; anything else gives
// `Err` "Invalid decoder". The Value is decoded as it is: every Value has the one representation.
HPtr Elm_Kernel_Json_run(HPtr decoder, HPtr value) {
    // A Json.Auto decoder reads no field, so it needs no field cache (whose setup would cost an O(1) round trip).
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

// Implementation: text that does not parse gives `Err (Failure ("This is not valid JSON! " ++ message)
// string)`, as elm/json does, where `message` is the parser's own and `string` is the text itself, a String
// Value.
HPtr Elm_Kernel_Json_runOnString(HPtr decoder, HPtr jsonString) {
    DecodeCtx ctx;
    HPointer decoderHP = Export::decode(decoder.toBits());
    HPointer strHP = Export::decode(jsonString.toBits());
    // A Json.Auto decoder reads the text straight into its tape, without building the Value first.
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

// Implementation: the text is what `JSON.stringify(value, null, indent)` gives (JsonWrite.cpp). An
// `indent` above 0 prints one element or field per line, indented by `indent` spaces per level, at
// most 10 as in JavaScript; 0 or less prints on one line with no whitespace between tokens. No C++
// exception leaves this export: one that would, such as `std::bad_alloc`, ends the process with a
// message instead of unwinding through compiled code.
HPtr Elm_Kernel_Json_encode(int64_t indent, HPtr value) {
    static thread_local std::string out;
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

// Implementation: `value` arrives boxed. A String (any form, Empty included) or Bool is already a Value and
// returns as it is; a heap Int becomes an Int Value and a heap Float a Float Value (NaN null, `jsonFloat`); a
// heap Char a one-character String. A Json.Encode builder (`list`, `array`, `set`, `object` and `dict` all
// end in `wrap`) is finished into an array or object. Anything else, a Value or a user value the Debugger
// passes through, returns unchanged.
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

// The `_Int`, `_Float` and `_Char` variants of `Json.wrap` take the value unboxed.
HPtr Elm_Kernel_Json_wrap_Int(int64_t value) {
    return HPtr::fromBits(hpBits(makeJsonInt(value)));
}

HPtr Elm_Kernel_Json_wrap_Float(double value) {
    return HPtr::fromBits(hpBits(jsonFloat(value)));
}

// Implementation: the code point is the low 32 bits of `value_raw`, as for every Char crossing the
// kernel ABI (`elm-kernel-cpp/KernelExports`); the Value is the one-character String, as JavaScript gives.
HPtr Elm_Kernel_Json_wrap_Char(uint64_t value_raw) {
    return HPtr::fromBits(hpBits(StringOps::fromChar(static_cast<uint32_t>(value_raw & 0xFFFFFFFFu))));
}

// Implementation: JSON null, the null-cons word of `json::kNull`; nothing is allocated.
HPtr Elm_Kernel_Json_encodeNull() {
    return HPtr::fromBits(json::nullWord());
}

// Implementation: the end of an array builder, a one-field Custom (HEAP_044 forbids zero-field Customs);
// `wrap` finishes the builder.
HPtr Elm_Kernel_Json_emptyArray() {
    return HPtr::fromBits(hpBits(custom1(json::kEncArrayEnd, boxed(unit()), 0)));
}

HPtr Elm_Kernel_Json_emptyObject() {
    return HPtr::fromBits(hpBits(custom1(json::kEncObjectEnd, boxed(unit()), 0)));
}

// Implementation: returns a new array cell `{ func entry, array }`, newest first; `wrap` reverses the chain.
// `array` itself is not changed.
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

// Implementation: returns a new object cell `{ key, value, object }`, newest first. `object` itself is not
// changed.
HPtr Elm_Kernel_Json_addField(HPtr key, HPtr value, HPtr object) {
    return HPtr::fromBits(hpBits(customBoxed(json::kEncObjectCell, {Export::decode(key.toBits()),
                                                                    Export::decode(value.toBits()),
                                                                    Export::decode(object.toBits())})));
}

// Checks the JSON text `jsonText` against the payload descriptor `schema` (see "Payload check" above).
// Returns 1 if it decodes. Otherwise returns 0 and, if `problem` is not null, sets `*problem` to a
// malloc'd message, which the caller frees: the parser's message for text that is not JSON, or what
// was found and expected where the value does not match. Pure: may be called on any thread.
int eco_json_check_payload(const char* schema, const char* jsonText, char** problem) {
    std::string message;
    try {
        JsonTape::Document doc;
        std::string parseError;
        const char* text = jsonText ? jsonText : "";
        if (!doc.parse(text, std::strlen(text), parseError)) {
            message = "This is not valid JSON! " + parseError;
        } else {
            PayloadChecker checker(doc, schema ? schema : "v");
            if (checker.check(0)) return 1;
            message = checker.problem();
        }
    } catch (const std::exception& e) {
        message = std::string("The payload could not be checked: ") + e.what();
    }
    if (problem) *problem = ::strdup(message.c_str());
    return 0;
}

// Runs `decoder` on the `n` bytes of host UTF-8 JSON at `text` (an incoming port payload, a program's
// flags), as `runOnString` would on the same text as a String, without making that String. A GC point.
HPtr eco_json_run_on_utf8(HPtr decoder, const char* text, size_t n) {
    DecodeCtx ctx;
    HPointer decoderHP = Export::decode(decoder.toBits());
    HPointer value = makeJsonNull();
    std::string parseError;
    {
        StackRootGuard guard(&decoderHP);
        std::vector<uint64_t> seeds;
        collectFieldNames(decoderHP, seeds);
        if (!parseUtf8(text, n, value, parseError, seeds)) {
            HPointer textHP = allocStringFromUTF8(std::string(text, n));
            return HPtr::fromBits(makeFailure("This is not valid JSON! " + parseError, textHP));
        }
    }
    return HPtr::fromBits(rewrapEscapingResult(runDecoder(decoderHP, hpBits(value))));
}

// Returns the JSON text of the Value `value` (compact, as `Json.Encode.encode 0` writes it) in a malloc'd,
// nul-terminated buffer the caller frees, and its length in `*len`. Does not allocate on the Elm heap.
char* eco_json_encode_utf8(HPtr value, size_t* len) {
    std::string out;
    JsonWrite::write(value.toBits(), 0, out);
    char* buf = static_cast<char*>(std::malloc(out.size() + 1));
    if (!buf) std::abort();
    std::memcpy(buf, out.data(), out.size());
    buf[out.size()] = '\0';
    if (len) *len = out.size();
    return buf;
}

} // extern "C"
