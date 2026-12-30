// Kernel C++ code builds and transforms Elm lists with the functions of `ListOps.hpp`. If one of them dropped, repeated
// or misplaced an element, the program would carry on with a wrong list. These tests check some of those functions
// against an answer worked out without them, often with a `std::vector`.
//
// Each test is a rapidcheck property. It starts with `initAllocator`, which replaces the heap, so each iteration builds
// its own lists. Most tests generate a vector of Ints, which may be empty, and turn it into a list of raw Ints with
// `alloc::listFromInts`. No test in this file sets `eco_g_list_chunks`. While it is false, its initial value, that list
// is made of list cells, one per element, and not of chunk views. Lists are read back with `ListOps::toIntVector`.
//
// Only the two collection tests root a list, and only the one they read back. `test_append_concatenates` and
// `test_appended_list_survives_gc` hold an unrooted list while they build a second one, so building it must not
// collect.
//
// The Ints in the generated vectors are asked for from [-1000, 1000), but rapidcheck scales a range from its lower end
// by the generator size. At 50, the runner's default maximum size, no such Int is above 0. A positive one needs a
// larger `--max-size`.
//
// What the tests establish:
//
// - `isEmpty` is true for `[]` and false for a one-element list.
// - `length` is 0 for `[]`, and otherwise the number of elements put in.
// - `range` gives the Ints from `low` to `high`, both included, and `[]` when `high` is `low - 1`.
// - `sum` is 0 for `[]`, and otherwise equal to the total of the vector.
// - `reverse` gives the elements in reverse order, and applied twice gives the original order. `[]` stays `[]`.
// - `append` gives the elements of the left list and then those of the right, also when the left is `[]`.
// - `take` gives the first `n` elements, for `n` from 0 to at most the length. At the default size `n` is at most half
//   the length, rounded up.
// - `filter` keeps the elements above 0, in order. At the default size there are none, so the right answer is always
//   `[]`.
// - `sort` puts Ints in ascending order, and `[]` stays `[]`.
// - A rooted list, and a rooted result of `append`, hold the same elements after one minor collection.
//
// Among what is not tested: the other functions of `ListOps.hpp`, such as `drop`, `map` and the folds; lists of chunk
// views; elements that are boxed, Floats or Chars; `take` with a negative `n` or one above the length; a collection
// during one of the operations; and major collections.

#include "ListOpsTest.hpp"
#include "../../runtime/src/allocator/ListOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "TestHelpers.hpp"
#include <rapidcheck.h>
#include <algorithm>
#include <numeric>

using namespace Elm;

// ============================================================================
// isEmpty Tests
// ============================================================================

/// Checks that `isEmpty` is true for `[]`.
static void test_isEmpty_nil() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("isEmpty returns true for nil", []() {
        initAllocator();

        HPointer nil = alloc::listNil();
        RC_ASSERT(ListOps::isEmpty(nil) == true);
    });
}

/// Checks that `isEmpty` is false for a list of one raw Int.
static void test_isEmpty_cons() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("isEmpty returns false for cons", []() {
        initAllocator();

        i64 n = *rc::gen::arbitrary<i64>();
        HPointer list = alloc::cons(alloc::unboxedInt(n), alloc::listNil(), false);

        RC_ASSERT(ListOps::isEmpty(list) == false);
    });
}

// ============================================================================
// Length Tests
// ============================================================================

/// Checks that the length of `[]` is 0.
static void test_length_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("length of empty list is 0", []() {
        initAllocator();

        HPointer nil = alloc::listNil();
        RC_ASSERT(ListOps::length(nil) == 0);
    });
}

/// Checks that the length of a list is the size of the vector it was built from.
static void test_length_matches_input() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("length matches number of elements", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);

        RC_ASSERT(ListOps::length(list) == static_cast<i64>(nums.size()));
    });
}

// ============================================================================
// Range Tests
// ============================================================================

/// Checks that `range(low, high)` has `high - low + 1` elements, starting at `low` and rising by 1.
///
/// `low` is asked for from [-100, 100) and `high` from [low, low + 50), so the range is never empty. At the default
/// maximum size, `low` is not above 0 and `high` is at most about 25 above it.
static void test_range_creates_sequence() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("range creates ascending sequence", []() {
        initAllocator();

        i64 low = *rc::gen::inRange<i64>(-100, 100);
        i64 high = *rc::gen::inRange<i64>(low, low + 50);

        HPointer list = ListOps::range(low, high);
        std::vector<i64> vec = ListOps::toIntVector(list);

        RC_ASSERT(vec.size() == static_cast<size_t>(high - low + 1));

        for (size_t i = 0; i < vec.size(); ++i) {
            RC_ASSERT(vec[i] == low + static_cast<i64>(i));
        }
    });
}

