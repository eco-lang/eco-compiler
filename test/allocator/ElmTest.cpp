// Code that walks one list while it allocates another goes wrong if a collection moves a cell that it refers to only by
// an unrooted word. These tests run a small list library, written directly on `Allocator::allocate`, and check the
// lists it builds and reverses.
//
// A list here is a chain of `Cons` cells that ends in the embedded constant Nil. A cell's head is either raw, with its
// bits held in the cell, or a heap word, and `header.unboxed` says which. The lists in these tests all have raw Int
// heads. `elm_reverse` keeps its place in registered roots, because each cell it allocates may start a collection.
// `elm_cons_int` and `elm_list_from_ints` root nothing, so they depend on no collection happening while a list is being
// built. Each test that allocates first resets the shared allocator with `initAllocator`, whose default configuration
// has the region nursery.
//
// What the tests establish:
//   - `elm_nil` has the constant code `Const_Empty`, and its length is 0.
//   - One cell made by `elm_cons_int` is not an embedded constant, and has the `Cons` tag, a raw head with the value
//     given, and a tail with the constant code `Const_Empty`.
//   - A list of Ints in [-100, 100), fewer than 20 of them, has the right length and gives back the same values in
//     order. At the default maximum size there are at most 10, and none is above 0.
//   - The reverse of Nil has the constant code `Const_Empty`, and the reverse of a one-element list holds its element.
//   - The reverse of 2 to 9 Ints in [-100, 100) holds them in the opposite order. At the default maximum size there are
//     at most 6, and none is above 0.
//   - The reverse of 100 to 499 generated Ints has the right length and holds them in the opposite order. At the
//     default maximum size there are at most 300.
//   - A reversed list of five Ints reads back correctly after two minor collections, and again after a major one.
//
// Among what is not tested: a collection in the middle of `elm_reverse`, which no test forces; which generation the
// cells are in after the collections; whether reversing leaves the original list unchanged; lists whose heads are heap
// words; and `elm_cons` and `elm_foldl`, which no test calls.

#include "ElmTest.hpp"
#include <cstring>
#include <rapidcheck.h>
#include "Allocator.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"

