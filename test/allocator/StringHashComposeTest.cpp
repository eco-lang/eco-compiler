//===- StringHashComposeTest.cpp - Tests of String hashes composed from parts ---===//
//
// The hash of a String is computed from its raw state, the CRC32C state of its UTF-16 units (`Crc32c.hpp`). The raw
// state of a String built from parts can be composed from the raw states of the parts, without reading their units. If
// a state were composed wrongly, two equal Strings could have different hashes. They could also be found unequal,
// because `StringOps::equal` takes two long Strings of the same length whose states differ to be different.
//
// A String may have a hash slot, which holds its raw state, or 0 if that is not known. A String of at least
// `kStringHashSlotMinUnits` units has one, and is called long here. A flat String below that length, called short, has
// none here. `StringOps::BuildHashConfig` sets which new Strings are given a state when they are built.
//
// The tests compare raw states with those of a CRC32C written here bit by bit. The Strings are fixed. Nearly all are
// made of lower-case ASCII letters, or of CJK ideographs where the text must not be ASCII. `Pool` keeps them rooted.
// `expectSlot` checks that a slot holds the right state, or is 0, and that `checkStringHashSlot`, the check that
// `ECO_HEAP_VALIDATE` builds make, finds nothing wrong.
//
// What the tests establish:
//
// - `update16`, `update8` and their portable forms agree with the bit-by-bit CRC32C for each length from 0 to 700 units
//   and six greater ones, at eight offsets into a buffer, from the empty state and from random ones. `combine` and
//   `combinePortable` give the state of the whole for a grid of splits in two, and `combine` does so for a run cut at
//   random into up to 61 pieces and joined in three orders.
// - For eight Strings, among them flat, sliced, large and rope Strings, the raw state is the CRC32C of the units, and
//   `eco_hash_string` gives the hash worked out by a formula written in the test.
// - Hashing a rope of two long flat Strings fills its slot and theirs. With the default configuration, a new rope of
//   two long hashed Strings, or of a long hashed String and a short one, has its slot filled when it is built.
// - `append` fills or leaves empty the slot of its result as four settings of the configuration require. With the
//   default configuration the calls of `concat`, `join` and `cons` here fill it. When `append` makes a rope of two long
//   flat Strings, the slot is left empty if neither is hashed, and filled if both are.
// - `flattenToLeaf` copies the state of a long hashed slice to the flat String it makes, unless `propagate` is off.
//
// Among what is not tested: the other operations that build Strings, such as `repeat`, `reverse` and the case mappings;
// `concat`, `join` and `cons` with a configuration other than the default; short Strings that have a slot because their
// header is flagged; and whether a slot keeps its state through a collection, since no test asks for one. On a machine
// where `crc32c::hardware()` is false, `update16`, `update8` and `combine` are themselves the portable code, so the
// hardware code is not tested, and nothing reports that.
//
//===----------------------------------------------------------------------===//

#include "StringHashComposeTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Crc32c.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "TestHelpers.hpp"
#include <algorithm>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The length in units from which every String has a hash slot.
constexpr u32 T = kStringHashSlotMinUnits;

/// Up to `kMax` heap words that are roots from the construction of the pool to its destruction.
///
/// A test keeps its Strings here and refers to them by index, because a collection may move them. The calling thread
/// must have a heap when the pool is made, and must not get a new one, as `initAllocator` gives it, while the pool
/// lives. The destructor also pops whatever else was pushed on the thread's root stacks after the pool was made. A pool
/// cannot be copied, because the collector holds the address of `slot`.
struct Pool {
    /// The number of words a pool can hold, more than any test here uses.
    static constexpr unsigned kMax = 64;
    HPointer slot[kMax];  ///< The words. Those not yet used are the Empty constant.
    unsigned used = 0;
    EcoRootMark mark;     ///< Where the root stacks stood before the pool was pushed.
    /// Makes an empty pool and roots all its words.
    Pool() {
        for (auto& s : slot) s = alloc::emptyString();
        mark = ecoRootMark();
        ecoRootRangePush(slot, kMax, ~0ULL);
    }
    ~Pool() { ecoRootRelease(mark); }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    /// Stores `h` in the next free word and returns its index. Fails the test if the pool is full.
    unsigned put(HPointer h) {
        if (used >= kMax) TEST_FAIL("Pool full");
        slot[used] = h;
        return used++;
    }
    /// Returns the address of the object that word `i` refers to, which is valid until the next GC point. The word must
    /// not be an embedded constant.
    void* obj(unsigned i) { return Allocator::instance().resolve(slot[i]); }
};

