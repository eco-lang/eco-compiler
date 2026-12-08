/**
 * `Elm_Kernel_List_sortBy` and `Elm_Kernel_List_sortWith` pass each element to the closure in the kind its
 * slot takes and rebuild the result from the elements in their own kinds (plans/primitive-boxing-elimination.md
 * step 1). Each case runs through DirectCall and with it disabled (the general path, `eco_apply_closure_eval`),
 * and checks the order, the result cells' kinds and the box census: no box, except the n a closure with a boxed
 * slot is owed by its ABI.
 */

#include "ListSortKernelTest.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../elm-kernel-cpp/src/DirectCall.hpp"
#include "../../elm-kernel-cpp/src/KernelExports.h"
#include "../../elm-kernel-cpp/src/core/Utils.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace Elm;

namespace {

uint64_t boxTotal() {
    uint64_t t[3];
    eco_box_census_totals(t);
    return t[0] + t[1] + t[2];
}

uint64_t encodeHP(HPointer hp) { return Kernel::Export::encode(hp); }
HPointer decodeHP(uint64_t w) { return Kernel::Export::decode(w); }

// Sets the 2-bit kinds of a closure's slots (slot i at bits 2i..2i+1).
void setSlotKinds(HPtr closure, uint64_t kinds) {
    Closure* c = static_cast<Closure*>(Kernel::Export::toPtr(closure.toBits()));
    TEST_ASSERT(c != nullptr);
    c->unboxed = kinds;
}

HPtr closureOf(void* fn, uint32_t arity, uint8_t resultKind, uint64_t slotKinds) {
    HPtr c = eco_alloc_closure_fn(fn, arity, resultKind);
    setSlotKinds(c, slotKinds);
    return c;
}

HPtr listOf(const std::vector<std::pair<Unboxable, u8>>& elems) {
    return HPtr::fromBits(encodeHP(alloc::listFromUnboxables(elems)));
}

// The elements of `list` with their kinds, first to last.
std::vector<std::pair<Unboxable, u8>> elemsOf(HPtr list) {
    std::vector<std::pair<Unboxable, u8>> out;
    for (alloc::ListCursor c(decodeHP(list.toBits())); !c.done(); c.next()) out.emplace_back(c.current(), c.currentKind());
    return out;
}

double asDouble(void* w) {
    double d;
    uint64_t bits = reinterpret_cast<uint64_t>(w);
    std::memcpy(&d, &bits, sizeof d);
    return d;
}

// Key functions, one per slot and result kind.
int64_t keyIntNegate(void** a) { return -reinterpret_cast<int64_t>(a[0]); }
double keyFloatId(void** a) { return asDouble(a[0]); }
uint32_t keyCharId(void** a) { return static_cast<uint32_t>(reinterpret_cast<uint64_t>(a[0])); }
void* keyStringId(void** a) { return a[0]; }
// A boxed slot over Int elements: the key is the Int read from its box.
int64_t keyBoxedIntNegate(void** a) {
    const ElmInt* i = static_cast<const ElmInt*>(Kernel::Export::toPtr(reinterpret_cast<uint64_t>(a[0])));
    return -i->value;
}

// Comparators: compare two Ints (descending), and a curried first stage returning the second.
void* cmpIntDesc(void** a) {
    const int64_t x = reinterpret_cast<int64_t>(a[0]), y = reinterpret_cast<int64_t>(a[1]);
    return reinterpret_cast<void*>(x > y ? Kernel::Utils::getOrderLT() : x < y ? Kernel::Utils::getOrderGT() : Kernel::Utils::getOrderEQ());
}
void* cmpCurriedStage1(void** a) {
    HPtr second = closureOf(reinterpret_cast<void*>(&cmpIntDesc), 2, 0, /*Int, Int*/ 0x5);
    static constexpr auto kInt = makeEvalParamLayout<1>(0, {PK_Int});
    uint64_t x = reinterpret_cast<uint64_t>(a[0]);
    return reinterpret_cast<void*>(eco_pap_extend_l(second, &x, 1, asLayout(&kInt)).toBits());
}

std::vector<std::pair<Unboxable, u8>> intElems(std::initializer_list<int64_t> xs) {
    std::vector<std::pair<Unboxable, u8>> v;
    for (int64_t x : xs) v.emplace_back(alloc::unboxedInt(x), 1);
    return v;
}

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

template <class F>
void bothPaths(F&& body) {
    for (bool disabled : {false, true}) {
        DirectCall::testDisabled = disabled;
        body();
    }
    DirectCall::testDisabled = false;
}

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
        TEST_ASSERT(std::isnan(got[4].first.f));   // NaN above everything (Utils::compareFloat)
    });
}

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

void testSortByBoxedSlotBoxesEachElementOnce() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        HPtr key = closureOf(reinterpret_cast<void*>(&keyBoxedIntNegate), 1, 1, /*boxed*/ 0x0);
        HPtr list = listOf(intElems({1, 3, 2}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortBy(key, list);
        // The closure's slot is boxed: its ABI is owed one box per element, and nothing else is boxed.
        TEST_ASSERT(boxTotal() - before == 3);
        expectInts(sorted, {3, 2, 1});
    });
}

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

void testSortWithCurried() {
    initAllocator();
    eco_box_census_start();
    bothPaths([] {
        // A comparator curried over two stages: DirectCall declines it, and the general path applies both.
        HPtr cmp = closureOf(reinterpret_cast<void*>(&cmpCurriedStage1), 1, 0, /*Int*/ 0x1);
        HPtr list = listOf(intElems({2, 9, 4, 7}));
        const uint64_t before = boxTotal();
        HPtr sorted = Elm_Kernel_List_sortWith(cmp, list);
        TEST_ASSERT(boxTotal() == before);
        expectInts(sorted, {9, 7, 4, 2});
    });
}

void testSortWithBoxedSlots() {
    initAllocator();
    eco_box_census_start();
    // A comparator whose slots are boxed over an Int list: two boxes per comparison (the callee's ABI), none
    // kept; the result keeps the elements unboxed. Many elements, so that the boxing collects.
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
