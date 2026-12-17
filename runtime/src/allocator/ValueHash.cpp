//===- ValueHash.cpp - The hash of any Elm value --------------------------===//
//
// The walker behind `eco_hash_value` (ValueHash.hpp). It must give equal hashes for any two values `==`
// (elm/core's `Utils.equal`) finds equal; unequal values may collide, since SeqDict resolves a collision
// with `==`. Its result is in [1, 2^32), because SeqDict reads it 5 bits at a time and 0 is kept free
// for "not computed".
//
// design_docs/theory/runtime/value-hash.md defines it exactly (definition v7). The walk follows
// content, never representation, so that equal values hash alike whatever form they are stored in:
//   - Int, Float and Char hash their value, whether boxed or unboxed in their container;
//   - a String is hashed on its own (`stringHash`: CRC32C of its UTF-16 units and its length, whatever
//     its form, definition v4) and mixed in as one word, and the Empty constant hashes as the String ""
//     does;
//   - Bytes are hashed by their content (CRC32C of the bytes, and the length), whatever their form;
//   - a list hashes its elements, whatever mix of cells and chunk views its spine is;
//   - a Dict hashes its key-value pairs in key order, as `==` compares Dicts by content, not tree shape;
//   - a SeqDict hashes its key-value pairs in insertion order, as `==` compares them (SeqDictLayout.hpp);
//   - a Hashed (eco/system's `Hash.Hashed`, HEAP_089) contributes its stored hash, and its value is not
//     walked; a Hashed hashed on its own is its stored hash;
//   - a Json.Value (HEAP_093) hashes as JSON compares: numbers mathematically (an integral Float as its Int),
//     arrays by their elements whatever their chunking, objects by the sum of their members' hashes, in any
//     member order (definition v6);
//   - a tensor (HEAP_099) hashes its dtype, shape and the CRC32C of its element bytes, a -0 Float element
//     fed as +0, as `==` compares elements with == (definition v7).
//
// The walk is bounded so that a hash costs O(1) in the size of a large structure: at most `kMaxDepth`
// levels of nesting, and `kMaxItems` list elements, Dict entries and fields in all. Every String is
// hashed whole (definition v4), so a String costs time linear in its length, as `==` on it does. The
// bounds count content only, so they cut equal values at the same place. The
// walk allocates nothing, so no collection can run and no object moves while it runs.
//
//===----------------------------------------------------------------------===//

#include "ValueHash.hpp"

#include "Allocator.hpp"
#include "Crc32c.hpp"
#include "HeapHelpers.hpp"
#include "JsonMapping.hpp"
#include "SeqDictLayout.hpp"
#include "StringOps.hpp"

#include "PermanentSpace.hpp"
#include "ThreadLocalHeap.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

using namespace Elm;

