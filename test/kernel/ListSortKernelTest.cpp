// `List.sortBy` and `List.sortWith` call an Elm closure with elements of a list. A list holds an Int, Float or Char
// raw, and a closure may take one raw too. If the kernel made a heap object, a *box*, to carry such an element to the
// closure, the sorted list would still be right, so a check of the order alone would not notice. These tests also look
// at how the result holds its elements, and most of them count the boxes made. The test program permits boxes, which
// otherwise may abort the process (`BoxPolicy.hpp`).
//
// Each list element, closure parameter and closure result has a *kind*: 0 for a heap word, 1 for a raw Int, 2 for a raw
// Float and 3 for a raw Char. The closures here are made from C++ functions, with the kinds of their parameters set by
// hand. The box census (`eco_box_census_start`) counts the boxes. The tests turn it on and never off, which is one
// reason to run each in a process of its own.
//
// The kernels call a closure through `DirectCall` when it accepts the closure, and through `eco_apply_closure_eval`,
// the general path, when it does not. Each test sorts once with `DirectCall` allowed and once with it disabled. In an
// `ECO_HEAP_VALIDATE` build `DirectCall` accepts no closure, so both sorts take the general path.
//
// The tests keep closures and lists in variables that are not roots, across calls that may collect. That is safe only
// because each test allocates far less than the default nursery holds, so no collection is expected.
//
// What the tests establish, on each path:
// - `sortBy` with a negating key puts five Ints in descending order, holds them raw, and makes no box.
// - `sortBy` on Floats puts NaN last and keeps -0.0 ahead of a 0.0 that followed it, holds them raw, and makes no box.
// - `sortBy` on Chars orders them by code point, one of them above 0xFFFF, holds them raw, and makes no box.
// - `sortBy` on Strings makes no box and returns four elements of kind 0, the third of length 3, as "fig" is.
// - `sortBy` with a key function that takes its Int as a heap word makes exactly one box per element, and the result
//   holds the Ints raw in the right order.
// - `sortWith` with a comparator of two raw Ints gives their order, holds them raw, and makes no box.
// - `sortWith` does the same with a comparator that takes its two arguments one at a time. `DirectCall` does not accept
//   that one, so both sorts take the general path.
// - `sortWith` with a comparator that takes its Ints as heap words puts 5000 distinct Ints in order and holds them raw.
//   The boxes are not counted.
//
// Among what is not tested: a collection during a sort, the stability of `sortWith` (no list it is given has equal
// elements), the stability of `sortBy` for equal keys other than -0.0 and 0.0, the empty list, a closure that already
// holds captured arguments when the kernel is given it, a `DirectCall` through an evaluator's `sat` table (the
// evaluators here have none filled in), and whether sorting the Strings changes their order at all ("fig" is third in
// the input too).

#include "ListSortKernelTest.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../elm-kernel/src/DirectCall.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/core/Utils.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace Elm;