/// A copy of the process-wide `StringOps::buildHashConfig()`, taken at construction and written back at destruction, so
/// that a test that changes the configuration does not affect later tests, even if it fails.
struct ConfigGuard {
    StringOps::BuildHashConfig saved = StringOps::buildHashConfig();
    ~ConfigGuard() { StringOps::buildHashConfig() = saved; }
};

/// Returns the CRC32C state that follows the state `c` once the `n` units at `units` have been added, each as two
/// bytes, low byte first. It works bit by bit, with no final inversion, and shares no code with `crc32c`.
u32 refCrc(u32 c, const u16* units, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        for (u32 byte : {static_cast<u32>(units[i] & 0xFF), static_cast<u32>(units[i] >> 8)}) {
            c ^= byte;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0x82F63B78u & (0u - (c & 1)));
        }
    }
    return c;
}
/// Returns the raw state of the String `s` by `refCrc`, from a copy of its units. It does not read the slot.
u32 refRaw(void* s) {
    std::u16string u = StringOps::toStdU16String(s);
    return refCrc(crc32c::kEmpty, reinterpret_cast<const u16*>(u.data()), u.size());
}

/// Returns `n` lower-case ASCII letters in a repeating pattern of 26, which starts at a place that `seed` decides.
std::string text(size_t n, char seed) {
    std::string s(n, 'a');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (i * 7 + seed) % 26);
    return s;
}
/// Returns the ASCII text `s` as UTF-16 units.
std::u16string wide(const std::string& s) { return std::u16string(s.begin(), s.end()); }
/// Returns `n` units from U+4E00 to U+59B7, none of them ASCII, in a pattern that `seed` shifts.
std::u16string nonAscii(size_t n, int seed) {
    std::u16string w(n, u'a');
    for (size_t i = 0; i < n; ++i) w[i] = static_cast<char16_t>(0x4E00 + (i * 13 + seed) % 3000);
    return w;
}
/// Returns a new String of the ASCII text `s`, which is a UTF-8 leaf unless it is so long that `makeUtf8LeafFromBytes`
/// makes a large UTF-16 String. `s` must have at least two characters. The result is not rooted. A GC point.
HPointer utf8(const std::string& s) {
    return StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()), static_cast<u32>(s.size()));
}
/// Returns a new UTF-16 String of the units `w`, a leaf or a large String depending on its size. `w` must not be empty.
/// The result is not rooted. A GC point.
HPointer utf16(const std::u16string& w) { return alloc::allocString(reinterpret_cast<const u16*>(w.data()), w.size()); }
/// Returns the address of the object that `h` refers to, which is valid until the next GC point.
void* res(HPointer h) { return Allocator::instance().resolve(h); }

/// Fails the test, with a message that starts with `what`, unless the String `o` has a hash slot that holds its raw
/// state if `filled` is true, or 0 if it is false, and `checkStringHashSlot` finds nothing wrong.
void expectSlot(void* o, bool filled, const std::string& what) {
    u32* slot = stringHashSlot(o);
    if (!slot) TEST_FAIL(what + ": no slot");
    const u32 v = loadStringHashSlot(o);
    if (filled && v != refRaw(o)) TEST_FAIL(what + ": slot is not the raw CRC32C of its units");
    if (!filled && v != 0) TEST_FAIL(what + ": slot filled, expected 0");
    if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(what + ": " + bad);
}

// ---- The CRC32C functions and the hash of each String form