/// Checks that `range(low, low - 1)` is `[]`. No larger gap between the bounds is tried.
static void test_range_empty_when_low_greater() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("range is empty when low > high", []() {
        initAllocator();

        i64 low = *rc::gen::inRange<i64>(1, 100);
        i64 high = low - 1;

        HPointer list = ListOps::range(low, high);
        RC_ASSERT(ListOps::isEmpty(list));
    });
}

// ============================================================================
// Sum Tests
// ============================================================================

/// Checks that the sum of `[]` is 0.
static void test_sum_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("sum of empty list is 0", []() {
        initAllocator();

        HPointer nil = alloc::listNil();
        RC_ASSERT(ListOps::sum(nil) == 0);
    });
}

/// Checks that the sum of a list is what `std::accumulate` gives for the same Ints.
static void test_sum_matches_std() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("sum matches std::accumulate", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        i64 actual = ListOps::sum(list);
        i64 expected = std::accumulate(nums.begin(), nums.end(), i64(0));

        RC_ASSERT(actual == expected);
    });
}

// ============================================================================
// Reverse Tests
// ============================================================================

/// Checks that the reverse of `[]` is `[]`.
static void test_reverse_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("reverse of empty is empty", []() {
        initAllocator();

        HPointer nil = alloc::listNil();
        HPointer rev = ListOps::reverse(nil);
        RC_ASSERT(ListOps::isEmpty(rev));
    });
}

/// Checks that reversing a list twice gives the original elements in the original order. A `reverse` that did nothing
/// would pass; `test_reverse_reverses_order` checks the order after one reversal.
static void test_reverse_twice_is_identity() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("reverse(reverse(list)) == list", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        HPointer rev1 = ListOps::reverse(list);
        HPointer rev2 = ListOps::reverse(rev1);

        std::vector<i64> doubled = ListOps::toIntVector(rev2);

        RC_ASSERT(nums == doubled);
    });
}

/// Checks that the reverse of a list has the order that `std::reverse` gives the same Ints.
static void test_reverse_reverses_order() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("reverse reverses element order", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        HPointer rev = ListOps::reverse(list);

        std::vector<i64> reversed = ListOps::toIntVector(rev);
        std::vector<i64> expected = nums;
        std::reverse(expected.begin(), expected.end());

        RC_ASSERT(reversed == expected);
    });
}

// ============================================================================
// Append Tests
// ============================================================================

/// Checks that appending a list to `[]` gives the elements of that list. It does not check that the result is the same
/// object.
static void test_append_empty_left() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with empty left returns right", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer nil = alloc::listNil();
        HPointer list = alloc::listFromInts(nums);
        HPointer result = ListOps::append(nil, list);

        RC_ASSERT(ListOps::toIntVector(result) == nums);
    });
}

/// Checks that `append` gives the elements of the first list followed by those of the second. Either may be empty, but
/// neither is made so on purpose.
static void test_append_concatenates() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append concatenates lists", []() {
        initAllocator();

        std::vector<i64> a = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );
        std::vector<i64> b = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer listA = alloc::listFromInts(a);
        HPointer listB = alloc::listFromInts(b);
        HPointer result = ListOps::append(listA, listB);

        std::vector<i64> expected = a;
        expected.insert(expected.end(), b.begin(), b.end());

        RC_ASSERT(ListOps::toIntVector(result) == expected);
    });
}

// ============================================================================
// Take Tests
// ============================================================================

/// Checks that taking 0 elements gives `[]`.
static void test_take_zero() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("take 0 gives empty list", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        HPointer result = ListOps::take(0, list);

        RC_ASSERT(ListOps::isEmpty(result));
    });
}

/// Checks that `take` gives the first `n` elements, where `n` is asked for from 0 to the length, both included. At the
/// default maximum size `n` reaches only about half the length. An iteration that generates an empty vector checks
/// nothing.
static void test_take_partial() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("take n gives first n elements", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );
        if (nums.empty()) return;

        size_t n = *rc::gen::inRange<size_t>(0, nums.size() + 1);

        HPointer list = alloc::listFromInts(nums);
        HPointer result = ListOps::take(static_cast<i64>(n), list);

        std::vector<i64> expected(nums.begin(), nums.begin() + std::min(n, nums.size()));
        RC_ASSERT(ListOps::toIntVector(result) == expected);
    });
}

// ============================================================================
// Filter Tests
// ============================================================================

