// A `Hash.Hashed` is an Elm value paired with its hash, so that the hash need not be worked out again. The stored hash
// is trusted: `==` takes two `Hashed` whose stored hashes differ to be unequal without comparing their values, so a
// wrong hash can make equal values compare as unequal. Between them, the first three tests look for a hash or value
// lost in a collection, and for hashing and `==` that do not use the stored hash as they should. The other two hash
// values that are not a `Hashed`: they look for a crash on a deeply nested value, and for equal Bytes with different
// hashes.
//
// A `Hashed` has two forms. A *wrapper* is an object of its own, an `ElmHashed`, that holds the value and its hash. A
// *view* is the word, with one more bit set, of an object that has a hash slot: a place for a number that its hash is
// read or worked out from. The tests of `Hashed` here are about wrappers, which is the form `FNV.hashed` gives for a
// list, and `HashSlotViewTest.cpp` has those about views. The *value hash* is the number `eco_hash_value` gives, which
// `ValueHash.hpp` defines.
//
// Most tests use lists of consecutive Ints from `intList`. `handHashed` makes a wrapper with any hash, right or wrong,
// which shows whether the stored hash or the value decides a result.
//
// What the tests establish:
//
// - `test_hashed_survives_collections`: a wrapper of a 1,000-element list still has its tag, its hash and a list with
//   the same sum and hash after each of three rounds of four minor collections and a major one.
// - `test_hashed_equality`: wrappers of equal lists are equal. Wrappers with different hashes are unequal even if they
//   hold the same list, and wrappers with the same hash are unequal if their lists differ.
// - `test_hashed_stands_for_its_value`: a wrapper has the value hash of its list. In a tuple, two wrappers of different
//   lists with the same stored hash count alike, and a wrapper does not count as its list would.
// - `test_deep_values_hash`: a value nested 1,000,000 deep can be hashed, and an equal one has the same hash.
// - `test_bytes_by_content`: a Bytes object and an equal slice of another are equal and have the same hash, and a slice
//   with other contents has a different one.
//
// Among what is not tested: a wrapper of an Int, Float or Char, which is held raw, or of a view; whether the
// collections move or tenure the wrapper; where the walk over a deep value stops; and the hash of a large Bytes, whose
// bytes are stored apart from its header object.

#include "HashedValueTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "TestHelpers.hpp"
#include <cstring>
#include <vector>

// Declared here because no header that this file includes declares them. `FNVExports.cpp` has their contracts.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed(Elm::HPtr value);
extern "C" Elm::HPtr Eco_Kernel_FNV_value(Elm::HPtr hashedValue);

using namespace Elm;

namespace {

/// Returns `p` in the form that the C functions of the runtime and kernels take.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
/// Returns the word `h`, as a C function returned it, as an `HPointer`.
HPointer ptr(HPtr h) { return h.toHPointer(); }

/// Returns the value hash of `p`. For a wrapper that is its stored hash.
int64_t valueHash(HPointer p) { return eco_hash_value(hp(p)); }

/// Returns whether `a == b` in Elm, as the kernel for `==` decides it.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

/// Returns a new list of the Ints from `from` to `to`, both included, held raw in its cells. It is empty if `from` is
/// greater than `to`. A GC point unless it is empty.
HPointer intList(i64 from, i64 to) {
    HPointer list = alloc::listNil();
    RootSet& roots = Allocator::instance().getRootSet();
    roots.addRoot(&list);
    for (i64 i = to; i >= from; --i) list = alloc::cons(alloc::unboxedInt(i), list, u8{1});
    roots.removeRoot(&list);
    return list;
}

/// Returns a new wrapper of the boxed value `value` with the hash `hash`, which need not be the value's own.
///
/// `FNV.hashed` stores the value hash, so a wrapper with another number cannot be had from it. A GC point, but `value`
/// need not be rooted for the call.
HPointer handHashed(u32 hash, HPointer value) {
    uint64_t roots[1];
    std::memcpy(&roots[0], &value, sizeof(value));
    void* obj = eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), roots, 1, 0x1);
    auto* h = static_cast<ElmHashed*>(obj);
    h->hash = hash;
    h->reserved = 0;
    std::memcpy(&h->value, &roots[0], sizeof(h->value));
    return Allocator::instance().wrap(h);
}