/// Checks `update16`, `update8` and their portable forms against `refCrc`, and `combine` against `update16`.
///
/// The units for `update16` are random. Those for `update8` are random bytes below 0x80. The even offsets start from a
/// random state and the odd ones from `kEmpty`. The splits in two have a first piece of up to 294 units, in steps of 7,
/// and a second of up to 1495, in steps of 13, and are joined by `combinePortable` too. The run of many pieces is 20000
/// units, cut in 20 random ways and joined from the left, from the right and in pairs as a tree. Pieces may be empty.
/// The expected state of a joined run is that of `update16` over the whole of it. The random numbers are the same each
/// time the test runs.
void test_crc_module_matches_reference() { G1SyntheticHeapScope g1Synthetic;
    std::mt19937_64 rng(7);
    std::vector<u16> u16s(70000 + 16);
    for (auto& u : u16s) u = static_cast<u16>(rng());
    std::vector<u8> u8s(70000 + 16);
    for (auto& b : u8s) b = static_cast<u8>(rng() & 0x7F);
    std::vector<size_t> lens;
    for (size_t n = 0; n <= 700; ++n) lens.push_back(n);
    for (size_t n : {1023, 1024, 1025, 4099, 65536, 65539}) lens.push_back(n);
    for (size_t n : lens) {
        for (size_t off = 0; off < 8; ++off) {
            const u32 st = (off & 1) ? crc32c::kEmpty : static_cast<u32>(rng());
            const u16* p = u16s.data() + off;
            const u32 want = refCrc(st, p, n);
            if (crc32c::update16(st, p, n) != want || crc32c::update16Portable(st, p, n) != want)
                TEST_FAIL("update16 n=" + std::to_string(n) + " off=" + std::to_string(off));
            const u8* q = u8s.data() + off;
            std::vector<u16> w(q, q + n);
            const u32 want8 = refCrc(st, w.data(), n);
            if (crc32c::update8(st, q, n) != want8 || crc32c::update8Portable(st, q, n) != want8)
                TEST_FAIL("update8 n=" + std::to_string(n) + " off=" + std::to_string(off));
        }
    }
    const u16* p = u16s.data();
    for (size_t na = 0; na < 300; na += 7) {
        for (size_t nb = 0; nb < 1500; nb += 13) {
            const u32 ra = crc32c::update16(crc32c::kEmpty, p, na), rb = crc32c::update16(crc32c::kEmpty, p + na, nb);
            const u32 rab = crc32c::update16(crc32c::kEmpty, p, na + nb);
            if (crc32c::combine(ra, rb, nb) != rab || crc32c::combinePortable(ra, rb, nb) != rab)
                TEST_FAIL("combine na=" + std::to_string(na) + " nb=" + std::to_string(nb));
        }
    }
    const size_t total = 20000;
    const u32 whole = crc32c::update16(crc32c::kEmpty, p, total);
    for (int trial = 0; trial < 20; ++trial) {
        std::vector<size_t> cuts = {0, total};
        const size_t k = 2 + rng() % 60;
        for (size_t i = 0; i + 1 < k; ++i) cuts.push_back(rng() % (total + 1));
        std::sort(cuts.begin(), cuts.end());
        std::vector<std::pair<u32, size_t>> pieces;
        for (size_t i = 0; i + 1 < cuts.size(); ++i)
            pieces.push_back({crc32c::update16(crc32c::kEmpty, p + cuts[i], cuts[i + 1] - cuts[i]), cuts[i + 1] - cuts[i]});
        u32 left = crc32c::kEmpty;
        for (auto& pc : pieces) left = crc32c::combine(left, pc.first, pc.second);
        u32 right = crc32c::kEmpty;
        size_t rlen = 0;
        for (size_t i = pieces.size(); i-- > 0;) {
            right = crc32c::combine(pieces[i].first, right, rlen);
            rlen += pieces[i].second;
        }
        std::vector<std::pair<u32, size_t>> lvl = pieces;
        while (lvl.size() > 1) {
            std::vector<std::pair<u32, size_t>> nx;
            for (size_t i = 0; i + 1 < lvl.size(); i += 2)
                nx.push_back({crc32c::combine(lvl[i].first, lvl[i + 1].first, lvl[i + 1].second),
                              lvl[i].second + lvl[i + 1].second});
            if (lvl.size() % 2) nx.push_back(lvl.back());
            lvl = nx;
        }
        if (left != whole || right != whole || lvl[0].first != whole)
            TEST_FAIL("many-piece join, trial " + std::to_string(trial));
    }
}

