// Tests of the hash slot of a String.
//
// A String can cache the CRC32C state of its UTF-16 units, its *raw state*, in a 32-bit hash slot (`stringHashSlot` in
// Heap.hpp). The String's hash is computed from that state and the length, and 0 means that no state is cached. A
// function that allocates a String and leaves its slot unwritten can give a String whose hash is wrong and which `==`
// finds unequal to its own copy, and nothing fails at the allocation.
//
// Slices, ropes, UTF-8 views and large Strings always have a slot. A *flat* String, one whose units are in the object
// itself as UTF-16 or as ASCII bytes (a UTF-8 leaf), has one from `T` units up, and a shorter one has one only if its
// header has `kHashSlotFlag`.
//
// Most of the Strings are lowercase letters made by `text`. The tests never write the units of those from
// `eco_alloc_string`, `eco_alloc_string_fast` and `eco_alloc_string_slow`. The Strings that a test checks are kept as
// roots in a `Pool`, except some literals. The tests that call `dirtyNursery` first do so to put nonzero data in memory
// that their own allocations may reuse, since an unwritten slot in memory never used before may read as 0.
//
// What the tests establish:
// - At seven lengths, `allocString`, `allocStringBlank`, `makeUtf8LeafFromBytes`, `allocAsciiOut`, `eco_alloc_string`,
//   `eco_alloc_string_fast` and `eco_alloc_string_slow` give a String with a slot of 0 from `T` units up, and without a
//   slot below. The exception is `makeUtf8LeafFromBytes` for one byte, which gives a shared String with a filled slot.
//   `eco_alloc_string_fast` is not checked at a length for which it returns 0. A slice, a UTF-8 view, a rope and a
//   large String have a slot of 0, and two literals of more than `T` units have a filled one.
// - Hashing five forms of the same 300 units gives one number and fills each slot with the raw state. The slots and the
//   hash are the same after each of two minor collections and a major one. Hashing a tuple fills the slot of a String
//   in it.
// - A literal has a filled slot after it is hashed.
// - The recorded height of a rope stops at `kRopeHeightMax`.
// - `checkStringHashSlot` accepts a correct slot and rejects two wrong ones.
// - `StringOps::equal` answers False from two filled slots that differ, and True for equal units when one slot is
//   empty. That it finds a difference by reading units is not checked.
// - Slots filled after their Strings have survived collections hold the raw state after later collections.
// - Short flat Strings with `kHashSlotFlag`: which of the functions tried give the flag, the size of the object, that
//   hashing fills the slot and then uses it, and that flag and slot are kept by three minor collections and a major
//   one.
//
// Among what is not tested: ways of making a String other than those named, such as decoding Bytes and appending;
// Strings with units outside ASCII; configurations other than the default; the number of bytes an allocation really
// takes, because sizes are only compared with what the header implies; and two threads filling one slot. Nor do they
// show which code emptied a slot: `initHeaderForTag` zeroes the last 8 bytes of a flat String of 16 bytes or more, so
// for six of the seven functions a slot of 0 does not show that the function cleared it. `eco_alloc_string_fast` does
// not call `initHeaderForTag`, so if it left the slot unwritten the test could fail, but only at a length for which it
// returns a String and where the memory held something other than 0.

#include "StringHashSlotTest.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "../../runtime/src/allocator/PermanentSpace.hpp"
#include "TestHelpers.hpp"
#include <string>
#include <vector>
#include <cstring>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The length in units from which every flat String has a hash slot.
constexpr u32 T = kStringHashSlotMinUnits;

/// A block of `kMax` heap words that are roots from its construction to its destruction, so a collection that moves an
/// object corrects the word for it here.
///
/// The words are pushed on the calling thread's root stack, and the destructor returns that stack to where it was at
/// construction. A `Pool` must therefore be destroyed on the thread that made it, in the reverse order of any other
/// roots pushed there. Setting `used` to 0 lets `put` fill the block again from the start. The old words stay roots
/// until they are overwritten.
struct Pool {
    /// The number of words, one for each bit of the mask that `ecoRootRangePush` takes.
    static constexpr unsigned kMax = 64;
    HPointer slot[kMax];
    unsigned used = 0;
    EcoRootMark mark;
    /// Fills the block with the empty String and makes it a root.
    Pool() {
        for (auto& s : slot) s = alloc::emptyString();
        mark = ecoRootMark();
        ecoRootRangePush(slot, kMax, ~0ULL);
    }
    ~Pool() { ecoRootRelease(mark); }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    /// Stores `h` in the next free word and returns its index. Fails the test if the block is full.
    unsigned put(HPointer h) {
        if (used >= kMax) TEST_FAIL("Pool full");
        slot[used] = h;
        return used++;
    }
    /// Returns the object that word `i` refers to. The pointer is valid until the next collection.
    void* obj(unsigned i) { return Allocator::instance().resolve(slot[i]); }
};

