//===- ValueHash.cpp - The hash of any Elm value --------------------------===//
//
// The walk is `Hasher`. It must mix in the same numbers for any two values that `==` (elm/core's `Utils.equal`) finds
// equal, so it follows what `==` compares and ignores what `==` ignores:
//   - an Int, Float or Char counts by its value, whether it is raw in a slot or boxed, and -0 counts as 0;
//   - a String counts as one word made from its raw state and length, whatever its form, and an empty String object as
//     the Empty constant;
//   - Bytes count by their contents, whatever their form, and the empty Bytes is the Empty constant;
//   - a list counts by its elements, whatever mix of cells and chunks holds them;
//   - a Dict counts by its entries in key order, not by the shape of its tree;
//   - a SeqDict counts by its entries in insertion order;
//   - a `Hashed` inside another value counts by its stored hash alone;
//   - a `Json.Value` counts as the JSON it stands for: a Float equal to an Int as that Int, an array by its elements,
//     and an object by its members in any order;
//   - a tensor counts by its element type, shape and elements, with -0 as 0.
//
// The limits count things that equal values have in common, such as elements and entries, never cells or tree nodes.
// They therefore cut two equal values off at the same place. A constructor or record field also uses an item, but a
// tuple field does not. A JSON object uses one item for each member it counts, and each member is hashed with a small
// budget of its own.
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


/// The constructor tag of a Dict node, `Dict.RBNode_elm_builtin`. It must equal `CTOR_DICT_RBNODE` in elm-kernel's
/// `Utils.cpp`.
constexpr u16 kCtorDictNode = 0xFFFF;

/// The depth from which the walk no longer enters a structure. The value hashed is at depth 0.
///
/// The compiler repeats this and `kMaxItems` where it generates the hash of a tuple or record, and so does the JVM
/// runtime.
constexpr int kMaxDepth = 16;
/// The number of items the walk of a whole value starts with. Structures are no longer entered once none are left.
constexpr int kMaxItems = 256;


/// The numbers mixed in to tell kinds of value apart, so that a Char and a String of one unit differ. Most go before
/// the contents of a value. `kListEnd` follows the elements of a list, `kEmpty` stands alone for the Empty constant
/// and an empty String, and `kTag` goes before the constructor tag held in a word.
///
/// The JVM runtime repeats these numbers, and compiled code some of them, so they must not be changed here alone.
enum Marker : u32 {
    kInt = 1, kFloat, kChar, kString, kEmpty, kConst, kTuple, kList, kListEnd, kCustom, kRecord,
    kArray, kDict, kSeqDict, kOther, kTag,
    kBytes = 17, kHashed = 18,
    kJsonArray = 19, kJsonObject = 20,
    kTensor = 21
};

/// The most members a JSON object may have for their hashes to count. All objects with more mix in the same two
/// numbers, since counting stops at one more than this.
constexpr u32 kJsonObjectMembersHashed = 32;
/// The number of items for the key and value of one JSON object member. It is fixed so that the hash of a member does
/// not depend on the members before it.
constexpr int kJsonMemberItems = 8;