namespace {


/// The constructor tag of `Dict.RBNode_elm_builtin`, as in elm-kernel's Utils.cpp.
constexpr u16 kCtorDictNode = 0xFFFF;

constexpr int kMaxDepth = 16;
constexpr int kMaxItems = 256;


// Markers mixed in before a value of each kind, so that, for example, a Char and a one-unit String differ.
enum Marker : u32 {
    kInt = 1, kFloat, kChar, kString, kEmpty, kConst, kTuple, kList, kListEnd, kCustom, kRecord,
    kArray, kDict, kSeqDict, kOther, kTag,
    // Appended by definition v5; never renumber the ones above.
    kBytes = 17, kHashed = 18,
    // Appended by definition v6 (Json.Value, HEAP_093).
    kJsonArray = 19, kJsonObject = 20,
    // Appended by definition v7 (Tensor, HEAP_099).
    kTensor = 21
};

// The most members of a Json object whose members are hashed (each by its own sub-hasher, the results
// summed so that member order does not matter); a larger object hashes by its size alone.
constexpr u32 kJsonObjectMembersHashed = 32;
// The item budget of each member's sub-hasher: fixed, so a member's hash never depends on its siblings.
constexpr int kJsonMemberItems = 8;

// MurmurHash3's finalizer: spreads every input bit over every output bit.
u32 fmix32(u32 h) {
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

// Hash definition v2 never gives 0, so that 0 can mean "not computed" (design_docs/theory/runtime/
// value-hash.md).
u32 nonZero(u32 h) { return h == 0 ? 1u : h; }

// The String's own hash, definition v4 (design_docs/theory/runtime/value-hash.md): its raw state is
// CRC32C over its UTF-16 units (a UTF-8 form's bytes are its units; Crc32c.hpp), and its hash is
// `nonZero(fmix32(raw ^ n))`, n its length. A String's hash slot (HEAP_088) holds the raw state, so
// that a String built from parts can be given its raw state from theirs (`crc32c::combine`,
// plans/hash-reuse-explicit-vs-cached.md §4.1.5), and so can a rope from its children.

u32 hashFromRaw(u32 raw, i64 n) { return nonZero(fmix32(raw ^ static_cast<u32>(n))); }

u32 stringValueHash(void* s);

u32 fillSlots(u64 viewBits);

// Returns the low half of the hash slot (HEAP_090) of the slotted Custom or Record `o`: its value hash, or 0
// while it is not computed.
u32 loadSlot(void* o) { return __atomic_load_n(reinterpret_cast<u32*>(hashSlotPtr(o)), __ATOMIC_RELAXED); }

// Returns the stored hash of the `Hashed` view `p` (HEAP_091): the low half of its object's hash slot
// (HEAP_090), computed and stored first if the slot is still 0 (`fillSlots`), or for a String its value hash
// from the raw state in its HEAP_088 slot.
u32 viewHash(HPointer p) {
    void* o = Allocator::resolveFast(p);
    if (hasHashSlot(static_cast<Header*>(o))) {
        const u32 v = loadSlot(o);
        return v != 0 ? v : fillSlots(hpBits(p));
    }
    assert(alloc::isString(o) && stringHashSlot(o) && "a Hashed view refers to an object without a hash slot");
    return stringValueHash(o);
}

// The raw state of the String `s`, computed from its units: reads and writes no slot.
u32 rawFromUnits(void* s) {
    u32 c = crc32c::kEmpty;
    StringOps::forEachSegmentEx(
        s,
        [&](const u16* p, u32 len) { c = crc32c::update16(c, p, len); },
        [&](const u8* p, u32 len) { c = crc32c::update8(c, p, len); });
    return c;
}

// The raw state of the non-empty String `s`: its slot when filled, otherwise computed and stored in
// its slot, if it has one. A rope below the saturated height is composed from its children, each
// read, or computed and stored, the same way, so ropes that share a child never read it again; the
// height (at most kRopeHeightMax) bounds the recursion. A saturated rope is read from its units.
u32 rawFill(void* s) {
    u32* slot = stringHashSlot(s);
    if (slot) {
        const u32 v = __atomic_load_n(slot, __ATOMIC_RELAXED);
        if (v != 0) return v;
    }
    u32 v;
    if (static_cast<Header*>(s)->tag == Tag_StringRope && StringOps::heightOf(s) < kRopeHeightMax) {
        auto* r = static_cast<ElmStringRope*>(s);
        void* left = Allocator::resolveFast(r->left);
        void* right = Allocator::resolveFast(r->right);
        v = crc32c::combine(rawFill(left), rawFill(right), static_cast<u64>(StringOps::length(right)));
    } else {
        v = rawFromUnits(s);
    }
    if (slot && v != 0) __atomic_store_n(slot, v, __ATOMIC_RELAXED);
    return v;
}


// ===== String hash census (ECO_HASH_CENSUS=1, plans/seq-data-structures-performance.md D4) =========
//
// Counts every non-empty String the hash reads, and the units it reads, by the String's form, its
// length, where it lives at hash time (the nursery before or after surviving a collection, the old
// generation, PermanentSpace), and whether it is the hashed value itself or nested in one. It also
// counts the hashes of a String object that was already hashed since the last minor collection (an
// open-addressing table keyed by address, cleared when the nursery's minor sequence moves on, since a
// collection moves objects): a lower bound on what a cached hash would save. Printed to stderr at exit.
// The runtime has one mutator thread, so plain counters suffice.

namespace census {

struct Counts {
    uint64_t calls = 0;
    uint64_t units = 0;
};

const char* const kForms[] = {"flat UTF-16", "UTF-8 leaf", "slice", "rope", "large", "UTF-8 view", "other"};
const char* const kLengths[] = {"< 32", "32-255", "256-4095", ">= 4096"};
const char* const kAges[] = {"nursery, age 0", "nursery, survived", "old generation", "permanent"};

Counts byForm[7], byLength[4], byAge[4], topLevel, nested, repeated, cached;
std::vector<const void*> seen;
size_t seenCount = 0;
uint64_t epoch = ~0ULL;

// Build sites (plans/hash-reuse-explicit-vs-cached.md B5c and B6's census): per site, the Strings with a hash
// slot it built, how many were given their raw state at build, the units read to do so, and how many
// of each were hashed before the next minor collection (a table of the built objects' addresses,
// cleared with the epoch, as `seen`): a lower bound on how many builds a given hash serves.
const char* const kSites[] = {"append", "concat", "join", "rope", "cons", "propagate"};
struct SiteCounts {
    uint64_t built = 0, given = 0, unitsHashed = 0, hashedLater = 0, hashedLaterGiven = 0;
};
SiteCounts sites[Elm::kBuildSiteCount];
struct Built {
    const void* obj;
    uint8_t site;
    bool given;
    bool counted;
};
std::vector<Built> built;
size_t builtCount = 0;
uint64_t builtEpoch = ~0ULL;

size_t builtIndex(const void* s, bool insert) {
    uint64_t now = Allocator::instance().getCurrentThreadHeap()->getNursery().minorSeq();
    if (now != builtEpoch || built.empty()) {
        builtEpoch = now;
        built.assign(1u << 20, Built{nullptr, 0, false, false});
        builtCount = 0;
    }
    size_t mask = built.size() - 1;
    size_t i = (reinterpret_cast<uintptr_t>(s) >> 3) * 0x9E3779B97F4A7C15ULL >> 40 & mask;
    while (built[i].obj != nullptr) {
        if (built[i].obj == s) return i;
        i = (i + 1) & mask;
    }
    if (!insert || builtCount * 2 >= built.size()) return SIZE_MAX;
    built[i].obj = s;
    builtCount++;
    return i;
}

bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("ECO_HASH_CENSUS");
        return v != nullptr && std::string(v) == "1";
    }();
    return on;
}

void add(Counts& c, uint64_t units) {
    c.calls++;
    c.units += units;
}

void print() {
    auto row = [](const char* label, const Counts& c) {
        std::fprintf(stderr, "  %-22s %12llu %14llu\n", label, static_cast<unsigned long long>(c.calls),
                     static_cast<unsigned long long>(c.units));
    };
    std::fprintf(stderr, "\n=== String hash census (ECO_HASH_CENSUS) ===\n  %-22s %12s %14s\n", "", "hashes", "units read");
    for (int i = 0; i < 7; ++i) row(kForms[i], byForm[i]);
    for (int i = 0; i < 4; ++i) row(kLengths[i], byLength[i]);
    for (int i = 0; i < 4; ++i) row(kAges[i], byAge[i]);
    row("top-level", topLevel);
    row("nested", nested);
    row("repeat (same object)", repeated);
    row("served by hash slot", cached);
    std::fprintf(stderr, "  build site     %10s %10s %14s %12s %12s\n", "built", "given", "units read", "hashed",
                 "hashed+given");
    for (int i = 0; i < Elm::kBuildSiteCount; ++i) {
        const SiteCounts& c = sites[i];
        if (!c.built) continue;
        std::fprintf(stderr, "  %-14s %10llu %10llu %14llu %12llu %12llu\n", kSites[i],
                     static_cast<unsigned long long>(c.built), static_cast<unsigned long long>(c.given),
                     static_cast<unsigned long long>(c.unitsHashed), static_cast<unsigned long long>(c.hashedLater),
                     static_cast<unsigned long long>(c.hashedLaterGiven));
    }
}

int formOf(void* s) {
    switch (static_cast<Header*>(s)->tag) {
        case Tag_String: return 0;
        case Tag_StringUtf8Leaf: return 1;
        case Tag_StringSlice: return 2;
        case Tag_StringRope: return 3;
        case Tag_LargeStringHeader: return 4;
        case Tag_StringUtf8View: return 5;
        default: return 6;
    }
}

// Whether `s` was already hashed in this minor epoch; records it if not.
bool seenBefore(void* s) {
    uint64_t now = Allocator::instance().getCurrentThreadHeap()->getNursery().minorSeq();
    if (now != epoch || seen.empty()) {
        epoch = now;
        seen.assign(1u << 20, nullptr);
        seenCount = 0;
    }
    if (seenCount * 2 >= seen.size()) return false; // table half full: stop recording this epoch
    size_t mask = seen.size() - 1;
    size_t i = (reinterpret_cast<uintptr_t>(s) >> 3) * 0x9E3779B97F4A7C15ULL >> 40 & mask;
    while (seen[i] != nullptr) {
        if (seen[i] == s) return true;
        i = (i + 1) & mask;
    }
    seen[i] = s;
    seenCount++;
    return false;
}

// Prints the census at exit, from the first String hashed or built.
void registerPrint() {
    static bool registered = false;
    if (!registered) {
        registered = true;
        std::atexit(print);
    }
}

void note(void* s, int64_t n, bool top) {
    registerPrint();
    uint64_t units = static_cast<uint64_t>(n);
    add(byForm[formOf(s)], units);
    add(byLength[n < 32 ? 0 : n < 256 ? 1 : n < 4096 ? 2 : 3], units);
    int age;
    if (Allocator::instance().isInNursery(s)) age = static_cast<Header*>(s)->age == 0 ? 0 : 1;
    else if (PermanentSpace::instance().contains(s)) age = 3;
    else age = 2;
    add(byAge[age], units);
    add(top ? topLevel : nested, units);
    if (seenBefore(s)) add(repeated, units);
    const size_t b = builtIndex(s, false);
    if (b != SIZE_MAX && !built[b].counted) {
        built[b].counted = true;
        sites[built[b].site].hashedLater++;
        if (built[b].given) sites[built[b].site].hashedLaterGiven++;
    }
}

// Counts a hash of the String `s` (`n` units) that its hash slot answered.
void noteCached(int64_t n) { add(cached, static_cast<uint64_t>(n)); }

} // namespace census