/// Returns `h` as an `HPointer`.
HPointer hp(HPtr h) { return h.toHPointer(); }

/// Returns `n` lowercase letters, a sequence that repeats every 26 and whose starting letter depends on `seed`.
std::string text(size_t n, char seed) {
    std::string s(n, 'a');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (i * 7 + seed) % 26);
    return s;
}

/// Returns the ASCII text `s` as UTF-16 units.
std::u16string wide(const std::string& s) { return std::u16string(s.begin(), s.end()); }

/// Leaves String units and filled hash slots in nursery memory that later allocations may reuse.
///
/// Four times, it makes and hashes UTF-8 leaves and UTF-16 Strings of 1 to 397 units, roots none of them, and runs a
/// minor collection.
void dirtyNursery() {
    for (int round = 0; round < 4; ++round) {
        for (size_t n = 1; n < 400; n += 3) {
            std::string s = text(n, static_cast<char>(round));
            HPointer a = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                          static_cast<u32>(n));
            eco_hash_string(HPtr::fromHPointer(a));
            std::u16string w = wide(s);
            HPointer b = alloc::allocString(reinterpret_cast<const u16*>(w.data()), n);
            eco_hash_string(HPtr::fromHPointer(b));
        }
        Allocator::instance().minorGC();
    }
}

/// Checks that `o` is a shared one-unit String, which `makeUtf8LeafFromBytes` gives for one ASCII byte in place of a
/// new leaf: a one-byte UTF-8 leaf in `PermanentSpace`, with `kHashSlotFlag` and a slot that holds its raw state.
/// `what` begins the message of a failure.
///
/// With the environment variable `ECO_CAF_PERMANENT` set to a value that starts with `0` there are no shared Strings,
/// and the check fails.
void checkSharedUnit(void* o, const std::string& what) {
    Header* h = getHeader(o);
    if (!Elm::PermanentSpace::instance().contains(o)) TEST_FAIL(what + ": a one-unit leaf is not the shared one");
    if (h->tag != Tag_StringUtf8Leaf || h->size != 1 || (h->refcount & kHashSlotFlag) == 0)
        TEST_FAIL(what + ": the shared one-unit String is not a flagged one-byte UTF-8 leaf");
    if (loadStringHashSlot(o) != stringRawUncached(o)) TEST_FAIL(what + ": the shared one-unit String's slot is not filled");
    if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(what + ": " + bad);
}

/// Checks that the new String `o` has a hash slot if `wantSlot` is true, and otherwise has none, and that the slot is
/// 0. `what` begins the message of a failure.
///
/// For a flat String with a slot it also checks that the slot follows the units, that it is the last 4 bytes of the
/// size `getObjectSize` gives, and that this size is no more than 11 bytes above that of the header and units. Nothing
/// is checked about the size of a String without a slot. `getObjectSize` works from the header, so the space really
/// allocated is not checked.
void checkFresh(void* o, bool wantSlot, const std::string& what) {
    Header* h = getHeader(o);
    u32* slot = stringHashSlot(o);
    if ((slot != nullptr) != wantSlot)
        TEST_FAIL(what + ": hash slot " + (slot ? "present" : "absent") + ", expected the opposite");
    if (!slot) return;
    if (*slot != 0) TEST_FAIL(what + ": hash slot of a new String is not 0");
    if (h->tag == Tag_String || h->tag == Tag_StringUtf8Leaf) {
        const size_t unit = h->tag == Tag_String ? 2 : 1;
        if (getObjectSize(o) != flatStringByteSize(h->size, unit, (h->refcount & kHashSlotFlag) != 0))
            TEST_FAIL(what + ": getObjectSize disagrees with flatStringByteSize");
        if (reinterpret_cast<char*>(slot) + 4 != static_cast<char*>(o) + getObjectSize(o))
            TEST_FAIL(what + ": the slot is not the object's last 4 bytes");
        if (reinterpret_cast<char*>(slot) < static_cast<char*>(o) + sizeof(Header) + h->size * unit)
            TEST_FAIL(what + ": the slot overlaps the units");
        if (getObjectSize(o) - (sizeof(Header) + h->size * unit) > 11)
            TEST_FAIL(what + ": more than 7 bytes of padding besides the slot");
    }
    if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(what + ": " + bad);
}

