// Tests how `compare` in the C++ kernel orders two values when one stores an Int, Float or Char differently from the
// other.
//
// A slot of a heap object has a kind: 0 for a heap word, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. An
// Int, Float or Char can also be a heap object of its own, called boxed here, which a slot of kind 0 refers to. If
// `compare` ordered a boxed slot and a raw one by their kinds, `( 1, 7 )` could be greater than an equal `( 1, 7 )`,
// although `==` calls the two equal. If it ordered two such Floats with the C++ `<` and `==`, a NaN would be neither
// below, equal to nor above anything, and mixed lists that hold a NaN could order differently from the same lists with
// raw heads. `Utils::compareFloat` gives the order that is wanted: NaN equals NaN and is above every number.
//
// Compiled Elm code does not build such pairs, because the type of a slot fixes its kind, so a test written in Elm
// would not show either fault. The tests build the values by hand, a few small objects each. They can make boxed Ints,
// Floats and Chars because the test program permits it; by default a process that makes one aborts (`BoxPolicy.hpp`).
//
// What the tests check:
//   - One-element lists of 1.0 and NaN, with a raw head on one side and a boxed one on the other.
//     `Elm_Kernel_Utils_compare` gives LT for a raw 1.0 against a boxed NaN, GT for the reverse, and EQ for two NaNs
//     with the boxed one on either side. `Elm_Kernel_Utils_cmp3` agrees on the first and on one pair of NaNs.
//   - Tuples with one slot raw on one side and boxed on the other: the Int in the first slot of a pair, and the Float
//     or Char in the last slot of a triple. `Elm_Kernel_Utils_equal` finds the tuples of equal values equal, and
//     `Elm_Kernel_Utils_compare` gives EQ for them. For the pair it also gives LT and GT when the Ints differ, and
//     `Elm_Kernel_Utils_cmp3` agrees on EQ and LT.
//
// Among what is not tested: a boxed number against a raw NaN, lists of Int or Char, longer lists and chunk views, mixed
// Floats or Chars that differ inside a tuple, -0, and `<`, `<=`, `>` and `>=`.

#include "UtilsCompareTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"

#include <cmath>
#include <limits>
#include <string>