/// Checks, for eight Strings, that `stringRawUncached` gives the CRC32C of the units, that `eco_hash_string` gives the
/// hash computed here from that state and the length, and that the slot, if there is one, then holds the state.
///
/// The Strings are UTF-16 leaves of ASCII and of other text, UTF-8 leaves with and without a slot, a slice, a UTF-8
/// view, a rope and a large String. The test does not check that each has the form meant.
void test_forms_follow_definition_v4() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    const std::string s = text(300, 1);
    std::vector<unsigned> ids;
    ids.push_back(p.put(utf16(wide(s))));
    ids.push_back(p.put(utf8(s)));
    ids.push_back(p.put(utf16(nonAscii(300, 2))));
    ids.push_back(p.put(StringOps::slice(p.obj(ids[0]), 3, 250)));
    ids.push_back(p.put(StringOps::slice(p.obj(ids[1]), 3, 250)));
    ids.push_back(p.put(StringOps::makeRope(p.slot[ids[0]], p.slot[ids[2]])));
    ids.push_back(p.put(utf16(wide(text(Allocator::instance().getLargeObjectThreshold(), 3)))));
    ids.push_back(p.put(utf8(text(10, 4))));
    for (unsigned i : ids) {
        void* o = p.obj(i);
        const u32 raw = refRaw(o);
        if (stringRawUncached(o) != raw) TEST_FAIL("stringRawUncached differs from CRC32C, form " + std::to_string(i));
        const u32 n = static_cast<Header*>(o)->size;
        // The definition is written out here, so that the test does not rely on the code it checks. `sh` is the raw
        // state and the length, scrambled, and `h` is the value hash made from it.
        u32 sh = (raw ^ n);
        sh ^= sh >> 16; sh *= 0x85ebca6bu; sh ^= sh >> 13; sh *= 0xc2b2ae35u; sh ^= sh >> 16;
        if (sh == 0) sh = 1;
        u32 h = 2166136261u;
        h = (h ^ 4u) * 16777619u;  // kString
        h = (h ^ sh) * 16777619u;
        h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
        if (h == 0) h = 1;
        if (static_cast<u32>(eco_hash_string(HPtr::fromHPointer(p.slot[i]))) != h)
            TEST_FAIL("eco_hash_string is not definition v4, form " + std::to_string(i));
        if (stringHashSlot(o)) expectSlot(o, true, "after hashing, form " + std::to_string(i));
    }
}

// ---- Ropes

/// Checks that a rope of two long unhashed flat Strings is built with its slot 0, and that hashing it fills its slot
/// and theirs. Checks also that a rope is given its state when it is built from two long hashed flat Strings, from a
/// hashed rope and a long hashed flat String, or from a long hashed String and a short one.
void test_rope_hash_fills_children() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    unsigned a = p.put(utf16(nonAscii(300, 5)));
    unsigned b = p.put(utf8(text(400, 6)));
    unsigned r = p.put(StringOps::makeRope(p.slot[a], p.slot[b]));
    expectSlot(p.obj(r), false, "a rope of two unhashed long children");
    eco_hash_string(HPtr::fromHPointer(p.slot[r]));
    expectSlot(p.obj(r), true, "the rope after hashing");
    expectSlot(p.obj(a), true, "the rope's left child after hashing the rope");
    expectSlot(p.obj(b), true, "the rope's right child after hashing the rope");
    unsigned c = p.put(utf8(text(500, 7)));
    eco_hash_string(HPtr::fromHPointer(p.slot[c]));
    unsigned r2 = p.put(StringOps::makeRope(p.slot[a], p.slot[c]));
    expectSlot(p.obj(r2), true, "a rope of two hashed children");
    unsigned r3 = p.put(StringOps::makeRope(p.slot[r], p.slot[c]));
    expectSlot(p.obj(r3), true, "a rope of a hashed rope and a hashed String");
    // The short child has no slot, so building the rope has to read its units.
    unsigned sh = p.put(utf8(text(5, 8)));
    unsigned r4 = p.put(StringOps::makeRope(p.slot[c], p.slot[sh]));
    expectSlot(p.obj(r4), true, "a rope of a hashed String and a short one");
}