/// Checks new Strings from seven allocation functions at seven lengths with `checkFresh`, or `checkSharedUnit` for the
/// one-byte result of `makeUtf8LeafFromBytes`; then one literal of each encoding, a slice, a UTF-8 view, a rope and a
/// large String.
///
/// The slice and the view are 5 units long, so their slots do not come from their length. The rope's children have
/// empty slots and at least `T` units, so `makeRope` has no raw state to give it.
void test_every_route_writes_a_zero_slot() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    dirtyNursery();
    Pool p;
    const size_t lens[] = {1, 8, T - 1, T, T + 1, 4 * T, 1000};
    for (size_t n : lens) {
        const std::string s = text(n, 3);
        const std::u16string w = wide(s);
        const std::string tagN = " n=" + std::to_string(n);
        const bool flatSlot = n >= T;

        checkFresh(p.obj(p.put(alloc::allocString(reinterpret_cast<const u16*>(w.data()), n))), flatSlot,
                   "allocString" + tagN);
        alloc::BlankString b = alloc::allocStringBlank(n);
        std::memcpy(b.chars, w.data(), n * 2);
        checkFresh(p.obj(p.put(b.hp)), flatSlot, "allocStringBlank" + tagN);
        void* u8leaf = p.obj(p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                                    static_cast<u32>(n))));
        if (n == 1) checkSharedUnit(u8leaf, "makeUtf8LeafFromBytes" + tagN);
        else checkFresh(u8leaf, flatSlot, "makeUtf8LeafFromBytes" + tagN);
        StringOps::AsciiOut ao = StringOps::allocAsciiOut(n);
        std::memcpy(ao.dst, s.data(), n);
        checkFresh(p.obj(p.put(StringOps::finishAsciiOut(ao))), flatSlot, "allocAsciiOut" + tagN);
        HPtr e = eco_alloc_string(static_cast<u32>(n));
        checkFresh(p.obj(p.put(hp(e))), flatSlot, "eco_alloc_string" + tagN);
        HPtr f = eco_alloc_string_fast(static_cast<u32>(n));
        if (f.toBits() != 0) checkFresh(p.obj(p.put(hp(f))), flatSlot, "eco_alloc_string_fast" + tagN);
        checkFresh(p.obj(p.put(hp(eco_alloc_string_slow(static_cast<u32>(n))))), flatSlot,
                   "eco_alloc_string_slow" + tagN);
        p.used = 0;
    }

    // Literals are interned by the address of their text, so each needs storage of its own that outlives the test.
    static std::u16string lit16 = wide(text(T + 5, 9));
    static std::string lit8 = text(T + 6, 10);
    for (void* o : {p.obj(p.put(hp(eco_alloc_string_literal(reinterpret_cast<const uint16_t*>(lit16.data()),
                                                            static_cast<u32>(lit16.size()))))),
                    p.obj(p.put(hp(eco_alloc_string_literal_utf8(reinterpret_cast<const uint8_t*>(lit8.data()),
                                                                 static_cast<u32>(lit8.size())))))}) {
        if (loadStringHashSlot(o) != stringRawUncached(o)) TEST_FAIL("a literal's slot is not filled at intern");
        if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(std::string("literal: ") + bad);
    }

    // The forms that have a slot whatever their length.
    const std::string big = text(600, 4);
    const std::u16string bigW = wide(big);
    unsigned base16 = p.put(alloc::allocString(reinterpret_cast<const u16*>(bigW.data()), bigW.size()));
    checkFresh(p.obj(p.put(StringOps::makeSlice(p.slot[base16], 3, 5))), true, "makeSlice");
    unsigned base8 = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(big.data()), 600));
    checkFresh(p.obj(p.put(StringOps::makeUtf8View(p.slot[base8], 3, 5))), true, "makeUtf8View");
    checkFresh(p.obj(p.put(StringOps::makeRope(p.slot[base8], p.slot[base16]))), true, "makeRope");
    const size_t largeN = Allocator::instance().getLargeObjectThreshold();
    std::u16string largeW = wide(text(largeN, 5));
    unsigned large = p.put(alloc::allocString(reinterpret_cast<const u16*>(largeW.data()), largeN));
    if (getHeader(p.obj(large))->tag != Tag_LargeStringHeader) TEST_FAIL("precondition: not a large String");
    checkFresh(p.obj(large), true, "allocString (large)");
}

