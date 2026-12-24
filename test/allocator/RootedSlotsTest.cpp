// C++ code that builds Elm data can keep the values it has gathered so far in a `RootedSlots` or a `RootedElems`. If
// one of them, after it was shortened and refilled, left out a value it still holds when it reports to the collector,
// that value could be lost or replaced at some later collection, far from the cause. These tests shorten and refill
// both, run collections, and read every value back.
//
// A `RootedSlots` is a growable list of heap values that are roots: the collector keeps their objects alive and
// corrects the values when the objects move. A `RootedElems` also takes raw values, the bits of an Int, Float or Char,
// and gives each element a slot kind: 0 for a heap value ("boxed"), 1 for a raw Int, 2 for a raw Float, 3 for a raw
// Char.
//
// Each test starts with an empty heap in the default configuration, unless the variable `ECO_TEST_MINOR_THREADS`
// changes it. The heap values are boxed Ints, objects that hold one number, by which the tests tell the values apart.
// They are never put in a list or an array, where a build with `ECO_HEAP_VALIDATE` can reject a boxed Int.
//
// What the tests establish:
//
// - `RootedSlots`: after 100 values are cut to 40 and filled up to 100 again, three minor collections and a major one
//   leave every value right. Truncating to 0 leaves the list empty.
// - `RootedElems`: after 50 boxed and raw Ints in turn are cut to 21 and then 20, ten boxed ones are added, and `set`
//   replaces one boxed and one raw element, the same collections leave every value and kind right. Truncating to 0
//   leaves the list empty.
//
// Among what is not tested: whether `truncate` stops keeping the dropped values alive; a collection between a
// `truncate` and the pushes that follow it, which the tests do not force; Float and Char elements; `uniform`; an
// initial `reserve`; and several of these objects alive at once.

#include "RootedSlotsTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

namespace {

/// Returns the number in the boxed Int that `p` refers to. `p` must refer to an `ElmInt`, which is not checked.
i64 intAt(HPointer p) { return static_cast<ElmInt*>(Allocator::instance().resolve(p))->value; }

/// Checks the size of a `RootedSlots` after it is cut from 100 values to 40, its size and all its values after 60 more
/// are pushed and collections have run, and that truncating it to 0 leaves it empty.
void test_rooted_slots_truncate() {
    Allocator& a = initAllocator();
    alloc::RootedSlots slots;
    for (i64 i = 0; i < 100; ++i) slots.push(alloc::allocInt(i));
    slots.truncate(40);
    TEST_ASSERT(slots.size() == 40);
    for (i64 i = 0; i < 60; ++i) slots.push(alloc::allocInt(1000 + i));
    for (int round = 0; round < 3; ++round) {
        for (int g = 0; g < 200; ++g) alloc::allocInt(g);  // Garbage, so that the minor has dead objects.
        a.minorGC();
    }
    a.majorGC();
    TEST_ASSERT(slots.size() == 100);
    for (size_t i = 0; i < 40; ++i) TEST_ASSERT(intAt(slots[i]) == static_cast<i64>(i));
    for (size_t i = 40; i < 100; ++i) TEST_ASSERT(intAt(slots[i]) == static_cast<i64>(1000 + i - 40));
    slots.truncate(0);
    TEST_ASSERT(slots.empty());
}

/// Checks the size of a `RootedElems` after each of two cuts, the second of which drops one boxed element. Then checks
/// its size and all its values and kinds after ten more boxed elements are pushed, two elements are replaced and
/// collections have run, and that truncating it to 0 leaves it empty.
///
/// `set` takes no kind, so the boxed element is given a new heap value and the raw one new bits.
void test_rooted_elems_truncate_and_set() {
    Allocator& a = initAllocator();
    alloc::RootedElems elems;
    // Even indices are boxed Ints and odd ones raw Ints.
    for (i64 i = 0; i < 50; ++i) {
        if (i % 2 == 0) {
            Unboxable u;
            u.p = alloc::allocInt(i);
            elems.push(u, 0);
        } else {
            elems.push(alloc::unboxedInt(i), 1);
        }
    }
    elems.truncate(21);  // The last element kept, 20, is boxed.
    TEST_ASSERT(elems.size() == 21);
    elems.truncate(20);  // The last element kept, 19, is raw.
    TEST_ASSERT(elems.size() == 20);
    for (i64 i = 20; i < 30; ++i) {
        Unboxable u;
        u.p = alloc::allocInt(2000 + i);
        elems.push(u, 0);
    }
    {
        Unboxable u;
        u.p = alloc::allocInt(-4);
        elems.set(4, u);
    }
    elems.set(5, alloc::unboxedInt(-5));
    for (int round = 0; round < 3; ++round) {
        for (int g = 0; g < 200; ++g) alloc::allocInt(g);
        a.minorGC();
    }
    a.majorGC();
    TEST_ASSERT(elems.size() == 30);
    for (size_t i = 0; i < 20; ++i) {
        i64 expected = static_cast<i64>(i);
        if (i == 4) expected = -4;
        if (i == 5) expected = -5;
        if (i % 2 == 0) {
            TEST_ASSERT(elems.kind(i) == 0);
            TEST_ASSERT(intAt(elems.get(i).p) == expected);
        } else {
            TEST_ASSERT(elems.kind(i) == 1);
            TEST_ASSERT(elems.get(i).i == expected);
        }
    }
    for (size_t i = 20; i < 30; ++i) {
        TEST_ASSERT(elems.kind(i) == 0);
        TEST_ASSERT(intAt(elems.get(i).p) == static_cast<i64>(2000 + i));
    }
    elems.truncate(0);
    TEST_ASSERT(elems.empty());
}

}  // namespace

void registerRootedSlotsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("RootedSlots truncate keeps the rest rooted across collections",
                                test_rooted_slots_truncate));
    suite.add(Testing::TestCase("RootedElems truncate and set keep kinds and roots across collections",
                                test_rooted_elems_truncate_and_set));
}