// The raw CRC32C register (from 0xFFFFFFFF, no final inversion) of a tensor's element bytes, each byte fed
// once (not widened to a UTF-16 unit as `crc32c::update8` does for a String's UTF-8 bytes), with every F64 or
// F32 element equal to -0 fed as +0 (definition v7), so that tensors `==` finds equal hash alike. The bytes
// go through `crc32c::update16` as little-endian byte pairs, which is the same CRC; an odd last byte (a U8
// or Bool tensor) is stepped bit by bit. Padding after the last element is not fed. Allocates nothing.
u32 tensorCrcTailByte(u32 c, u8 b) {
    c ^= b;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? 0x82F63B78u : 0u);
    return c;
}

u32 tensorCrcBytes(u32 c, const u8* p, size_t n) {
    if (n >= 2) {
        // update16 reads u16 units; copy through an aligned buffer unless `p` is 2-byte aligned.
        if ((reinterpret_cast<uintptr_t>(p) & 1u) == 0) {
            c = crc32c::update16(c, reinterpret_cast<const u16*>(p), n / 2);
        } else {
            alignas(8) u16 tmp[1024];
            for (size_t off = 0; off + 1 < n;) {
                const size_t units = std::min(sizeof(tmp) / 2, (n - off) / 2);
                std::memcpy(tmp, p + off, units * 2);
                c = crc32c::update16(c, tmp, units);
                off += units * 2;
            }
        }
    }
    if (n & 1u) c = tensorCrcTailByte(c, p[n - 1]);
    return c;
}