/// Returns `h` with its bits scrambled by the finalizer of MurmurHash3.
u32 fmix32(u32 h) {
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

/// Returns `h`, or 1 if it is 0, since 0 as a hash means "not computed".
u32 nonZero(u32 h) { return h == 0 ? 1u : h; }

/// Returns the String hash, the word a String adds to a walk, of a String of `n` units with raw state `raw`.
u32 hashFromRaw(u32 raw, i64 n) { return nonZero(fmix32(raw ^ static_cast<u32>(n))); }

/// Returns the value hash of the String object `s`, as `eco_hash_string` does, filling an empty hash slot.
u32 stringValueHash(void* s);

/// Returns the value hash for the `Hashed` view `viewBits` of a `Custom` or `Record`, computing it if the object's slot
/// is empty.
///
/// Every hash it computes is stored in its object's slot. A view inside the value whose slot is empty is filled too,
/// if the walk reaches it within its limits.
u32 fillSlots(u64 viewBits);

/// Returns the value hash stored in the hash slot of `o`, a `Custom` or `Record` that has one, or 0 if it is not
/// computed.
u32 loadSlot(void* o) { return __atomic_load_n(reinterpret_cast<u32*>(hashSlotPtr(o)), __ATOMIC_RELAXED); }

/// Returns the stored hash of the `Hashed` view `p`, as `hashedViewHash` does.
u32 viewHash(HPointer p) {
    void* o = Allocator::resolveFast(p);
    if (hasHashSlot(static_cast<Header*>(o))) {
        const u32 v = loadSlot(o);
        return v != 0 ? v : fillSlots(hpBits(p));
    }
    assert(alloc::isString(o) && stringHashSlot(o) && "a Hashed view refers to an object without a hash slot");
    return stringValueHash(o);
}

/// Returns the raw state of the String `s`, computed from its units. Reads and writes no slot.
u32 rawFromUnits(void* s) {
    u32 c = crc32c::kEmpty;
    StringOps::forEachSegmentEx(
        s,
        [&](const u16* p, u32 len) { c = crc32c::update16(c, p, len); },
        [&](const u8* p, u32 len) { c = crc32c::update8(c, p, len); });
    return c;
}

/// Returns the raw state of the non-empty String `s` as `stringRaw` does, filling empty slots.
///
/// The recursion into a rope's children is no deeper than `kRopeHeightMax`. A rope whose recorded height is that may be
/// higher, so it is read from its units, which `forEachSegmentEx` visits without recursion.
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

// ===== String hash census =====
//
// The census shows what computing String hashes costs and what storing them saves. It has two parts.
//
// The first part counts the non-empty Strings that a walk mixes in, and their lengths, by the String's form, its
// length, where it lives, and whether it is the value being hashed or lies inside it. It also counts those answered
// by a filled hash slot, and those at an address already hashed since the last minor collection. A String read only
// to compute the raw state of another, or read as JSON text with no String object, is not counted. A String that a
// `Hashed` view refers to directly counts as the value being hashed, even when the view lies inside another value.
//
// The second part counts the Strings built with a hash slot in one of the ways `BuildSite` lists, and how many of
// them were hashed before the next minor collection.
//
// Both use a table of addresses, which holds for one *epoch*, the time between two minor collections, because a
// collection moves objects. The first use after a collection empties the table. A table takes no new address once it is
// half full, so the counts of repeated and later hashes are lower bounds.

namespace census {

/// A number of hashes and the total length, in units, of the Strings hashed. The length counts also when a hash slot
/// made reading the units unnecessary.
struct Counts {
    uint64_t calls = 0;
    uint64_t units = 0;
};

/// The row labels for `byForm`, in the order of the numbers `formOf` returns.
const char* const kForms[] = {"flat UTF-16", "UTF-8 leaf", "slice", "rope", "large", "UTF-8 view", "other"};
/// The row labels for `byLength`, the ranges of lengths in units that `note` sorts Strings into.
const char* const kLengths[] = {"< 32", "32-255", "256-4095", ">= 4096"};
/// The row labels for `byAge`. "old generation" is every String outside the nursery and permanent space.
const char* const kAges[] = {"nursery, age 0", "nursery, survived", "old generation", "permanent"};

/// The counts of the first part, one for each printed row. `topLevel` and `nested` divide the hashes between them;
/// `repeated` and `cached` count some of the same hashes again.
Counts byForm[7], byLength[4], byAge[4], topLevel, nested, repeated, cached;
/// The addresses of the Strings hashed in this epoch: an open-addressing table, whose empty places are null. The
/// addresses are only compared, never followed.
std::vector<const void*> seen;
/// The number of addresses in `seen`.
size_t seenCount = 0;
/// The nursery's count of minor collections when `seen` was last emptied.
uint64_t epoch = ~0ULL;

/// The row labels for `sites`, in the order of `BuildSite`.
const char* const kSites[] = {"append", "concat", "join", "rope", "cons", "propagate"};
/// The counts for one `BuildSite`: the Strings built, those given their raw state when built, the units read to do so,
/// and how many of all those built, and of those given it, were hashed before the next minor collection.
struct SiteCounts {
    uint64_t built = 0, given = 0, unitsHashed = 0, hashedLater = 0, hashedLaterGiven = 0;
};
/// The counts of the second part, indexed by `BuildSite`.
SiteCounts sites[Elm::kBuildSiteCount];
/// A String in the table `built`. `obj` is its address, null in an empty place and never followed. `counted` says that
/// a hash of it has been counted already.
struct Built {
    const void* obj;
    uint8_t site;
    bool given;
    bool counted;
};
/// The Strings built in this epoch: an open-addressing table keyed by address.
std::vector<Built> built;
/// The number of Strings in `built`.
size_t builtCount = 0;
/// The nursery's count of minor collections when `built` was last emptied.
uint64_t builtEpoch = ~0ULL;

/// Returns the index in `built` of the String at `s`, or `SIZE_MAX` if it is not there. With `insert` it is added if
/// absent, with only `obj` set, and `SIZE_MAX` then means that the table is half full.
///
/// Empties the table first if there has been a minor collection since the last call.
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

/// Returns whether the census is on, as `hashCensusEnabled` does.
bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("ECO_HASH_CENSUS");
        return v != nullptr && std::string(v) == "1";
    }();
    return on;
}

