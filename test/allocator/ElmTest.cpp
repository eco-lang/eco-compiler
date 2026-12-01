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

HPointer elm_cons(HPointer head, HPointer tail) {
    auto& alloc = Allocator::instance();

    void* obj = alloc.allocate(sizeof(Cons), Tag_Cons);
    if (!obj) {
        return elm_nil();  // Allocation failed.
    }

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = 0;  // Head is boxed (pointer).
    cons->head.p = head;
    cons->tail = tail;

    return AllocatorTestAccess::toPointer(obj);
}

HPointer elm_cons_int(i64 value, HPointer tail) {
    auto& alloc = Allocator::instance();

    void* obj = alloc.allocate(sizeof(Cons), Tag_Cons);
    if (!obj) {
        return elm_nil();  // Allocation failed.
    }

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = 1;  // Head is unboxed (integer).
    cons->head.i = value;
    cons->tail = tail;

    return AllocatorTestAccess::toPointer(obj);
}

HPointer elm_reverse(HPointer list) {
    // Direct implementation: fold left, consing each element onto accumulator.
    // This avoids the complexity of generic foldl with function pointers.
    //
    // IMPORTANT: This function is GC-safe. We register local pointers as roots
    // so they get updated if GC triggers during allocation.
    auto& alloc = Allocator::instance();
    HPointer acc = elm_nil();

    // Register locals as roots so GC can update them if triggered.
    HPointer list_root = list;
    HPointer acc_root = acc;
    alloc.getRootSet().addRoot(&list_root);
    alloc.getRootSet().addRoot(&acc_root);

    while (list_root.constant != Const_Empty) {
        // Read current cons cell from root (root is always up-to-date).
        void* obj = AllocatorTestAccess::fromPointer(list_root);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        // Save unboxed flag and head VALUE (not pointer) before allocation.
        // For unboxed integers, head.i is just a value that doesn't need updating.
        u64 unboxed_flag = cons->header.unboxed;
        Unboxable head_copy = cons->head;

        // Advance list_root to next element BEFORE allocation.
        // Since list_root is a registered root, it will be updated if GC moves the object.
        list_root = cons->tail;

        // Create new cons cell - this might trigger GC!
        // After this, list_root may have been updated to point to new location.
        void* new_obj = alloc.allocate(sizeof(Cons), Tag_Cons);
        if (!new_obj) break;

        Cons* new_cons = static_cast<Cons*>(new_obj);
        new_cons->header.unboxed = unboxed_flag;  // Preserve unboxed flag.
        new_cons->head = head_copy;  // Copy head value (integer or pointer).
        new_cons->tail = acc_root;   // Use root version which may have been updated.

        acc_root = AllocatorTestAccess::toPointer(new_obj);
    }

    // Remove roots before returning.
    alloc.getRootSet().removeRoot(&acc_root);
    alloc.getRootSet().removeRoot(&list_root);

    return acc_root;
}

HPointer elm_foldl(HPointer (*func)(HPointer, HPointer), HPointer acc, HPointer list) {
    // Generic foldl - currently unused but kept for completeness.
    while (list.constant != Const_Empty) {
        void* obj = AllocatorTestAccess::fromPointer(list);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        // For generic foldl, we pass the head as-is.
        // The function must handle boxed/unboxed appropriately.
        HPointer head = cons->head.p;
        acc = func(head, acc);

        list = cons->tail;
    }
    return acc;
}

// ============================================================================
// Test Helpers
// ============================================================================

HPointer elm_list_from_ints(const std::vector<i64>& values) {
    HPointer list = elm_nil();

    // Build list in reverse order since cons prepends.
    for (auto it = values.rbegin(); it != values.rend(); ++it) {
        list = elm_cons_int(*it, list);
    }

    return list;
}