u32 tensorHashBytes(const ElmTensor* t) {
    const u8* data = tensorData(t);
    const u32 width = tensorElemWidth(t->dtype);
    const size_t total = static_cast<size_t>(tensorCount(t)) * width;
    if (t->dtype != TDT_F64 && t->dtype != TDT_F32) return tensorCrcBytes(crc32c::kEmpty, data, total);
    u32 c = crc32c::kEmpty;
    alignas(8) u8 buf[4096];
    for (size_t off = 0; off < total;) {
        const size_t n = std::min(sizeof(buf), total - off);
        std::memcpy(buf, data + off, n);
        for (size_t i = 0; i < n; i += width) {
            if (width == 8) {
                u64 w;
                std::memcpy(&w, buf + i, 8);
                if (w == 0x8000000000000000ull) std::memset(buf + i, 0, 8);
            } else {
                u32 w;
                std::memcpy(&w, buf + i, 4);
                if (w == 0x80000000u) std::memset(buf + i, 0, 4);
            }
        }
        c = tensorCrcBytes(c, buf, n);
        off += n;
    }
    return c;
}

struct Hasher {
    u32 h = 2166136261u;
    int items = kMaxItems;
    // Set only by `fillSlots`: a view met with an empty slot is pushed here and ends the walk, instead of
    // being filled by a nested walk, so filling a deep structure of views needs no deep C++ recursion.
    std::vector<u64>* pending = nullptr;

    void mix(u32 x) { h = (h ^ x) * 16777619u; }
    void mix64(u64 x) { mix(static_cast<u32>(x)); mix(static_cast<u32>(x >> 32)); }