// ---- Operations that build a String from parts

/// Checks the slots of the results of `append`, `concat`, `join` and `cons`, and in some cases those of the parts.
///
/// `append` runs with the default configuration, with the hashing of long parts not allowed (`hashUnknown` off), with
/// no budget for short parts as well, and with composition off. The others run with the default only. `concat` and
/// `join` get long, short and empty parts, all UTF-8 or some of them UTF-16. The form of the result is checked for
/// three of the `append` calls, one each for UTF-16, UTF-8 and a rope, and for no `concat` or `join`.
void test_compose_at_build_sites() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    ConfigGuard guard;
    auto& hc = StringOps::buildHashConfig();
    hc = StringOps::BuildHashConfig{};
    Pool p;

    // `a8` is long and not hashed yet, so `append` has to hash it, and stores the state in its slot too.
    unsigned a8 = p.put(utf8(text(300, 1)));
    unsigned s8 = p.put(utf8(text(10, 2)));
    unsigned r = p.put(StringOps::append(p.obj(a8), p.obj(s8)));
    expectSlot(p.obj(r), true, "append UTF-8 ++ UTF-8");
    expectSlot(p.obj(a8), true, "append's long part after the build");
    unsigned a16 = p.put(utf16(nonAscii(200, 3)));
    r = p.put(StringOps::append(p.obj(a16), p.obj(s8)));
    if (static_cast<Header*>(p.obj(r))->tag != Tag_String) TEST_FAIL("precondition: UTF-16 result");
    expectSlot(p.obj(r), true, "append UTF-16 ++ UTF-8");
    // An all-ASCII result is stored as UTF-8 although one operand is UTF-16.
    unsigned w16 = p.put(utf16(wide(text(100, 4))));
    r = p.put(StringOps::append(p.obj(w16), p.obj(s8)));
    if (!StringOps::isUtf8(p.obj(r))) TEST_FAIL("precondition: re-encoded UTF-8 result");
    expectSlot(p.obj(r), true, "append UTF-16 ASCII ++ UTF-8");
    r = p.put(StringOps::append(p.obj(s8), p.obj(s8)));
    if (stringHashSlot(p.obj(r))) TEST_FAIL("a 20-unit result has a slot");

    hc.hashUnknown = false;
    unsigned b8 = p.put(utf8(text(300, 5)));
    r = p.put(StringOps::append(p.obj(b8), p.obj(s8)));
    expectSlot(p.obj(r), false, "append of an unhashed part, known parts only");
    expectSlot(p.obj(b8), false, "the unhashed part, known parts only");
    eco_hash_string(HPtr::fromHPointer(p.slot[b8]));
    r = p.put(StringOps::append(p.obj(b8), p.obj(s8)));
    expectSlot(p.obj(r), true, "append of a hashed part, known parts only");
    // `b8` is hashed by now, so it is the short part, which may no longer be read, that prevents composing.
    hc.shortBudget = 0;
    r = p.put(StringOps::append(p.obj(b8), p.obj(s8)));
    expectSlot(p.obj(r), false, "append with a short part and budget 0");
    hc = StringOps::BuildHashConfig{};
    hc.compose = false;
    r = p.put(StringOps::append(p.obj(b8), p.obj(s8)));
    expectSlot(p.obj(r), false, "append with composition off");
    hc = StringOps::BuildHashConfig{};

    // `w16` and `a16` are both UTF-16, so any result that includes `x` is built as UTF-16. With `w16` it is all ASCII,
    // and is then stored again as UTF-8.
    unsigned c8 = p.put(utf8(text(250, 9)));
    unsigned e = p.put(alloc::emptyString());
    for (bool nonAsciiPart : {false, true}) {
        unsigned x = nonAsciiPart ? a16 : w16;
        HPointer list = alloc::listFromPointers(std::vector<HPointer>{p.slot[c8], p.slot[s8], p.slot[e], p.slot[x], p.slot[s8]});
        r = p.put(StringOps::concat(list));
        expectSlot(p.obj(r), true, std::string("concat") + (nonAsciiPart ? " (UTF-16)" : " (re-encoded)"));
        unsigned sep = p.put(utf8(", "));
        list = alloc::listFromPointers(std::vector<HPointer>{p.slot[c8], p.slot[s8], p.slot[e], p.slot[x]});
        r = p.put(StringOps::join(p.obj(sep), list));
        expectSlot(p.obj(r), true, std::string("join") + (nonAsciiPart ? " (UTF-16)" : " (re-encoded)"));
        unsigned longSep = p.put(utf8(text(40, 11)));
        list = alloc::listFromPointers(std::vector<HPointer>{p.slot[s8], p.slot[e], p.slot[s8]});
        r = p.put(StringOps::join(p.obj(longSep), list));
        expectSlot(p.obj(r), true, "join with a long separator");
    }
    HPointer allUtf8 = alloc::listFromPointers(std::vector<HPointer>{p.slot[c8], p.slot[s8], p.slot[c8]});
    r = p.put(StringOps::concat(allUtf8));
    expectSlot(p.obj(r), true, "concat of UTF-8 parts");

    r = p.put(StringOps::cons('x', p.obj(c8)));
    expectSlot(p.obj(r), true, "cons ASCII");
    r = p.put(StringOps::cons(0x1F600, p.obj(c8)));
    expectSlot(p.obj(r), true, "cons non-ASCII");

    // The two sides together are longer than `string_flatten_limit`, so `append` makes a rope. Neither side is a
    // rope, so `makeRope` makes it directly, and that never hashes a long side, whatever `hashUnknown` says.
    const size_t half = Allocator::instance().getConfig().string_flatten_limit / 2 + 10;
    unsigned big1 = p.put(utf8(text(half, 12)));
    unsigned big2 = p.put(utf16(nonAscii(half, 13)));
    r = p.put(StringOps::append(p.obj(big1), p.obj(big2)));
    if (static_cast<Header*>(p.obj(r))->tag != Tag_StringRope) TEST_FAIL("precondition: a rope");
    expectSlot(p.obj(r), false, "append rope of unhashed sides");
    eco_hash_string(HPtr::fromHPointer(p.slot[big1]));
    eco_hash_string(HPtr::fromHPointer(p.slot[big2]));
    r = p.put(StringOps::append(p.obj(big1), p.obj(big2)));
    expectSlot(p.obj(r), true, "append rope of hashed sides");
}