namespace {

using namespace Elm;
using namespace Elm::TestHelpers;
namespace Ex = Elm::Kernel::Export;

/// Returns "LT", "EQ" or "GT" for the word of an Elm Order, and "?" for any other word. The result is a string literal,
/// so it stays valid.
const char* orderName(HPtr o) {
    const uint64_t b = o.toBits();
    if (b == Eco_Runtime_getOrderLT().toBits()) return "LT";
    if (b == Eco_Runtime_getOrderEQ().toBits()) return "EQ";
    if (b == Eco_Runtime_getOrderGT().toBits()) return "GT";
    return "?";
}

/// Returns the name of the Order that `Elm_Kernel_Utils_compare` gives for `a` and `b`.
std::string ord(HPtr a, HPtr b) { return orderName(Elm_Kernel_Utils_compare(a, b)); }

/// Returns the name of the Order that the sign of `s` stands for: "LT" if negative, "EQ" if zero, "GT" if positive.
std::string signName(int64_t s) { return s < 0 ? "LT" : s > 0 ? "GT" : "EQ"; }

/// Returns the name of the Order that the sign of `Elm_Kernel_Utils_cmp3` stands for, for `a` and `b`.
std::string ord3(HPtr a, HPtr b) { return signName(Elm_Kernel_Utils_cmp3(a, b)); }

/// Returns whether the Elm Bool `b` is True. `b` must be the word of True or False.
bool isTrue(HPtr b) { return Ex::decodeBoxedBool(b.toBits()); }

/// Returns the word `p` in the form that the kernel functions take.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }

/// Returns the list `[ v ]` with a raw head, of slot kind 2. A GC point.
HPointer unboxedFloatList(f64 v) { return alloc::cons(alloc::unboxedFloat(v), alloc::listNil(), static_cast<u8>(2)); }

/// Returns the list `[ v ]` with a boxed head, of slot kind 0. A GC point.
///
/// Builds with `ECO_HEAP_VALIDATE` abort here unless the caller has a `G1SyntheticHeapScope` open.
HPointer boxedFloatList(f64 v) {
    HPointer f = alloc::allocFloat(v);
    return alloc::cons(alloc::boxed(f), alloc::listNil(), static_cast<u8>(0));
}

/// Checks that `[ 1.0 ]` with a raw head orders below `[ NaN ]` with a boxed one, and that `compare` gives EQ for
/// `[ NaN ]` with a raw head and `[ NaN ]` with a boxed one, as when both heads are raw.
///
/// Two raw heads are checked first, as the reference. A list must not hold a boxed Float, though `compare` handles one,
/// so the test opens a `G1SyntheticHeapScope` to be allowed to make such lists.
void testMixedFloatListCompare() {
    G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    const f64 nan = std::numeric_limits<f64>::quiet_NaN();

    // `u1` and `uNan` are not rooted until all three lists are made, so no collection may run before that.
    HPointer u1 = unboxedFloatList(1.0);
    HPointer uNan = unboxedFloatList(nan);
    HPointer uNan2 = unboxedFloatList(nan);
    HPointer bNan = alloc::listNil();
    HPointer bNan2 = alloc::listNil();
    StackRootGuard g1(&u1, &uNan, &uNan2);
    StackRootGuard g2(&bNan, &bNan2);
    bNan = boxedFloatList(nan);
    bNan2 = boxedFloatList(nan);

    // The reference: both heads raw.
    TEST_ASSERT(ord(hp(u1), hp(uNan)) == "LT");
    TEST_ASSERT(ord(hp(uNan), hp(uNan2)) == "EQ");
    // This shows only that `bNan` is a list cell, not that its head is boxed.
    TEST_ASSERT(alloc::getTag(Ex::toPtr(hp(bNan).toBits())) == Tag_Cons);

    const std::string m1 = ord(hp(u1), hp(bNan));        // want LT
    const std::string m2 = ord(hp(bNan), hp(u1));        // want GT
    const std::string m3 = ord(hp(uNan), hp(bNan));      // want EQ
    const std::string m4 = ord(hp(bNan2), hp(uNan));     // want EQ
    const std::string c1 = ord3(hp(u1), hp(bNan));       // want LT
    const std::string c3 = ord3(hp(uNan), hp(bNan));     // want EQ

    const bool defect = m1 != "LT" || m2 != "GT" || m3 != "EQ" || m4 != "EQ" || c1 != "LT" || c3 != "EQ";
    if (defect) {
        TEST_FAIL("UTILS-02: compare [1.0](unboxed) [NaN](boxed) = " + m1 + " (want LT), reversed = " + m2 +
                           " (want GT), [NaN](unboxed) vs [NaN](boxed) = " + m3 + " / " + m4 +
                  " (want EQ), cmp3 = " + c1 + " / " + c3 + " (want LT / EQ)");
    }
}

/// Checks that an Int slot that is boxed in one pair and raw in the other orders by value, and that `compare` gives EQ
/// for two triples that differ only in whether an equal Float or Char is boxed.
void testMixedTupleSlotCompare() {
    initAllocator();

    // Pairs of Ints. The mask has two bits of kind for each slot: 0x5 makes both raw, 0x4 only the second.
    HPointer t1 = alloc::tuple2(alloc::unboxedInt(1), alloc::unboxedInt(7), 0x5);
    HPointer t2 = alloc::listNil();
    HPointer t3 = alloc::listNil();
    StackRootGuard g1(&t1, &t2, &t3);
    {
        HPointer one = alloc::allocInt(1);
        t2 = alloc::tuple2(alloc::boxed(one), alloc::unboxedInt(7), 0x4);
        HPointer two = alloc::allocInt(2);
        t3 = alloc::tuple2(alloc::boxed(two), alloc::unboxedInt(7), 0x4);
    }

    // Triples of a raw Int, a raw Char, and a Float or Char that is raw or boxed. `base` leaves the last slot's kind 0.
    const u32 base = 1u | (3u << 2);
    HPointer f1 = alloc::tuple3(alloc::unboxedInt(1), alloc::unboxedChar('x'), alloc::unboxedFloat(2.5),
                                base | (2u << 4));
    HPointer f2 = alloc::listNil();
    HPointer c1 = alloc::listNil();
    HPointer c2 = alloc::listNil();
    StackRootGuard g2(&f1, &f2, &c1, &c2);
    {
        HPointer bf = alloc::allocFloat(2.5);
        f2 = alloc::tuple3(alloc::unboxedInt(1), alloc::unboxedChar('x'), alloc::boxed(bf), base);
        c1 = alloc::tuple3(alloc::unboxedInt(1), alloc::unboxedChar('x'), alloc::unboxedChar('q'),
                           base | (3u << 4));
        HPointer bc = alloc::allocChar('q');
        c2 = alloc::tuple3(alloc::unboxedInt(1), alloc::unboxedChar('x'), alloc::boxed(bc), base);
    }

    // The reference: `==` compares the mixed slots by value.
    TEST_ASSERT(isTrue(Elm_Kernel_Utils_equal(hp(t1), hp(t2))));
    TEST_ASSERT(isTrue(Elm_Kernel_Utils_equal(hp(f1), hp(f2))));
    TEST_ASSERT(isTrue(Elm_Kernel_Utils_equal(hp(c1), hp(c2))));
    TEST_ASSERT(!isTrue(Elm_Kernel_Utils_equal(hp(t1), hp(t3))));

    const std::string a = ord(hp(t1), hp(t2));   // want EQ
    const std::string b = ord(hp(t1), hp(t3));   // want LT
    const std::string c = ord(hp(t3), hp(t1));   // want GT
    const std::string d = ord(hp(f1), hp(f2));   // want EQ
    const std::string e = ord(hp(c2), hp(c1));   // want EQ
    const std::string a3 = ord3(hp(t1), hp(t2)); // want EQ
    const std::string b3 = ord3(hp(t1), hp(t3)); // want LT

    const bool defect = a != "EQ" || b != "LT" || c != "GT" || d != "EQ" || e != "EQ" || a3 != "EQ" ||
                        b3 != "LT";
    if (defect) {
        TEST_FAIL("UTILS-03: compare (1u,7) (1b,7) = " + a + " (want EQ, == says True), (1u,7) vs (2b,7) = " + b +
                           " (want LT), reversed = " + c + " (want GT), Tuple3 Float slot = " + d +
                           " (want EQ), Tuple3 Char slot = " + e + " (want EQ), cmp3 = " + a3 + " / " + b3 +
                  " (want EQ / LT)");
    }
}

}  // namespace

void registerUtilsCompareTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    // This suite runs each test in a process of its own, so the heap that a test resets is not shared with other tests.
    suite.add(Testing::TestCase("utils-compare/mixed-float-list-heads-order-by-compare-float",
                                testMixedFloatListCompare));
    suite.add(Testing::TestCase("utils-compare/mixed-tuple-slot-orders-by-value-as-equal-does",
                                testMixedTupleSlotCompare));
}