    // Hashes `slot`, a field of kind `kind` (0 boxed, 1 Int, 2 Float, 3 Char), at nesting `depth`.
    void slot(Unboxable s, u32 kind, int depth) {
        switch (kind) {
            case 1: mix(kInt); mix64(static_cast<u64>(s.i)); return;
            case 2: floatValue(s.f); return;
            case 3: mix(kChar); mix(s.c); return;
            default: boxed(s.p, depth); return;
        }
    }

    void floatValue(f64 f) {
        mix(kFloat);
        if (f == 0.0) f = 0.0; // -0.0 == 0.0
        u64 bits;
        memcpy(&bits, &f, 8);
        mix64(bits);
    }

    // Hashes the String `s`; `top` says it is the hashed value itself rather than nested in one (for
    // the census only).
    //
    // The raw state comes from the String's hash slot when it is filled, and is otherwise computed and
    // stored there (`rawFill`, HEAP_088). The store may land in an object that has survived a collection,
    // or in PermanentSpace: the carve-out HEAP_088 makes from HEAP_SNAPSHOT_001 and HEAP_036. The value
    // depends only on the units, so every writer writes the same number, and a store a concurrent tenure
    // copy misses only costs a recomputation.
    void string(void* s, bool top = false) {
        i64 n = StringOps::length(s);
        if (n == 0) { mix(kEmpty); return; }
        if (census::enabled()) census::note(s, n, top);
        u32* slot = stringHashSlot(s);
        u32 raw = slot ? __atomic_load_n(slot, __ATOMIC_RELAXED) : 0;
        if (raw != 0) {
            if (census::enabled()) census::noteCached(n);
        } else {
            raw = rawFill(s);
        }
        mix(kString);
        mix(hashFromRaw(raw, n));
    }

    // Hashes the entries of the Dict tree at `p` in key order: left subtree, key, value, right subtree.
    void dict(HPointer p, int depth) {
        while (items > 0 && !alloc::isConstant(p)) {
            auto* n = static_cast<Custom*>(Allocator::resolveFast(p));
            dict(n->values[3].p, depth);
            if (items <= 0) return;
            items--;
            slot(n->values[1], customSlotKind(n, 1), depth + 1);
            slot(n->values[2], customSlotKind(n, 2), depth + 1);
            p = n->values[4].p;
        }
    }

    // A Json.Value node (HEAP_093, definition v6), a plain form or a JSON view's typed contents alike (JSON
    // views read through the Json.Auto mapping, JsonMapping.hpp), hashed as JSON's instance equality compares:
    // numbers mathematically (an integral Float within i64, and -0, as that Int); strings by their units, as a
    // String is; an array by its elements in order, whatever its form; an object by how many members it has
    // (counted up to 33) and, up to 32 members, the sum of one hash per member, each by a walker of its own with
    // a fixed budget, so member order changes nothing. Depth and items count JSON levels.
    void jsonNode(const json::Node& n, int depth) {
        switch (n.kind) {
        case json::NodeKind::Null: boxed(hpFromBits(json::nullWord()), depth); return;
        case json::NodeKind::Bool: boxed(n.boolean ? alloc::elmTrue() : alloc::elmFalse(), depth); return;
        case json::NodeKind::Int:
            mix(kInt);
            mix64(static_cast<u64>(n.integer));
            return;
        case json::NodeKind::Float: {
            i64 asInt;
            if (n.number == 0.0 || json::floatIsInt(n.number, &asInt)) {
                mix(kInt);
                mix64(static_cast<u64>(n.number == 0.0 ? 0 : asInt));
            } else {
                floatValue(n.number);
            }
            return;
        }
        case json::NodeKind::String: {
            if (n.str.form == json::Str::Form::Word) {
                boxed(hpFromBits(n.str.word), depth);
                return;
            }
            const size_t len = json::strLength(n.str);
            if (len == 0) {
                mix(kEmpty);
                return;
            }
            mix(kString);
            mix(hashFromRaw(json::strRaw(n.str), static_cast<i64>(len)));
            return;
        }
        case json::NodeKind::Other: boxed(hpFromBits(n.word), depth); return;
        case json::NodeKind::Array: {
            if (depth >= kMaxDepth || items <= 0) return;
            mix(kJsonArray);
            json::Cursor c(n);
            json::Node v;
            while (items > 0 && c.next(nullptr, &v)) {
                --items;
                jsonNode(v, depth + 1);
            }
            return;
        }
        case json::NodeKind::Object: {
            if (depth >= kMaxDepth || items <= 0) return;
            json::Cursor c(n);
            json::Str k;
            json::Node v;
            u32 count = 0, sum = 0;
            while (count <= kJsonObjectMembersHashed && c.next(&k, &v)) {
                ++count;
                if (count > kJsonObjectMembersHashed) break;
                Hasher member;
                member.items = kJsonMemberItems;
                json::Node keyNode;
                keyNode.kind = json::NodeKind::String;
                keyNode.str = k;
                member.jsonNode(keyNode, depth + 1);
                member.jsonNode(v, depth + 1);
                sum += member.h;
            }
            mix(kJsonObject);
            mix(count);
            items -= static_cast<int>(count);
            if (count <= kJsonObjectMembersHashed) mix(sum);
            return;
        }
        }
    }