namespace Elm {

// ============================================================================
// Elm List Runtime Functions
// ============================================================================

HPointer elm_nil() {
    HPointer ptr{};
    ptr.ptr_ind = 1;
    ptr.constant = Const_Empty;
    return ptr;
}

// `head` and `tail` are not rooted here, so if the allocation collects, the new cell may hold stale words.
HPointer elm_cons(HPointer head, HPointer tail) {
    auto& alloc = Allocator::instance();

    void* obj = alloc.allocate(sizeof(Cons), Tag_Cons);
    if (!obj) {
        return elm_nil();
    }

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = 0;  // The head is a heap word.
    cons->head.p = head;
    cons->tail = tail;

    return AllocatorTestAccess::toPointer(obj);
}

// `tail` is not rooted here, so if the allocation collects, the new cell may hold a stale word.
HPointer elm_cons_int(i64 value, HPointer tail) {
    auto& alloc = Allocator::instance();

    void* obj = alloc.allocate(sizeof(Cons), Tag_Cons);
    if (!obj) {
        return elm_nil();
    }

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = 1;  // The head is a raw Int.
    cons->head.i = value;
    cons->tail = tail;

    return AllocatorTestAccess::toPointer(obj);
}

// The rest of the input and the result so far are registered as roots, so a collection during an allocation updates
// both. The head being copied is not, so if the allocation collects, a head that refers to a heap object may be stale
// by the time it is stored.
HPointer elm_reverse(HPointer list) {
    auto& alloc = Allocator::instance();
    HPointer acc = elm_nil();

    HPointer list_root = list;
    HPointer acc_root = acc;
    alloc.getRootSet().addRoot(&list_root);
    alloc.getRootSet().addRoot(&acc_root);

    while (list_root.constant != Const_Empty) {
        void* obj = AllocatorTestAccess::fromPointer(list_root);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        // Everything needed from the cell is read before the allocation, which may move the cell.
        u64 unboxed_flag = cons->header.unboxed;
        Unboxable head_copy = cons->head;

        list_root = cons->tail;

        void* new_obj = alloc.allocate(sizeof(Cons), Tag_Cons);
        if (!new_obj) break;

        Cons* new_cons = static_cast<Cons*>(new_obj);
        new_cons->header.unboxed = unboxed_flag;
        new_cons->head = head_copy;
        new_cons->tail = acc_root;

        acc_root = AllocatorTestAccess::toPointer(new_obj);
    }

    alloc.getRootSet().removeRoot(&acc_root);
    alloc.getRootSet().removeRoot(&list_root);

    return acc_root;
}

// Roots nothing, and reads the current cell again after `func` returns, so `func` must not collect. `func` is given the
// bits of the head whatever its kind: a raw head arrives as an `HPointer` that is not one, and nothing tells `func` so.
HPointer elm_foldl(HPointer (*func)(HPointer, HPointer), HPointer acc, HPointer list) {
    while (list.constant != Const_Empty) {
        void* obj = AllocatorTestAccess::fromPointer(list);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        HPointer head = cons->head.p;
        acc = func(head, acc);

        list = cons->tail;
    }
    return acc;
}

// ============================================================================
// Test Helpers
// ============================================================================

// The list built so far is not rooted, so no allocation after the first may collect.
HPointer elm_list_from_ints(const std::vector<i64>& values) {
    HPointer list = elm_nil();

    for (auto it = values.rbegin(); it != values.rend(); ++it) {
        list = elm_cons_int(*it, list);
    }

    return list;
}

// Skips a head that is a heap word for anything but an `ElmInt`, so the result can be shorter than the list. The walk
// ends without an error at a null word. A head must not be a raw Float, whose bits would be taken for a heap word, or
// an embedded constant, on which `readBarrier` asserts.
std::vector<i64> elm_list_to_ints(HPointer list) {
    std::vector<i64> result;

    while (list.constant != Const_Empty) {
        void* obj = readBarrier(list);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        if (cons->header.unboxed & 1) {
            result.push_back(cons->head.i);
        } else {
            HPointer head_ptr = cons->head.p;
            void* head_obj = readBarrier(head_ptr);
            if (head_obj) {
                Header* hdr = static_cast<Header*>(head_obj);
                if (hdr->tag == Tag_Int) {
                    ElmInt* elm_int = static_cast<ElmInt*>(head_obj);
                    result.push_back(elm_int->value);
                }
            }
        }

        list = cons->tail;
    }

    return result;
}

// The walk ends without an error at a null word.
size_t elm_list_length(HPointer list) {
    size_t len = 0;

    while (list.constant != Const_Empty) {
        void* obj = readBarrier(list);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);
        len++;
        list = cons->tail;
    }

    return len;
}

}  // namespace Elm

using namespace Elm;

// ============================================================================
// Tests
// ============================================================================

Testing::UnitTest testElmNilConstant("Nil has correct constant field", []() {
    HPointer nil = elm_nil();
    TEST_ASSERT(nil.constant == Const_Empty);
    TEST_ASSERT(elm_list_length(nil) == 0);
});

Testing::UnitTest testElmConsAllocation("Cons cell is allocated correctly", []() {
    auto& alloc = initAllocator();
    (void)alloc;

    i64 value = 42;
    HPointer list = elm_cons_int(value, elm_nil());

    TEST_ASSERT(list.ptr_ind == 0);

    void* obj = AllocatorTestAccess::fromPointer(list);
    if (!obj) TEST_FAIL("fromPointer returned null");

    Cons* cons = static_cast<Cons*>(obj);
    TEST_ASSERT(cons->header.tag == Tag_Cons);
    TEST_ASSERT(cons->header.unboxed & 1);
    TEST_ASSERT(cons->head.i == value);
    TEST_ASSERT(cons->tail.constant == Const_Empty);
});