namespace {

/// Returns how many boxed Ints, Floats and Chars the census has counted, or 0 if it is off.
uint64_t boxTotal() {
    uint64_t t[3];
    eco_box_census_totals(t);
    return t[0] + t[1] + t[2];
}

/// Returns the 64-bit word of `hp`.
uint64_t encodeHP(HPointer hp) { return Kernel::Export::encode(hp); }
/// Returns the `HPointer` whose word is `w`.
HPointer decodeHP(uint64_t w) { return Kernel::Export::decode(w); }

/// Sets the kinds of the parameters of `closure`: bits `2i` and `2i+1` of `kinds` are the kind of parameter `i`.
///
/// `closure` must be the word of a closure with few enough parameters for its `unboxed` field to hold all their kinds.
void setSlotKinds(HPtr closure, uint64_t kinds) {
    Closure* c = static_cast<Closure*>(Kernel::Export::toPtr(closure.toBits()));
    TEST_ASSERT(c != nullptr);
    c->unboxed = kinds;
}

/// Returns a new closure over the evaluator `fn`, which takes `arity` arguments, none of them captured yet.
///
/// `slotKinds` gives the parameters' kinds as `setSlotKinds` takes them. `fn` must read its arguments in those kinds,
/// and must have the C++ return type for `resultKind`: `void*`, `int64_t`, `double` or `uint32_t` for 0 to 3. May
/// collect. The result is not rooted.
HPtr closureOf(void* fn, uint32_t arity, uint8_t resultKind, uint64_t slotKinds) {
    HPtr c = eco_alloc_closure_fn(fn, arity, resultKind);
    setSlotKinds(c, slotKinds);
    return c;
}

/// Returns the list of `elems`, each a slot value with its kind, first to last. May collect. The result is not rooted.
HPtr listOf(const std::vector<std::pair<Unboxable, u8>>& elems) {
    return HPtr::fromBits(encodeHP(alloc::listFromUnboxables(elems)));
}

/// Returns the elements of `list` with their kinds, first to last. Does not collect. An element of kind 0 is a copy of
/// its heap word, which a later collection may make stale.
std::vector<std::pair<Unboxable, u8>> elemsOf(HPtr list) {
    std::vector<std::pair<Unboxable, u8>> out;
    for (alloc::ListCursor c(decodeHP(list.toBits())); !c.done(); c.next()) out.emplace_back(c.current(), c.currentKind());
    return out;
}

/// Returns the Float whose bits are those of `w`.
double asDouble(void* w) {
    double d;
    uint64_t bits = reinterpret_cast<uint64_t>(w);
    std::memcpy(&d, &bits, sizeof d);
    return d;
}

// Key functions for `sortBy`. Each is an evaluator, which reads its one argument from `a[0]`.

/// Returns the negation of a raw Int, so that sorting by it gives descending order.
int64_t keyIntNegate(void** a) { return -reinterpret_cast<int64_t>(a[0]); }
/// Returns its argument, a raw Float.
double keyFloatId(void** a) { return asDouble(a[0]); }
/// Returns its argument, a raw Char.
uint32_t keyCharId(void** a) { return static_cast<uint32_t>(reinterpret_cast<uint64_t>(a[0])); }
/// Returns its argument, a heap word.
void* keyStringId(void** a) { return a[0]; }
/// Returns the negation of the Int in the box that its argument, a heap word, refers to.
int64_t keyBoxedIntNegate(void** a) {
    const ElmInt* i = static_cast<const ElmInt*>(Kernel::Export::toPtr(reinterpret_cast<uint64_t>(a[0])));
    return -i->value;
}

// Evaluators for comparators given to `sortWith`.

/// Compares the raw Ints `a[0]` and `a[1]` for descending order, and returns the word of an Order: LT if the first is
/// the greater.
void* cmpIntDesc(void** a) {
    const int64_t x = reinterpret_cast<int64_t>(a[0]), y = reinterpret_cast<int64_t>(a[1]);
    return reinterpret_cast<void*>(x > y ? Kernel::Utils::getOrderLT() : x < y ? Kernel::Utils::getOrderGT() : Kernel::Utils::getOrderEQ());
}
/// Returns a closure that has captured the raw Int `a[0]`, and that compares it with the next argument as `cmpIntDesc`
/// does. It is the first stage of a comparator that takes its two arguments one at a time. May collect.
void* cmpCurriedStage1(void** a) {
    HPtr second = closureOf(reinterpret_cast<void*>(&cmpIntDesc), 2, 0, /*Int, Int*/ 0x5);
    static constexpr auto kInt = makeEvalParamLayout<1>(0, {PK_Int});
    uint64_t x = reinterpret_cast<uint64_t>(a[0]);
    return reinterpret_cast<void*>(eco_pap_extend_l(second, &x, 1, asLayout(&kInt)).toBits());
}

/// Returns `xs` as raw Int slot values with their kind, ready for `listOf`.
std::vector<std::pair<Unboxable, u8>> intElems(std::initializer_list<int64_t> xs) {
    std::vector<std::pair<Unboxable, u8>> v;
    for (int64_t x : xs) v.emplace_back(alloc::unboxedInt(x), 1);
    return v;
}

/// Asserts that the elements of `list` are the Ints in `want`, in that order, and that each is held raw.
void expectInts(HPtr list, std::initializer_list<int64_t> want) {
    auto got = elemsOf(list);
    TEST_ASSERT(got.size() == want.size());
    size_t i = 0;
    for (int64_t w : want) {
        TEST_ASSERT(got[i].second == 1);
        TEST_ASSERT(got[i].first.i == w);
        ++i;
    }
}

/// Calls `body` twice, with `DirectCall` allowed and then with it disabled.
///
/// If `body` throws, as a failed `TEST_ASSERT` does, the exception passes through and `DirectCall::testDisabled` is not
/// put back to false. That member exists only where `ECO_TEST_HOOKS` is 1, so this file does not compile without it.
template <class F>
void bothPaths(F&& body) {
    for (bool disabled : {false, true}) {
        DirectCall::testDisabled = disabled;
        body();
    }
    DirectCall::testDisabled = false;
}

/// Checks that `sortBy` with a negating key sorts Ints in descending order and keeps them raw, without making a box.
void testSortByInt() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyIntNegate), 1, 1, /*Int*/ 0x1);
        HPtr list = listOf(intElems({3, 1, 2, 5, 4}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        TEST_ASSERT(boxTotal() == before);
        expectInts(sorted, {5, 4, 3, 2, 1});
    });
}