/// Adds to `c` one hash of a String of `units` units.
void add(Counts& c, uint64_t units) {
    c.calls++;
    c.units += units;
}

/// Prints the census to stderr. Build sites with nothing built are left out.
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

/// Returns the index in `kForms` of the form of the String `s`.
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

/// Returns whether the String at `s` has been hashed since the last minor collection, and records it if not. Once the
/// table is half full it returns false for every String.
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

/// Arranges, on the first call only, for the census to be printed at exit.
void registerPrint() {
    static bool registered = false;
    if (!registered) {
        registered = true;
        std::atexit(print);
    }
}

/// Counts a hash of the non-empty String `s`, which has `n` units. `top` says that it is the value being hashed, not
/// part of one.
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

/// Counts a hash of a String of `n` units whose raw state was in its hash slot. `note` counts the same hash too.
void noteCached(int64_t n) { add(cached, static_cast<uint64_t>(n)); }

} // namespace census

/// Returns the CRC32C state that follows `c` once the byte `b` has been added. One byte is less than the unit that
/// `crc32c::update16` takes.
u32 tensorCrcTailByte(u32 c, u8 b) {
    c ^= b;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1u) ? 0x82F63B78u : 0u);
    return c;
}

/// Returns the CRC32C state that follows `c` once the `n` bytes at `p` have been added, each once.
///
/// `crc32c::update8` would not do, because it counts each byte as a 16-bit unit. Pairs of bytes go through
/// `crc32c::update16`, which takes the low byte first and so gives the same state as the bytes one by one.
u32 tensorCrcBytes(u32 c, const u8* p, size_t n) {
    if (n >= 2) {
        // `update16` needs `u16` alignment, so bytes at an odd address are copied first.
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

/// Returns the CRC32C state, started from `crc32c::kEmpty`, of the element bytes of `t`, with each F64 or F32 element
/// equal to -0 taken as +0. Padding after the last element is not read.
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

/// One walk over a value: its running state and the items it has left.
///
/// Make one, call the functions for the value to be hashed, and pass it to `finish`, or read `h` and `items` to
/// continue the walk elsewhere. Nothing here allocates on the Elm heap, so the raw addresses its functions use stay
/// good.
struct Hasher {
    /// The running FNV-1a state, which starts at the FNV offset basis.
    u32 h = 2166136261u;
    /// The items left. It can fall below 0, and no structure is entered when it is not above 0.
    int items = kMaxItems;
    /// Where to put the words of `Hashed` views of a `Custom` or `Record` whose hash slot is empty, or null to fill
    /// such slots by a nested walk.
    ///
    /// Only `fillSlots` sets it, so that a deep structure of views is not filled by deep recursion. After a view has
    /// been put here the state is meaningless and the walk must be done again. The vector is not owned. The walkers
    /// that `jsonNode` makes for object members do not get it.
    std::vector<u64>* pending = nullptr;

    /// Mixes the 32-bit number `x` into the state: one FNV-1a step, taking in a whole word instead of a byte.
    void mix(u32 x) { h = (h ^ x) * 16777619u; }
    /// Mixes in `x` in two steps, its low half first.
    void mix64(u64 x) { mix(static_cast<u32>(x)); mix(static_cast<u32>(x >> 32)); }

    /// Mixes in the slot `s` of kind `kind` (0 a heap word, 1 Int, 2 Float, 3 Char), whose value is at depth `depth`.
    void slot(Unboxable s, u32 kind, int depth) {
        switch (kind) {
            case 1: mix(kInt); mix64(static_cast<u64>(s.i)); return;
            case 2: floatValue(s.f); return;
            case 3: mix(kChar); mix(s.c); return;
            default: boxed(s.p, depth); return;
        }
    }

    /// Mixes in the Float `f` by its bits, with -0 taken as 0.
    void floatValue(f64 f) {
        mix(kFloat);
        if (f == 0.0) f = 0.0; // -0.0 == 0.0
        u64 bits;
        memcpy(&bits, &f, 8);
        mix64(bits);
    }

    /// Mixes in the String object `s`: the Empty marker if its length is 0, and otherwise its String hash. `top` says
    /// that it is the value being hashed, not part of one, and only the census uses it.
    ///
    /// An empty hash slot is filled. The object may have survived a collection, or lie in permanent space. The store is
    /// still safe, because the number depends only on the units: if a collector's copy of the object, made at the same
    /// time, misses it, the number is computed again.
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

    /// Mixes in the entries of the Dict tree at `p` in key order, each key and then its value at depth `depth + 1`,
    /// while items are left. Each entry takes one item.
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

    /// Mixes in the JSON node `n`, at depth `depth`, so that JSON values that `==` finds equal give the same numbers. A
    /// node of a plain `Json.Value` and one of a typed value read as JSON are treated alike.
    ///
    /// - A number that is an integer in the range of an Int is mixed in as that Int, and any other as a Float.
    /// - A string is mixed in as a String with the same units.
    /// - An array gives its elements in order, each taking one item.
    /// - An object gives the number of its members, counted no further than `kJsonObjectMembersHashed` + 1. If there
    ///   are not more members than that constant, it also gives the sum of one hash per member, which does not depend
    ///   on their order. It takes one item for each member counted, after they have been hashed.
    ///
    /// Arrays and objects add nothing when the depth or item limit has been reached.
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

    /// Mixes in the value of the heap word `p`, which is at depth `depth`.
    ///
    /// Constants, Strings, Bytes, tensors, boxed primitives, JSON scalars and `Hashed` values are mixed in whatever the
    /// limits. Any other object adds nothing of its own when `depth` is `kMaxDepth` or more or no items are left; the
    /// constructor tag in its word is mixed in all the same. A `Custom` or `Record` that is not viewed is walked even
    /// if it has a filled hash slot.
    void boxed(HPointer p, int depth) {
        // The view bit is tested before the word's constructor tag, which belongs to the value viewed.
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
        // Bits 43-52 of the word: the constructor of a tagged union, or the index of a null-cons or spare word. `==`
        // compares them first and then the words without them.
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
            const alloc::ByteBufferView v = alloc::byteBufferView(o);
            mix(kBytes);
            mix(static_cast<u32>(v.length));
            mix(v.length == 0 ? crc32c::kEmpty : crc32c::update8(crc32c::kEmpty, v.data, v.length));
            return;
        }
        if (static_cast<Header*>(o)->tag == Tag_Tensor) {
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
                // The stored hash stands for the value, which is not walked.
                mix(kHashed);
                mix(static_cast<ElmHashed*>(o)->hash);
                return;
            default: break;
        }
        // The constructors above `kView` are those of unfinished `Json.Encode` builders, which are hashed as any other
        // `Custom` is.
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
                // Closures and other objects whose contents are not looked at.
                mix(kOther);
                mix(hdr->tag);
                return;
        }
    }
};


/// Returns the value hash that the walk `h` ends in.
u32 finish(const Hasher& h) { return nonZero(fmix32(h.h)); }

// The slot holds the hash of the plain value, so the walk starts from the view's word without its view bit; the
// constructor tag stays. A walk that meets a view of a `Custom` or `Record` with an empty slot, outside any JSON
// object, puts it on the stack and is thrown away. The view is filled first, and the walk is then done again, so each
// object's hash is computed from the stored hashes of the views in it.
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
    // A slot that was never written is found below, as a wrong number, unless it happens to read as 0.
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