Testing::TestCase testElmListFromInts("List from ints has correct structure", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        (void)alloc;

        size_t len = *rc::gen::inRange<size_t>(0, 20);
        std::vector<i64> values;
        values.reserve(len);
        for (size_t i = 0; i < len; i++) {
            values.push_back(*rc::gen::inRange<i64>(-100, 100));
        }

        HPointer list = elm_list_from_ints(values);

        RC_ASSERT(elm_list_length(list) == values.size());

        std::vector<i64> extracted = elm_list_to_ints(list);
        RC_ASSERT(extracted == values);
    });
});

Testing::UnitTest testElmReverseEmpty("Reverse of nil is nil", []() {
    initAllocator();

    HPointer nil = elm_nil();
    HPointer reversed = elm_reverse(nil);

    TEST_ASSERT(reversed.constant == Const_Empty);
});

Testing::UnitTest testElmReverseSingle("Reverse of [x] is [x]", []() {
    auto& alloc = initAllocator();

    i64 value = 42;
    HPointer list = elm_cons_int(value, elm_nil());

    HPointer root = list;
    alloc.getRootSet().addRoot(&root);

    HPointer reversed = elm_reverse(root);

    std::vector<i64> result = elm_list_to_ints(reversed);
    TEST_ASSERT(result.size() == 1);
    TEST_ASSERT(result[0] == value);

    alloc.getRootSet().removeRoot(&root);
});

Testing::TestCase testElmReverseMultiple("Reverse of [1,2,3,..] is [..,3,2,1]", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(2, 10);
        std::vector<i64> values;
        values.reserve(len);
        for (size_t i = 0; i < len; i++) {
            values.push_back(*rc::gen::inRange<i64>(-100, 100));
        }

        HPointer list = elm_list_from_ints(values);

        HPointer root = list;
        alloc.getRootSet().addRoot(&root);

        HPointer reversed = elm_reverse(root);

        std::vector<i64> result = elm_list_to_ints(reversed);

        std::vector<i64> expected = values;
        std::reverse(expected.begin(), expected.end());

        RC_ASSERT(result == expected);

        alloc.getRootSet().removeRoot(&root);
    });
});

Testing::UnitTest testElmReverseSurvivesGC("Reversed list survives minor and major GC", []() {
    auto& alloc = initAllocator();

    std::vector<i64> values = {1, 2, 3, 4, 5};
    HPointer list = elm_list_from_ints(values);

    HPointer root1 = list;
    alloc.getRootSet().addRoot(&root1);

    HPointer reversed = elm_reverse(root1);

    HPointer root2 = reversed;
    alloc.getRootSet().addRoot(&root2);

    // From here only the reversed list is kept alive.
    alloc.getRootSet().removeRoot(&root1);

    // The first minor collection ages the cells. The second hands them to a tenure job, which copies them to the old
    // generation; `root2` is not moved to those copies until the next collection merges the job.
    alloc.minorGC();
    alloc.minorGC();

    std::vector<i64> after_minor = elm_list_to_ints(root2);
    std::vector<i64> expected = {5, 4, 3, 2, 1};
    TEST_ASSERT(after_minor == expected);

    // A major collection merges the tenure job before it marks.
    alloc.majorGC();

    std::vector<i64> after_major = elm_list_to_ints(root2);
    TEST_ASSERT(after_major == expected);

    alloc.getRootSet().removeRoot(&root2);
});

Testing::TestCase testElmReverseLargeList("Reverse of large list is correct", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t size = *rc::gen::inRange<size_t>(100, 500);
        auto values = *rc::gen::container<std::vector<i64>>(
            size,
            rc::gen::arbitrary<i64>()
        );

        HPointer list = elm_list_from_ints(values);

        HPointer root1 = list;
        alloc.getRootSet().addRoot(&root1);

        HPointer reversed = elm_reverse(root1);

        HPointer root2 = reversed;
        alloc.getRootSet().addRoot(&root2);

        alloc.getRootSet().removeRoot(&root1);

        RC_ASSERT(elm_list_length(root2) == size);

        std::vector<i64> result = elm_list_to_ints(root2);
        RC_ASSERT(result.size() == size);

        std::vector<i64> expected = values;
        std::reverse(expected.begin(), expected.end());
        RC_ASSERT(result == expected);

        alloc.getRootSet().removeRoot(&root2);
    });
});