/// Checks that `filter` with the test "above 0" keeps what `std::copy_if` keeps. At the default maximum size no element
/// is above 0, so this shows only that every element is dropped.
static void test_filter_positive() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("filter positive numbers", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        auto isPositive = [](Unboxable val, bool) { return val.i > 0; };
        HPointer result = ListOps::filter(isPositive, list);

        std::vector<i64> expected;
        std::copy_if(nums.begin(), nums.end(), std::back_inserter(expected),
                     [](i64 n) { return n > 0; });

        RC_ASSERT(ListOps::toIntVector(result) == expected);
    });
}

// ============================================================================
// Sort Tests
// ============================================================================

/// Checks that sorting `[]` gives `[]`.
static void test_sort_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("sort of empty is empty", []() {
        initAllocator();

        HPointer nil = alloc::listNil();
        HPointer result = ListOps::sort(nil);

        RC_ASSERT(ListOps::isEmpty(result));
    });
}

/// Checks that `sort` gives the order that `std::sort` gives the same Ints.
static void test_sort_orders_elements() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("sort orders elements ascending", []() {
        initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);
        HPointer result = ListOps::sort(list);

        std::vector<i64> expected = nums;
        std::sort(expected.begin(), expected.end());

        RC_ASSERT(ListOps::toIntVector(result) == expected);
    });
}

// ============================================================================
// GC Survival Tests
// ============================================================================

/// Checks that a list held in a registered root reads back the same after one minor collection. It does not check
/// whether the collection moved anything.
static void test_list_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("list survives GC", []() {
        auto& alloc = initAllocator();

        std::vector<i64> nums = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer list = alloc::listFromInts(nums);

        alloc.getRootSet().addRoot(&list);

        alloc.minorGC();

        RC_ASSERT(ListOps::toIntVector(list) == nums);

        alloc.getRootSet().removeRoot(&list);
    });
}

/// Checks that the result of `append`, held in a registered root, reads back as both lists joined after one minor
/// collection. The two lists it was made from are not rooted.
static void test_appended_list_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("appended list survives GC", []() {
        auto& alloc = initAllocator();

        std::vector<i64> a = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );
        std::vector<i64> b = *rc::gen::container<std::vector<i64>>(
            rc::gen::inRange<i64>(-1000, 1000)
        );

        HPointer listA = alloc::listFromInts(a);
        HPointer listB = alloc::listFromInts(b);
        HPointer combined = ListOps::append(listA, listB);

        alloc.getRootSet().addRoot(&combined);

        alloc.minorGC();

        std::vector<i64> expected = a;
        expected.insert(expected.end(), b.begin(), b.end());

        RC_ASSERT(ListOps::toIntVector(combined) == expected);

        alloc.getRootSet().removeRoot(&combined);
    });
}

// ============================================================================
// Test Registration
// ============================================================================

/// Adds the tests of this file to `suite`.
void registerListOpsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("ListOps::isEmpty for nil", test_isEmpty_nil));
    suite.add(Testing::TestCase("ListOps::isEmpty for cons", test_isEmpty_cons));

    suite.add(Testing::TestCase("ListOps::length of empty", test_length_empty));
    suite.add(Testing::TestCase("ListOps::length matches input", test_length_matches_input));

    suite.add(Testing::TestCase("ListOps::range creates sequence", test_range_creates_sequence));
    suite.add(Testing::TestCase("ListOps::range empty when low > high", test_range_empty_when_low_greater));

    suite.add(Testing::TestCase("ListOps::sum of empty", test_sum_empty));
    suite.add(Testing::TestCase("ListOps::sum matches std", test_sum_matches_std));

    suite.add(Testing::TestCase("ListOps::reverse of empty", test_reverse_empty));
    suite.add(Testing::TestCase("ListOps::reverse twice is identity", test_reverse_twice_is_identity));
    suite.add(Testing::TestCase("ListOps::reverse reverses order", test_reverse_reverses_order));

    suite.add(Testing::TestCase("ListOps::append with empty left", test_append_empty_left));
    suite.add(Testing::TestCase("ListOps::append concatenates", test_append_concatenates));

    suite.add(Testing::TestCase("ListOps::take zero", test_take_zero));
    suite.add(Testing::TestCase("ListOps::take partial", test_take_partial));

    suite.add(Testing::TestCase("ListOps::filter positive", test_filter_positive));

    suite.add(Testing::TestCase("ListOps::sort of empty", test_sort_empty));
    suite.add(Testing::TestCase("ListOps::sort orders elements", test_sort_orders_elements));

    suite.add(Testing::TestCase("ListOps: list survives GC", test_list_survives_gc));
    suite.add(Testing::TestCase("ListOps: appended list survives GC", test_appended_list_survives_gc));
}