    void boxed(HPointer p, int depth) {
        // A `Hashed` view (HEAP_091) is a `Hashed` whose hash is its object's slot: hashed as a wrapper is,
        // by the stored hash, before the tag of the word it views is looked at.
        if (isViewBits(hpBits(p))) {
            if (pending != nullptr) {
                void* o = Allocator::resolveFast(p);
                if (hasHashSlot(static_cast<Header*>(o)) && loadSlot(o) == 0) {
                    pending->push_back(hpBits(p));
                    items = 0;
                    return;
                }
            }
            mix(kHashed);
            mix(viewHash(p));
            return;
        }
        // A word's bits 43-52 (a tagged union's constructor, HEAP_086, or a null-cons or spare word's index)
        // are mixed in first, and the rest of the word is hashed without them, as `==` compares tags first
        // and then the untagged words.
        if (const u32 tag = wordTag(hpBits(p)); tag != 0) {
            mix(kTag);
            mix(tag);
            p = hpFromBits(hpBits(p) & ~WORD_TAG_MASK);
        }
        if (alloc::isConstant(p)) {
            if (alloc::isEmptyString(p)) { mix(kEmpty); return; }
            u64 bits;
            memcpy(&bits, &p, 8);
            mix(kConst);
            mix64(bits);
            return;
        }
        void* o = Allocator::resolveFast(p);
        if (alloc::isString(o)) { string(o, depth == 0); return; }
        if (alloc::isByteBuffer(o)) {
            // Bytes by content, as `==` compares them, whatever the form (definition v5).
            const alloc::ByteBufferView v = alloc::byteBufferView(o);
            mix(kBytes);
            mix(static_cast<u32>(v.length));
            mix(v.length == 0 ? crc32c::kEmpty : crc32c::update8(crc32c::kEmpty, v.data, v.length));
            return;
        }
        if (static_cast<Header*>(o)->tag == Tag_Tensor) {
            // A tensor by dtype, shape and elements, as `==` compares it, whatever the bounds (definition v7).
            const ElmTensor* t = static_cast<const ElmTensor*>(o);
            mix(kTensor);
            mix(t->dtype);
            mix(t->rank);
            for (u32 i = 0; i < t->rank; i++) mix64(static_cast<u64>(t->dims[i]));
            mix(tensorHashBytes(t));
            return;
        }
        Header* hdr = static_cast<Header*>(o);
        switch (hdr->tag) {
            case Tag_Int: mix(kInt); mix64(static_cast<u64>(static_cast<ElmInt*>(o)->value)); return;
            case Tag_Float: floatValue(static_cast<ElmFloat*>(o)->value); return;
            case Tag_Char: mix(kChar); mix(static_cast<ElmChar*>(o)->value); return;
            case Tag_Hashed:
                // The stored hash stands for the value, which is not walked (HEAP_089, definition v5).
                mix(kHashed);
                mix(static_cast<ElmHashed*>(o)->hash);
                return;
            default: break;
        }
        // A Json.Value form or JSON view; a Json.Encode builder cell (which never escapes `Json.wrap`) is hashed as
        // any Custom.
        if (hdr->tag == Tag_Custom && json::isJsonCtor(static_cast<Custom*>(o)->ctor) &&
            static_cast<Custom*>(o)->ctor <= json::kView) {
            jsonNode(json::nodeOfWord(hpBits(p)), depth);
            return;
        }
        if (depth >= kMaxDepth || items <= 0) return;
        switch (hdr->tag) {
            case Tag_Tuple2: {
                auto* t = static_cast<Tuple2*>(o);
                mix(kTuple);
                slot(t->a, tupleFieldKind(hdr->unboxed, 0), depth + 1);
                slot(t->b, tupleFieldKind(hdr->unboxed, 1), depth + 1);
                return;
            }
            case Tag_Tuple3: {
                auto* t = static_cast<Tuple3*>(o);
                mix(kTuple);
                slot(t->a, tupleFieldKind(hdr->unboxed, 0), depth + 1);
                slot(t->b, tupleFieldKind(hdr->unboxed, 1), depth + 1);
                slot(t->c, tupleFieldKind(hdr->unboxed, 2), depth + 1);
                return;
            }
            case Tag_Cons:
            case Tag_ConsChunk: {
                mix(kList);
                for (alloc::ListCursor c(p); !c.done() && items > 0; c.next()) {
                    items--;
                    slot(c.current(), c.currentKind(), depth + 1);
                }
                mix(kListEnd);
                return;
            }
            case Tag_Custom: {
                auto* c = static_cast<Custom*>(o);
                if (c->ctor == kCtorDictNode) {
                    mix(kDict);
                    dict(p, depth);
                    return;
                }
                if (c->ctor == CTOR_SEQDICT) {
                    mix(kSeqDict);
                    forEachSeqDictEntry(c, [this, depth](Unboxable k, u32 kk, Unboxable v, u32 vk) {
                        if (items <= 0) return false;
                        items--;
                        slot(k, kk, depth + 1);
                        slot(v, vk, depth + 1);
                        return true;
                    });
                    return;
                }
                mix(kCustom);
                mix(static_cast<u32>(c->ctor));
                for (u32 i = 0; i < hdr->size && items > 0; ++i, --items) {
                    slot(c->values[i], customSlotKind(c, i), depth + 1);
                }
                return;
            }
            case Tag_Record: {
                auto* r = static_cast<Record*>(o);
                mix(kRecord);
                for (u32 i = 0; i < hdr->size && items > 0; ++i, --items) {
                    slot(r->values[i], recordSlotKind(r, i), depth + 1);
                }
                return;
            }
            case Tag_Array: {
                auto* a = static_cast<ElmArray*>(o);
                u32 kind = hdr->unboxed & 0x3;
                mix(kArray);
                for (u32 i = 0; i < a->length && items > 0; ++i, --items) {
                    slot(a->elements[i], kind, depth + 1);
                }
                return;
            }
            default:
                // Closures and the like: `==` does not compare them by content, or not at all.
                mix(kOther);
                mix(hdr->tag);
                return;
        }
    }
};