/// Checks that `sortBy` puts NaN after the other Floats and keeps a -0.0 ahead of the 0.0 that follows it, and that it
/// keeps the elements raw, without making a box.
void testSortByFloatStableAndNaN() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyFloatId), 1, 2, /*Float*/ 0x2);
        const double nan = std::nan("");
        std::vector<std::pair<Unboxable, u8>> in = {{alloc::unboxedFloat(2.5), 2}, {alloc::unboxedFloat(nan), 2},
                                                    {alloc::unboxedFloat(-0.0), 2}, {alloc::unboxedFloat(0.0), 2},
                                                    {alloc::unboxedFloat(-1.0), 2}};
        HPtr list = listOf(in);
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        TEST_ASSERT(boxTotal() == before);
        auto got = elemsOf(sorted);
        TEST_ASSERT(got.size() == 5);
        for (auto& g : got) TEST_ASSERT(g.second == 2);
        TEST_ASSERT(got[0].first.f == -1.0);
        // -0.0 and 0.0 compare equal: the stable order keeps -0.0 first.
        TEST_ASSERT(got[1].first.f == 0.0 && std::signbit(got[1].first.f));
        TEST_ASSERT(got[2].first.f == 0.0 && !std::signbit(got[2].first.f));
        TEST_ASSERT(got[3].first.f == 2.5);
        TEST_ASSERT(std::isnan(got[4].first.f));   // `Utils::compareFloat` puts NaN above every number.
    });
}

/// Checks that `sortBy` orders Chars by code point and keeps them raw, without making a box.
void testSortByChar() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyCharId), 1, 3, /*Char*/ 0x3);
        std::vector<std::pair<Unboxable, u8>> in = {{alloc::unboxedChar('c'), 3}, {alloc::unboxedChar('a'), 3},
                                                    {alloc::unboxedChar(0x1F600), 3}, {alloc::unboxedChar('b'), 3}};
        HPtr list = listOf(in);
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        TEST_ASSERT(boxTotal() == before);
        auto got = elemsOf(sorted);
        TEST_ASSERT(got.size() == 4);
        const uint32_t want[4] = {'a', 'b', 'c', 0x1F600};
        for (size_t i = 0; i < 4; ++i) TEST_ASSERT(got[i].second == 3 && got[i].first.c == want[i]);
    });
}

/// Checks that `sortBy` on Strings makes no box and returns four elements of kind 0, the third of length 3.
///
/// "fig" is the only String of length 3, but it is third in the input too, so a sort that left the list as it was would
/// pass.
void testSortByString() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyStringId), 1, 0, 0);
        std::vector<std::pair<Unboxable, u8>> in;
        for (const char* s : {"pear", "apple", "fig", "apple"}) {
            Unboxable u;
            u.p = alloc::allocStringFromUTF8(s);
            in.emplace_back(u, 0);
        }
        HPtr list = listOf(in);
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        TEST_ASSERT(boxTotal() == before);
        auto got = elemsOf(sorted);
        TEST_ASSERT(got.size() == 4);
        for (auto& g : got) TEST_ASSERT(g.second == 0);
        const HPtr str = HPtr::fromBits(encodeHP(got[2].first.p));
        TEST_ASSERT(Elm_Kernel_String_length(str) == 3);   // "fig"
    });
}

