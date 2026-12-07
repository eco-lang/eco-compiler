/**
 * Tests for the kernel root buffers `RootedSlots` and `RootedElems` (runtime/src/allocator/RootedSlots.hpp).
 *
 * `truncate` drops the tail and keeps the rest rooted: values pushed before and after a truncation survive
 * minor and major collections with their contents. `RootedElems::set` replaces an element and keeps its
 * kind, boxed or unboxed.
 */

#include "RootedSlotsTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "TestHelpers.hpp"

using namespace Elm;

namespace {

i64 intAt(HPointer p) { return static_cast<ElmInt*>(Allocator::instance().resolve(p))->value; }

void test_rooted_slots_truncate() {
    Allocator& a = initAllocator();
    alloc::RootedSlots slots;
    for (i64 i = 0; i < 100; ++i) slots.push(alloc::allocInt(i));
    slots.truncate(40);
    TEST_ASSERT(slots.size() == 40);
    for (i64 i = 0; i < 60; ++i) slots.push(alloc::allocInt(1000 + i));
    for (int round = 0; round < 3; ++round) {
        for (int g = 0; g < 200; ++g) alloc::allocInt(g);  // garbage, so the minors have work
        a.minorGC();
    }
    a.majorGC();
    TEST_ASSERT(slots.size() == 100);
    for (size_t i = 0; i < 40; ++i) TEST_ASSERT(intAt(slots[i]) == static_cast<i64>(i));
    for (size_t i = 40; i < 100; ++i) TEST_ASSERT(intAt(slots[i]) == static_cast<i64>(1000 + i - 40));
    slots.truncate(0);
    TEST_ASSERT(slots.empty());
}

void test_rooted_elems_truncate_and_set() {
    Allocator& a = initAllocator();
    alloc::RootedElems elems;
    // Alternate boxed and unboxed elements: even indices boxed Ints, odd indices raw Ints.
    for (i64 i = 0; i < 50; ++i) {
        if (i % 2 == 0) {
            Unboxable u;
            u.p = alloc::allocInt(i);
            elems.push(u, 0);
        } else {
            elems.push(alloc::unboxedInt(i), 1);
        }
    }
    elems.truncate(21);  // ends on a boxed element (index 20)
    TEST_ASSERT(elems.size() == 21);
    elems.truncate(20);  // ends on an unboxed element (index 19)
    TEST_ASSERT(elems.size() == 20);
    for (i64 i = 20; i < 30; ++i) {
        Unboxable u;
        u.p = alloc::allocInt(2000 + i);
        elems.push(u, 0);
    }
    // set keeps the kind: a boxed element gets a new pointer, an unboxed one new bits.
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