std::vector<i64> elm_list_to_ints(HPointer list) {
    std::vector<i64> result;

    while (list.constant != Const_Empty) {
        // Use readBarrier to handle forwarding pointers after GC.
        void* obj = readBarrier(list);
        if (!obj) break;

        Cons* cons = static_cast<Cons*>(obj);

        if (cons->header.unboxed & 1) {
            result.push_back(cons->head.i);
        } else {
            // Boxed value - try to extract if it's an ElmInt.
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

size_t elm_list_length(HPointer list) {
    size_t len = 0;

    while (list.constant != Const_Empty) {
        // Use readBarrier to handle forwarding pointers after GC.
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

    TEST_ASSERT(list.ptr_ind == 0);  // Not a constant.

    void* obj = AllocatorTestAccess::fromPointer(list);
    if (!obj) TEST_FAIL("fromPointer returned null");

    Cons* cons = static_cast<Cons*>(obj);
    TEST_ASSERT(cons->header.tag == Tag_Cons);
    TEST_ASSERT(cons->header.unboxed & 1);  // Head is unboxed.
    TEST_ASSERT(cons->head.i == value);
    TEST_ASSERT(cons->tail.constant == Const_Empty);
});

Testing::TestCase testElmListFromInts("List from ints has correct structure", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();
        (void)alloc;  // alloc not used directly but needed for initialization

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

    // Register as root to survive any GC during reverse.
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

        // Register as root.
        HPointer root = list;
        alloc.getRootSet().addRoot(&root);

        HPointer reversed = elm_reverse(root);

        std::vector<i64> result = elm_list_to_ints(reversed);

        // Expected: values reversed.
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

    // Register original list as root during reverse.
    HPointer root1 = list;
    alloc.getRootSet().addRoot(&root1);

    // Reverse the list (root1 keeps original alive if GC triggers).
    HPointer reversed = elm_reverse(root1);

    // Register reversed list as root.
    HPointer root2 = reversed;
    alloc.getRootSet().addRoot(&root2);

    // Remove original root - we only need the reversed list now.
    alloc.getRootSet().removeRoot(&root1);

    // Trigger minor GC twice to promote objects to old gen.
    // PROMOTION_AGE=1, so after first GC age becomes 1, and on second GC they're promoted.
    alloc.minorGC();
    alloc.minorGC();

    // Read from root2 (may have been updated by GC).
    std::vector<i64> after_minor = elm_list_to_ints(root2);
    std::vector<i64> expected = {5, 4, 3, 2, 1};
    TEST_ASSERT(after_minor == expected);

    // Now objects are in old gen, so major GC should work.
    alloc.majorGC();

    // Verify list is still intact.
    std::vector<i64> after_major = elm_list_to_ints(root2);
    TEST_ASSERT(after_major == expected);

    alloc.getRootSet().removeRoot(&root2);
});

Testing::TestCase testElmReverseLargeList("Reverse of large list is correct", []() {
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        // Create a list with 100-500 elements with random values.
        size_t size = *rc::gen::inRange<size_t>(100, 500);
        auto values = *rc::gen::container<std::vector<i64>>(
            size,
            rc::gen::arbitrary<i64>()
        );

        HPointer list = elm_list_from_ints(values);

        // Register original as root during reverse.
        HPointer root1 = list;
        alloc.getRootSet().addRoot(&root1);

        HPointer reversed = elm_reverse(root1);

        // Register reversed as root.
        HPointer root2 = reversed;
        alloc.getRootSet().addRoot(&root2);

        // Remove original root.
        alloc.getRootSet().removeRoot(&root1);

        // Verify length.
        RC_ASSERT(elm_list_length(root2) == size);

        // Verify all elements are correctly reversed.
        std::vector<i64> result = elm_list_to_ints(root2);
        RC_ASSERT(result.size() == size);

        std::vector<i64> expected = values;
        std::reverse(expected.begin(), expected.end());
        RC_ASSERT(result == expected);

        alloc.getRootSet().removeRoot(&root2);
    });
});