u32 finish(const Hasher& h) { return nonZero(fmix32(h.h)); }

// Computes and stores the hash of the view `viewBits` whose slot is 0, and of every view under it, within the
// walk's bounds, whose slot is 0 too; returns the hash. A slot holds the value hash of its object's plain word
// (the view's word without bit 53, tag bits kept), as `Hash.hash` of the plain value gives it, so the fill
// walks that word. A walk that meets an empty child slot stops, the child goes on the stack and is filled
// first, and the walk is retried, so each object is filled once, from its children's stored hashes. The
// store is a relaxed atomic 32-bit store, like a String's (HEAP_088): every writer writes the same value,
// and the object may have survived a collection (the HEAP_SNAPSHOT_001 carve-out of HEAP_090).
u32 fillSlots(u64 viewBits) {
    std::vector<u64> stack{viewBits};
    u32 top = 0;
    while (!stack.empty()) {
        const u64 w = stack.back();
        void* o = Allocator::resolveFast(hpFromBits(w));
        u32 v = loadSlot(o);
        if (v == 0) {
            const size_t before = stack.size();
            Hasher hasher;
            hasher.pending = &stack;
            hasher.boxed(hpFromBits(stripView(w)), 0);
            if (stack.size() != before) continue;
            v = finish(hasher);
            __atomic_store_n(reinterpret_cast<u32*>(hashSlotPtr(o)), v, __ATOMIC_RELAXED);
        }
        stack.pop_back();
        if (stack.empty()) top = v;
    }
    return top;
}

// Returns the value hash of the heap String `s`, as `eco_hash_string` does: from its raw state, filling an
// empty slot.
u32 stringValueHash(void* s) {
    Hasher hasher;
    hasher.string(s, true);
    return finish(hasher);
}

} // namespace

uint32_t Elm::stringHashUncached(void* s) {
    return hashFromRaw(rawFromUnits(s), StringOps::length(s));
}