/// Checks that five forms of the same 300 units start with an empty slot, hash to one number, the same on a second
/// call, and then hold their raw state; that hashing a tuple fills the slot of a String in it; and that the five slots
/// and hashes are the same after each of two minor collections and a major one.
///
/// The forms are a UTF-16 String, a UTF-8 leaf, a rope of one of each, a slice and a UTF-8 view.
void test_fill_and_survive_gc() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    dirtyNursery();
    Pool p;
    const std::string s = text(300, 6);
    const std::u16string w = wide(s);
    std::vector<unsigned> ids = {
        p.put(alloc::allocString(reinterpret_cast<const u16*>(w.data()), w.size())),
        p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()), 300)),
    };
    unsigned l = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()), 100));
    unsigned r = p.put(alloc::allocString(reinterpret_cast<const u16*>(w.data()) + 100, 200));
    ids.push_back(p.put(StringOps::makeRope(p.slot[l], p.slot[r])));
    const std::string longer = "xy" + s + "z";
    const std::u16string longerW = wide(longer);
    unsigned b16 = p.put(alloc::allocString(reinterpret_cast<const u16*>(longerW.data()), longerW.size()));
    ids.push_back(p.put(StringOps::makeSlice(p.slot[b16], 2, 300)));
    unsigned b8 = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(longer.data()),
                                                         static_cast<u32>(longer.size())));
    ids.push_back(p.put(StringOps::makeUtf8View(p.slot[b8], 2, 300)));

    const u32 want = stringRawUncached(p.obj(ids[0]));
    int64_t first = 0;
    for (unsigned i : ids) {
        void* o = p.obj(i);
        if (loadStringHashSlot(o) != 0) TEST_FAIL("slot filled before any hash");
        int64_t h = eco_hash_string(HPtr::fromHPointer(p.slot[i]));
        if (first == 0) first = h;
        if (h != first) TEST_FAIL("equal units in two forms hash differently");
        if (loadStringHashSlot(p.obj(i)) != want) TEST_FAIL("slot not filled with stringRawUncached");
        if (eco_hash_string(HPtr::fromHPointer(p.slot[i])) != h) TEST_FAIL("a slot hit gives another hash");
    }
    std::u16string w2 = wide(text(T, 7));
    unsigned nested = p.put(alloc::allocString(reinterpret_cast<const u16*>(w2.data()), w2.size()));
    Unboxable a, b;
    a.p = p.slot[nested];
    b.i = 7;
    unsigned tup = p.put(alloc::tuple2(a, b, 1u << 2));  // slot 1 holds an unboxed Int (kind 1)
    eco_hash_value(HPtr::fromHPointer(p.slot[tup]));
    if (loadStringHashSlot(p.obj(nested)) != stringRawUncached(p.obj(nested)))
        TEST_FAIL("a String nested in a tuple did not fill its slot");

    for (int gc = 0; gc < 3; ++gc) {
        if (gc == 2) Allocator::instance().majorGC();
        else Allocator::instance().minorGC();
        for (unsigned i : ids) {
            void* o = p.obj(i);
            if (loadStringHashSlot(o) != want) TEST_FAIL("slot lost or changed by a collection");
            if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(bad);
            if (eco_hash_string(HPtr::fromHPointer(p.slot[i])) != first)
                TEST_FAIL("hash changed after a collection");
        }
    }
}