/// Returns the sum of the elements of `list`, which must be a list of raw Ints, as `intList` makes. 0 if it is empty.
i64 sumList(HPointer list) {
    i64 sum = 0;
    for (alloc::ListCursor c(list); !c.done(); c.next()) sum += c.current().i;
    return sum;
}

// ---- Collections and equality

/// Checks a wrapper of the list 1 to 1000 after each of three rounds of four minor collections and a major one.
///
/// During the collections the wrapper is rooted and is the only reference to the list. After each round it must have
/// its tag, its hash and 0 in `reserved`, and the list in it must have the same sum and value hash as at the start.
void test_hashed_survives_collections() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer list = intList(1, 1000);
    roots.addRoot(&list);
    const int64_t expected = valueHash(list);
    HPointer h = ptr(Eco_Kernel_FNV_hashed(hp(list)));
    roots.removeRoot(&list); // from here only the wrapper keeps the list alive
    roots.addRoot(&h);
    TEST_ASSERT(getHeader(a.resolve(h))->tag == Tag_Hashed);
    TEST_ASSERT(static_cast<ElmHashed*>(a.resolve(h))->hash == static_cast<u32>(expected));
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 4; ++i) {
            intList(1, 200); // garbage, so the minors have work
            a.minorGC();
        }
        a.majorGC();
        auto* obj = static_cast<ElmHashed*>(a.resolve(h));
        TEST_ASSERT(obj->header.tag == Tag_Hashed);
        TEST_ASSERT(static_cast<int64_t>(obj->hash) == expected);
        TEST_ASSERT(obj->reserved == 0);
        HPointer v = ptr(Eco_Kernel_FNV_value(hp(h)));
        TEST_ASSERT(sumList(v) == 1000 * 1001 / 2);
        TEST_ASSERT(valueHash(v) == expected);
    }
    roots.removeRoot(&h);
}

/// Checks `==` on wrappers of lists: two of separately built equal lists, two of different lists, two of one list with
/// different hashes, and two of different lists with one hash. Only the first two are equal.
void test_hashed_equality() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer l1 = intList(1, 50);
    roots.addRoot(&l1);
    HPointer l2 = intList(1, 50);
    roots.addRoot(&l2);
    HPointer l3 = intList(2, 51);
    roots.addRoot(&l3);
    HPointer h1 = ptr(Eco_Kernel_FNV_hashed(hp(l1)));
    roots.addRoot(&h1);
    HPointer h2 = ptr(Eco_Kernel_FNV_hashed(hp(l2)));
    roots.addRoot(&h2);
    HPointer h3 = ptr(Eco_Kernel_FNV_hashed(hp(l3)));
    roots.addRoot(&h3);
    TEST_ASSERT(equal(h1, h2));
    TEST_ASSERT(!equal(h1, h3));
    // Neither of these wrappers can come from `FNV.hashed`. The first holds the list of `h1` under a wrong hash, and
    // the second another list under the hash of `h1`.
    HPointer fakeDiffHash = handHashed(static_cast<u32>(valueHash(l1)) ^ 1u, l1);
    roots.addRoot(&fakeDiffHash);
    TEST_ASSERT(!equal(h1, fakeDiffHash));
    HPointer fakeSameHash = handHashed(static_cast<u32>(valueHash(l1)), l3);
    roots.addRoot(&fakeSameHash);
    TEST_ASSERT(!equal(h1, fakeSameHash));
    for (HPointer* r : {&fakeSameHash, &fakeDiffHash, &h3, &h2, &h1, &l3, &l2, &l1}) roots.removeRoot(r);
}

// ---- Hashing