/// Checks that `sortBy` makes exactly one box per element for a key function that takes its Int as a heap word, and
/// that the result holds the Ints raw, in descending order.
void testSortByBoxedSlotBoxesEachElementOnce() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyBoxedIntNegate), 1, 1, /*boxed*/ 0x0);
        HPtr list = listOf(intElems({1, 3, 2}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        TEST_ASSERT(boxTotal() - before == 3);
        expectInts(sorted, {3, 2, 1});
    });
}

/// Checks that `sortWith` orders Ints as a comparator of two raw Ints says and keeps them raw, without making a box.
void testSortWithInt() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr cmp = closureOf(reinterpret_cast<void*>(&cmpIntDesc), 2, 0, /*Int, Int*/ 0x5);
        HPtr list = listOf(intElems({2, 9, 4, 7}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortWith(cmp, list);
        TEST_ASSERT(boxTotal() == before);
        expectInts(sorted, {9, 7, 4, 2});
    });
}

/// Checks the same as `testSortWithInt` for a comparator that takes its arguments one at a time. `DirectCall` does not
/// accept it, so both runs take the general path.
void testSortWithCurried() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr cmp = closureOf(reinterpret_cast<void*>(&cmpCurriedStage1), 1, 0, /*Int*/ 0x1);
        HPtr list = listOf(intElems({2, 9, 4, 7}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortWith(cmp, list);
        TEST_ASSERT(boxTotal() == before);
        expectInts(sorted, {9, 7, 4, 2});
    });
}

/// Checks that `sortWith` puts 5000 distinct Ints in order and keeps them raw, for a comparator that takes its
/// arguments as heap words.
///
/// The sort makes boxes for the comparator, but they are not counted. Despite the name under which the test is
/// registered, nothing here makes a collection run or checks that one did.
void testSortWithBoxedSlots() {
    initAllocator();
    eco_box_census_start();
    // Compares the Ints in the boxes that `a[0]` and `a[1]` refer to, for ascending order.
    static auto cmpBoxed = [](void** a) -> void* {
        const ElmInt* x = static_cast<const ElmInt*>(Kernel::Export::toPtr(reinterpret_cast<uint64_t>(a[0])));
        const ElmInt* y = static_cast<const ElmInt*>(Kernel::Export::toPtr(reinterpret_cast<uint64_t>(a[1])));
        return reinterpret_cast<void*>(x->value < y->value   ? Kernel::Utils::getOrderLT()
                                       : x->value > y->value ? Kernel::Utils::getOrderGT()
                                                             : Kernel::Utils::getOrderEQ());
    };
    void* (*fn)(void**) = cmpBoxed;
    bothPaths([fn] {
        HPtr cmp = closureOf(reinterpret_cast<void*>(fn), 2, 0, 0);
        std::vector<std::pair<Unboxable, u8>> in;
        // 7919 has no factor in common with 5000, so these are the numbers 0 to 4999, each once.
        for (int64_t i = 0; i < 5000; ++i) in.emplace_back(alloc::unboxedInt((i * 7919) % 5000), 1);
        HPtr list = listOf(in);
        HPtr sorted = Elm_Kernel_List_sortWith(cmp, list);
        auto got = elemsOf(sorted);
        TEST_ASSERT(got.size() == 5000);
        for (size_t i = 0; i < got.size(); ++i) TEST_ASSERT(got[i].second == 1 && got[i].first.i == static_cast<int64_t>(i));
    });
}

}  // namespace

void registerListSortKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("list-sort/sortBy-int-no-box", testSortByInt));
    suite.add(Testing::TestCase("list-sort/sortBy-float-stable-nan-no-box", testSortByFloatStableAndNaN));
    suite.add(Testing::TestCase("list-sort/sortBy-char-no-box", testSortByChar));
    suite.add(Testing::TestCase("list-sort/sortBy-string-no-box", testSortByString));
    suite.add(Testing::TestCase("list-sort/sortBy-boxed-slot-boxes-n", testSortByBoxedSlotBoxesEachElementOnce));
    suite.add(Testing::TestCase("list-sort/sortWith-int-no-box", testSortWithInt));
    suite.add(Testing::TestCase("list-sort/sortWith-curried-no-box", testSortWithCurried));
    suite.add(Testing::TestCase("list-sort/sortWith-boxed-slots-collecting", testSortWithBoxedSlots));
}