/// Checks that a UTF-8 literal of `3 * T` units holds its raw state after it is hashed. It does not show whether the
/// slot was filled before that, nor check where the literal is.
void test_literal_fills() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    static std::string lit = text(T * 3, 11);
    HPtr h = eco_alloc_string_literal_utf8(reinterpret_cast<const uint8_t*>(lit.data()),
                                           static_cast<u32>(lit.size()));
    void* o = Allocator::instance().resolve(h.toHPointer());
    eco_hash_string(h);
    if (loadStringHashSlot(o) != stringRawUncached(o)) TEST_FAIL("literal's slot not filled");
}

/// Checks that a rope to which a leaf is appended again and again records its true height up to `kRopeHeightMax` and
/// that value from then on, for 10 appends more, and that its length is still right at the end.
void test_rope_height_saturates() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    const std::string s = text(10, 1);
    unsigned leaf = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()), 10));
    unsigned acc = p.put(p.slot[leaf]);
    for (u32 i = 1; i <= kRopeHeightMax + 10; ++i) {
        p.slot[acc] = StringOps::makeRope(p.slot[acc], p.slot[leaf]);
        const u32 want = std::min<u32>(i, kRopeHeightMax);
        if (StringOps::heightOf(p.obj(acc)) != want)
            TEST_FAIL("rope height " + std::to_string(StringOps::heightOf(p.obj(acc))) + " at depth " +
                      std::to_string(i));
    }
    if (StringOps::length(p.obj(acc)) != 10 * (kRopeHeightMax + 11)) TEST_FAIL("rope length wrong");
}

/// Checks that `checkStringHashSlot` accepts the slot of a hashed String, and rejects it after 1 is added to it and
/// after it is overwritten with a fill pattern.
void test_check_rejects_wrong_slot() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    const std::string s = text(T + 3, 2);
    unsigned i = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                        static_cast<u32>(s.size())));
    u32* slot = stringHashSlot(p.obj(i));
    eco_hash_string(HPtr::fromHPointer(p.slot[i]));
    if (checkStringHashSlot(p.obj(i)) != nullptr) TEST_FAIL("a correct slot was rejected");
    slot[0] += 1;
    if (checkStringHashSlot(p.obj(i)) == nullptr) TEST_FAIL("a wrong hash was accepted");
    slot[0] = 0xD8D8D8D8u;  // what an unwritten slot reads in a poisoned nursery
    if (checkStringHashSlot(p.obj(i)) == nullptr) TEST_FAIL("an unwritten (poisoned) slot was accepted");
    slot[0] = 0;
}

/// Checks `StringOps::equal` on hashed Strings of `T + 20` units: equal units in two forms are equal, and Strings that
/// differ in one unit are not. Then, with the units made the same but the two slots still different, it must answer
/// False, which shows that the slots decided the answer; and with one slot emptied it must answer True.
void test_equal_fast_reject() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    const std::string x = text(T + 20, 1);
    std::string y = x;
    y[T + 10] = (y[T + 10] == 'q') ? 'r' : 'q';
    unsigned ax = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(x.data()),
                                                         static_cast<u32>(x.size())));
    const std::u16string xw = wide(x);
    unsigned bx = p.put(alloc::allocString(reinterpret_cast<const u16*>(xw.data()), xw.size()));
    unsigned ay = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(y.data()),
                                                         static_cast<u32>(y.size())));
    for (unsigned i : {ax, bx, ay}) eco_hash_string(HPtr::fromHPointer(p.slot[i]));
    if (!StringOps::equal(p.obj(ax), p.obj(bx))) TEST_FAIL("equal units in two forms compare unequal");
    if (StringOps::equal(p.obj(ax), p.obj(ay))) TEST_FAIL("different units compare equal");
    // Now `ay` has the units of `x` and the slot of `y`, so only a comparison of the slots can answer False.
    std::memcpy(static_cast<ElmStringUtf8Leaf*>(p.obj(ay))->bytes, x.data(), x.size());
    if (StringOps::equal(p.obj(ax), p.obj(ay))) TEST_FAIL("equal did not use the filled, different slots");
    *stringHashSlot(p.obj(ay)) = 0;
    if (!StringOps::equal(p.obj(ax), p.obj(ay))) TEST_FAIL("equal with an empty slot did not read units");
}