// ---- Copies in another form

/// Checks that `flattenToLeaf` of a hashed slice of 290 units gives a UTF-16 leaf whose slot holds the state, and
/// leaves the slot of the copy 0 when `propagate` is off.
void test_propagation() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    ConfigGuard guard;
    auto& hc = StringOps::buildHashConfig();
    hc = StringOps::BuildHashConfig{};
    Pool p;
    unsigned base = p.put(utf16(nonAscii(400, 1)));
    unsigned sl = p.put(StringOps::slice(p.obj(base), 10, 300));
    eco_hash_string(HPtr::fromHPointer(p.slot[sl]));
    unsigned flat = p.put(StringOps::flattenToLeaf(p.slot[sl]));
    if (static_cast<Header*>(p.obj(flat))->tag != Tag_String) TEST_FAIL("precondition: flattened leaf");
    expectSlot(p.obj(flat), true, "flattenToLeaf of a hashed slice");
    hc.propagate = false;
    flat = p.put(StringOps::flattenToLeaf(p.slot[sl]));
    expectSlot(p.obj(flat), false, "flattenToLeaf with propagation off");
}

} // namespace

void registerStringHashComposeTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("HEAP_088 B5a Crc32c matches a bit-by-bit CRC32C, and joins compose",
                                test_crc_module_matches_reference));
    suite.add(Testing::TestCase("HEAP_088 B5a every String form follows definition v4", test_forms_follow_definition_v4));
    suite.add(Testing::TestCase("HEAP_088 B5c a rope hashed on demand fills its children's slots",
                                test_rope_hash_fills_children));
    suite.add(Testing::TestCase("HEAP_088 B5c every build site composes its result's raw state",
                                test_compose_at_build_sites));
    suite.add(Testing::TestCase("HEAP_088 B5b a new form of a hashed String keeps its slot", test_propagation));
}