uint32_t Elm::stringRawUncached(void* s) { return rawFromUnits(s); }

uint32_t Elm::stringRaw(void* s) { return rawFill(s); }

bool Elm::hashCensusEnabled() { return census::enabled(); }

void Elm::hashCensusNoteBuilt(void* obj, int site, bool given, uint64_t unitsHashed) {
    census::registerPrint();
    census::SiteCounts& c = census::sites[site];
    c.built++;
    if (given) c.given++;
    c.unitsHashed += unitsHashed;
    const size_t i = census::builtIndex(obj, true);
    if (i != SIZE_MAX) {
        census::built[i].site = static_cast<uint8_t>(site);
        census::built[i].given = given;
        census::built[i].counted = false;
    }
}

const char* Elm::checkStringHashSlot(void* obj) {
    u32* slot = stringHashSlot(obj);
    if (slot == nullptr) return nullptr;
    const u32 tag = static_cast<Header*>(obj)->tag;
    // An allocation that left the slot unwritten reads as a wrong number below (with ECO_NURSERY_POISON=1,
    // 0xD8D8D8D8).
    const u32 v = __atomic_load_n(slot, __ATOMIC_RELAXED);
    if (v == 0) return nullptr;
    if (tag == Tag_LargeStringHeader && largeBodyAddr(static_cast<LargeStringHeader*>(obj)) == nullptr)
        return "a large String header without a body has a filled hash slot";
    if (v != rawFromUnits(obj))
        return "a String's hash slot holds a number that is not the raw CRC32C of its units";
    return nullptr;
}

extern "C" int64_t eco_hash_value(HPtr value) {
    const HPointer p = value.toHPointer();
    // A Hashed is its stored hash (HEAP_089): `Hash.hash (Hash.hashed x) == Hash.hash x`.
    if (isViewBits(hpBits(p))) return static_cast<int64_t>(viewHash(p));
    if (!alloc::isConstant(p) && wordTag(hpBits(p)) == 0) {
        void* o = Allocator::resolveFast(p);
        if (static_cast<Header*>(o)->tag == Tag_Hashed) return static_cast<int64_t>(static_cast<ElmHashed*>(o)->hash);
    }
    Hasher hasher;
    hasher.boxed(p, 0);
    return static_cast<int64_t>(finish(hasher));
}

uint32_t Elm::hashedViewHash(uint64_t viewBits) {
    return viewHash(hpFromBits(viewBits));
}

extern "C" int64_t eco_hashed_view_hash(HPtr value) {
    return static_cast<int64_t>(viewHash(value.toHPointer()));
}

extern "C" int64_t eco_hash_string(HPtr value) {
    Hasher hasher;
    HPointer p = value.toHPointer();
    if (alloc::isConstant(p)) {
        hasher.boxed(p, 0); // the Empty constant
    } else {
        hasher.string(Allocator::resolveFast(p), true);
    }
    return static_cast<int64_t>(finish(hasher));
}

extern "C" int64_t eco_hash_i64(int64_t value) {
    Hasher hasher;
    Unboxable s;
    s.i = value;
    hasher.slot(s, 1, 0);
    return static_cast<int64_t>(finish(hasher));
}

extern "C" int64_t eco_hash_f64(double value) {
    Hasher hasher;
    hasher.floatValue(value);
    return static_cast<int64_t>(finish(hasher));
}

extern "C" int64_t eco_hash_char(int32_t value) {
    Hasher hasher;
    Unboxable s;
    s.c = static_cast<u32>(value);
    hasher.slot(s, 3, 0);
    return static_cast<int64_t>(finish(hasher));
}

extern "C" int64_t eco_hash_mix_string(int64_t h, HPtr value) {
    Hasher hasher;
    hasher.h = static_cast<u32>(h);
    HPointer p = value.toHPointer();
    if (alloc::isConstant(p)) {
        hasher.boxed(p, 0); // the Empty constant: mix(kEmpty)
    } else {
        hasher.string(Allocator::resolveFast(p));
    }
    return static_cast<int64_t>(hasher.h);
}

extern "C" int64_t eco_hash_walk(int64_t h, int64_t items, HPtr value, int64_t depth) {
    Hasher hasher;
    hasher.h = static_cast<u32>(h);
    hasher.items = static_cast<int>(items);
    hasher.boxed(value.toHPointer(), static_cast<int>(depth));
    return (static_cast<int64_t>(hasher.items) << 32) | static_cast<int64_t>(hasher.h);
}