/// Checks that 40 Strings, half of them hashed after one minor collection and half after three, all hold their raw
/// state after a major and another minor collection.
///
/// Filling a slot writes to an object that has survived a collection. The write census (P1Census.hpp), which looks for
/// such writes, must not count this one. The test checks that only where the census is compiled in and its mode is 2,
/// the default with `ECO_HEAP_VALIDATE`: there a write it counts aborts the process. The census looks at only a sample
/// of the promoted objects. In other builds and modes only the slots are checked.
void test_fill_after_survival() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    Pool p;
    std::vector<unsigned> ids;
    for (int i = 0; i < 40; ++i) {
        const std::string s = text(T + 40 + i, static_cast<char>(i));
        ids.push_back(p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                             static_cast<u32>(s.size()))));
    }
    Allocator::instance().minorGC();
    for (unsigned k = 0; k < ids.size(); k += 2) eco_hash_string(HPtr::fromHPointer(p.slot[ids[k]]));
    Allocator::instance().minorGC();
    Allocator::instance().minorGC();
    for (unsigned k = 1; k < ids.size(); k += 2) eco_hash_string(HPtr::fromHPointer(p.slot[ids[k]]));
    Allocator::instance().majorGC();
    Allocator::instance().minorGC();
    for (unsigned i : ids) {
        if (loadStringHashSlot(p.obj(i)) != stringRawUncached(p.obj(i))) TEST_FAIL("slot lost after survival");
        if (const char* bad = checkStringHashSlot(p.obj(i))) TEST_FAIL(bad);
    }
}