/// Checks that a wrapper has the value hash of its list, and that as a field of a tuple it is hashed by its stored hash
/// and not by its list.
void test_hashed_stands_for_its_value() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer list = intList(1, 30);
    roots.addRoot(&list);
    HPointer other = intList(5, 9);
    roots.addRoot(&other);
    HPointer h = ptr(Eco_Kernel_FNV_hashed(hp(list)));
    roots.addRoot(&h);
    TEST_ASSERT(valueHash(h) == valueHash(list));
    // `fake` holds another list under the hash of `list`. Tuples of `h` and of `fake` hash alike only if the lists
    // inside are left out. The tuple of the plain list hashes differently from the tuple of its wrapper.
    HPointer fake = handHashed(static_cast<u32>(valueHash(list)), other);
    roots.addRoot(&fake);
    HPointer t1 = alloc::tuple2(alloc::boxed(h), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t1);
    HPointer t2 = alloc::tuple2(alloc::boxed(fake), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t2);
    HPointer t3 = alloc::tuple2(alloc::boxed(list), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t3);
    TEST_ASSERT(valueHash(t1) == valueHash(t2));
    TEST_ASSERT(valueHash(t1) != valueHash(t3));
    // With another stored hash the tuple hashes differently, so the wrapper is not simply ignored.
    HPointer hOther = ptr(Eco_Kernel_FNV_hashed(hp(other)));
    roots.addRoot(&hOther);
    HPointer t4 = alloc::tuple2(alloc::boxed(hOther), alloc::unboxedInt(1), 0x4);
    roots.addRoot(&t4);
    TEST_ASSERT(valueHash(t1) != valueHash(t4));
    for (HPointer* r : {&t4, &hOther, &t3, &t2, &t1, &fake, &h, &other, &list}) roots.removeRoot(r);
}

/// Returns a chain of `n` new `Custom`s, each holding a raw Int and the next one. The outermost holds `n - 1` and the
/// innermost 0, followed by the Empty constant, which is the result if `n` is 0 or less. A GC point unless it is.
HPointer chain(i64 n) {
    HPointer c = alloc::listNil();
    RootSet& roots = Allocator::instance().getRootSet();
    roots.addRoot(&c);
    for (i64 i = 0; i < n; ++i) c = alloc::custom(1, {alloc::unboxedInt(i), alloc::boxed(c)}, std::vector<u8>{1, 0});
    roots.removeRoot(&c);
    return c;
}

/// Checks that a chain of 1,000,000 nested `Custom`s can be hashed, that hashing it again gives the same number, and
/// that an equal chain built separately has that hash too.
///
/// This shows that the depth does not exhaust the C++ stack. It does not show how far the walk goes.
void test_deep_values_hash() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    HPointer c1 = chain(1000000);
    roots.addRoot(&c1);
    HPointer c2 = chain(1000000);
    roots.addRoot(&c2);
    const int64_t h1 = valueHash(c1);
    TEST_ASSERT(h1 == valueHash(c1));
    TEST_ASSERT(h1 == valueHash(c2));
    roots.removeRoot(&c2);
    roots.removeRoot(&c1);
}

/// Checks that a 64-byte Bytes object and a slice with the same contents are equal and have the same value hash.
///
/// The slice is of an 80-byte object, from offset 8. One from offset 9 has other contents and must hash differently.
void test_bytes_by_content() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    std::vector<u8> big(80);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<u8>(i * 37 + 5);
    HPointer whole = alloc::allocByteBuffer(big.data() + 8, 64);
    roots.addRoot(&whole);
    HPointer larger = alloc::allocByteBuffer(big.data(), big.size());
    roots.addRoot(&larger);
    HPointer slice = alloc::makeByteBufferSlice(larger, 8, 64);
    roots.addRoot(&slice);
    TEST_ASSERT(getHeader(a.resolve(slice))->tag == Tag_ByteBufferSlice);
    TEST_ASSERT(equal(whole, slice));
    TEST_ASSERT(valueHash(whole) == valueHash(slice));
    HPointer other = alloc::makeByteBufferSlice(larger, 9, 64);
    roots.addRoot(&other);
    TEST_ASSERT(valueHash(whole) != valueHash(other));
    for (HPointer* r : {&other, &slice, &larger, &whole}) roots.removeRoot(r);
}

} // namespace

void registerHashedValueTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("HEAP_089 a Hashed keeps its value and hash across minors and majors",
                                test_hashed_survives_collections));
    suite.add(Testing::TestCase("HEAP_089 == compares two Hashed by hash, then value", test_hashed_equality));
    suite.add(Testing::TestCase("Hash v5 a Hashed stands for its value by its stored hash",
                                test_hashed_stands_for_its_value));
    suite.add(Testing::TestCase("Hash v5 a 1,000,000-deep value hashes, twice alike", test_deep_values_hash));
    suite.add(Testing::TestCase("Hash v5 equal Bytes hash alike in every form", test_bytes_by_content));
}