/// Checks short flat Strings with `kHashSlotFlag`, in four parts.
///
/// - `makeUtf8LeafFromBytes` with and without `slot`, at lengths from 1 to `T`: with it a leaf shorter than `T` has the
///   flag and a slot, which its size includes. Both leaves have the same hash and are equal, and hashing fills the
///   slot. Changing the slot changes the next hash, which shows that the hash reads it.
/// - A 6-unit slice of a UTF-8 leaf and of a UTF-16 String is a flagged UTF-8 leaf with a slot of 0.
/// - A literal of 5 bytes and one of 6 UTF-16 units have the flag and a filled slot.
/// - 30 leaves of 1 to 30 units, made with `slot` and hashed, have the same flag, slot and hash after each of three
///   minor collections and a major one. The one of 1 unit is the shared String, which no collection moves.
void test_short_flagged_slot() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    dirtyNursery();
    Pool p;
    for (size_t n : {size_t{1}, size_t{7}, size_t{8}, size_t{T - 1}, size_t{T}}) {
        const std::string s = text(n, 12);
        const std::string tagN = " n=" + std::to_string(n);
        unsigned plain = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                                static_cast<u32>(n)));
        unsigned slotted = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                                  static_cast<u32>(n), /*slot=*/true));
        if (n == 1) {
            // Both are the shared String of that letter, whose slot is filled already.
            checkSharedUnit(p.obj(plain), "unslotted leaf" + tagN);
            checkSharedUnit(p.obj(slotted), "slotted leaf" + tagN);
        } else {
            checkFresh(p.obj(plain), n >= T, "unslotted leaf" + tagN);
            checkFresh(p.obj(slotted), true, "slotted leaf" + tagN);
        }
        const bool flagged = (getHeader(p.obj(slotted))->refcount & kHashSlotFlag) != 0;
        if (flagged != (n < T)) TEST_FAIL("kHashSlotFlag set " + std::string(flagged ? "" : "not ") + "on a leaf" + tagN);
        if (getObjectSize(p.obj(slotted)) != ((8 + n + 4 + 7) & ~size_t{7}))
            TEST_FAIL("slotted leaf size is not header + bytes + 4-byte slot, rounded to 8" + tagN);

        const int64_t h = eco_hash_string(HPtr::fromHPointer(p.slot[plain]));
        if (eco_hash_string(HPtr::fromHPointer(p.slot[slotted])) != h) TEST_FAIL("a slot changed the hash" + tagN);
        if (loadStringHashSlot(p.obj(slotted)) != stringRawUncached(p.obj(slotted)))
            TEST_FAIL("the hash did not fill the slot" + tagN);
        if (!StringOps::equal(p.obj(plain), p.obj(slotted))) TEST_FAIL("slotted and unslotted compare unequal" + tagN);
        u32* slot = stringHashSlot(p.obj(slotted));
        const u32 real = *slot;
        *slot = real ^ 0x5A5A5A5Au;
        if (eco_hash_string(HPtr::fromHPointer(p.slot[slotted])) == h) TEST_FAIL("the hash did not read the slot" + tagN);
        *slot = real;
    }

    const std::string src = text(200, 13);
    const std::u16string srcW = wide(src);
    unsigned b8 = p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(src.data()), 200));
    unsigned b16 = p.put(alloc::allocString(reinterpret_cast<const u16*>(srcW.data()), srcW.size()));
    for (unsigned b : {b8, b16}) {
        unsigned sl = p.put(StringOps::slice(p.obj(b), 5, 11));
        Header* h = getHeader(p.obj(sl));
        if (h->tag != Tag_StringUtf8Leaf || h->size != 6 || (h->refcount & kHashSlotFlag) == 0)
            TEST_FAIL("a 6-unit slice is not a slotted UTF-8 leaf");
        checkFresh(p.obj(sl), true, "short slice");
    }

    static std::string lit8 = text(5, 14);
    static std::u16string lit16 = wide(text(6, 15));
    for (HPtr l : {eco_alloc_string_literal_utf8(reinterpret_cast<const uint8_t*>(lit8.data()), 5),
                   eco_alloc_string_literal(reinterpret_cast<const uint16_t*>(lit16.data()), 6)}) {
        void* o = Allocator::instance().resolve(l.toHPointer());
        if ((getHeader(o)->refcount & kHashSlotFlag) == 0) TEST_FAIL("a short literal has no kHashSlotFlag");
        if (loadStringHashSlot(o) != stringRawUncached(o)) TEST_FAIL("a short literal's slot is not filled");
        if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(std::string("short literal: ") + bad);
    }

    std::vector<unsigned> ids;
    std::vector<int64_t> want;
    for (int i = 0; i < 30; ++i) {
        const std::string s = text(1 + i % (T - 1), static_cast<char>(i));
        ids.push_back(p.put(StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(s.data()),
                                                             static_cast<u32>(s.size()), true)));
        want.push_back(eco_hash_string(HPtr::fromHPointer(p.slot[ids.back()])));
    }
    for (int gc = 0; gc < 4; ++gc) {
        if (gc == 3) Allocator::instance().majorGC();
        else Allocator::instance().minorGC();
        for (size_t k = 0; k < ids.size(); ++k) {
            void* o = p.obj(ids[k]);
            if ((getHeader(o)->refcount & kHashSlotFlag) == 0) TEST_FAIL("a collection dropped kHashSlotFlag");
            if (loadStringHashSlot(o) != stringRawUncached(o)) TEST_FAIL("a collection lost a short String's slot");
            if (const char* bad = checkStringHashSlot(o)) TEST_FAIL(bad);
            if (eco_hash_string(HPtr::fromHPointer(p.slot[ids[k]])) != want[k]) TEST_FAIL("hash changed after a collection");
        }
    }
}

} // namespace

void registerStringHashSlotTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("HEAP_088 every String allocation route writes a zero hash slot",
                                test_every_route_writes_a_zero_slot));
    suite.add(Testing::TestCase("HEAP_088 the value hash fills the slot and collections keep it",
                                test_fill_and_survive_gc));
    suite.add(Testing::TestCase("HEAP_088 a PermanentSpace literal fills its slot", test_literal_fills));
    suite.add(Testing::TestCase("HEAP_088 rope height saturates in header.unboxed",
                                test_rope_height_saturates));
    suite.add(Testing::TestCase("HEAP_088 checkStringHashSlot rejects a wrong slot",
                                test_check_rejects_wrong_slot));
    suite.add(Testing::TestCase("HEAP_088 StringOps::equal rejects on two different filled slots",
                                test_equal_fast_reject));
    suite.add(Testing::TestCase("HEAP_088 a slot filled after its String survived is not a P1 violation",
                                test_fill_after_survival));
    suite.add(Testing::TestCase("HEAP_088 a short String a builder flags has a slot that works as a long one's",
                                test_short_flagged_slot));
}
