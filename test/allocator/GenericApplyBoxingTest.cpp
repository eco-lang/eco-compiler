// A closure may hold an Int as a raw 64-bit number in one slot and a heap word in the next, and its evaluator, the
// function that does the closure's work, receives every slot as one untyped word. If the runtime and the evaluator
// disagree about a slot, a number is followed as a pointer or a pointer is compared as a number. These tests check that
// the runtime passes each slot in the form the closure declares.
//
// That form is the slot's kind, two bits which a small closure keeps in `Closure::unboxed`: 0 for boxed, meaning a heap
// word, and 1 for a raw Int. The kinds cover captured values and later arguments alike. A captured value is passed on
// as it is stored, so a raw Int reaches the evaluator raw, although some of the test names speak of boxing it. The
// arguments given to `eco_apply_closure` are all heap words.
//
// Most tests apply a two-argument closure that stands for `(==)`. The evaluators are written by hand and return a
// heap word. Three tests first capture an Int, as in `((==) 5)`, with slot 0 declared a raw Int and slot 1 boxed. The
// Ints passed as arguments are boxed, which the test program permits and the runtime by default refuses.
//
// What the tests establish:
//
// - Equal and not equal, with `mock_eq_evaluator`: capturing a raw 5 and applying the result to a boxed 5 gives True,
//   and to a boxed 7 gives False. The evaluator finds a boxed Int in slot 1. The equal case also checks the closure
//   between the two steps: one value of two, with slot 0 raw.
// - The real `==` kernel function: a captured raw 42 applied to a boxed 42 gives True, and to a boxed 99 gives False.
// - Two boxed arguments at once, to a closure with nothing captured and both slots boxed: 10 and 10 give True, 10 and
//   20 give False.
// - Seventy boxed arguments at once: each still leads to its own Int after a minor collection inside the evaluator.
//
// Among what is not tested: Float and Char slots; a boxed Int passed for a slot declared raw, which the runtime
// unboxes; an evaluator that returns a raw result; and applying fewer arguments than the closure has room for, or more.

#include "GenericApplyBoxingTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <cassert>

using namespace Elm;
using namespace Elm::TestHelpers;

/// Returns the address of the object that the heap word `hptr` refers to, or null if `hptr` is 0 or an embedded
/// constant other than False. The address is good until the object moves, which a collection may cause.
///
/// `hptr` must not be False. The test for a constant reads the field `constant`, which is 0 in False, so False would be
/// resolved as if it were an object.
static void* hptrToRaw(uint64_t hptr) {
    if (hptr == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &hptr, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Sets the slot kinds of `closure` to `kindBitmap`, two bits per slot with slot 0 lowest. Fails the test if `closure`
/// is the word 0.
///
/// Compiled code records the kinds of all the parameters when it creates a closure whose evaluator takes raw values.
/// `eco_alloc_closure_fn` leaves every slot boxed, and `eco_pap_extend_l` boxes a raw Int captured into a boxed slot.
/// Without this call it would box the captured Int, and the evaluators that expect a raw one would read a heap word as
/// the number.
static void declareSlotKinds(HPtr closure, uint64_t kindBitmap) {
    Closure* c = static_cast<Closure*>(hptrToRaw(closure.toBits()));
    TEST_ASSERT(c != nullptr);
    c->unboxed = kindBitmap;
}

/// Whether `mock_eq_evaluator` has run since `reset_tracking`.
static bool g_evaluator_called = false;
/// Whether slot 1 held a boxed Int when `mock_eq_evaluator` last ran. Slot 0 is not covered.
static bool g_args_were_valid_hptrs = false;
/// The result of the last comparison `mock_eq_evaluator` made.
static bool g_equality_result = false;

/// Compares two Ints as the evaluator of a closure whose slot 0 is a raw Int and whose slot 1 is boxed, and returns the
/// word of True or False. Records what it saw in the three flags above.
///
/// If `hptrToRaw` gives null for slot 1, no comparison is made and the result is the one already in
/// `g_equality_result`.
static void* mock_eq_evaluator(void* args[]) {
    g_evaluator_called = true;

    int64_t a = reinterpret_cast<int64_t>(args[0]);
    uint64_t b = reinterpret_cast<uint64_t>(args[1]);

    void* b_ptr = hptrToRaw(b);
    g_args_were_valid_hptrs = (b_ptr != nullptr);

    if (g_args_were_valid_hptrs) {
        ElmInt* b_int = static_cast<ElmInt*>(b_ptr);
        g_args_were_valid_hptrs = (b_int->header.tag == Tag_Int);
        g_equality_result = (a == b_int->value);
    }

    return reinterpret_cast<void*>(
        Elm::Kernel::Export::encodeBoxedBool(g_equality_result));
}

/// Clears the three flags that `mock_eq_evaluator` sets.
static void reset_tracking() {
    g_evaluator_called = false;
    g_args_were_valid_hptrs = false;
    g_equality_result = false;
}

/// Checks `((==) 5) 5`, with the first 5 captured raw and the second passed boxed.
///
/// After the capture the closure holds one value of two, and slot 0 is raw. Applying it then runs the evaluator, which
/// finds a boxed Int in slot 1 and equal numbers, and the result is True.
static void test_generic_apply_boxes_captured_unboxed_int_equal() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    reset_tracking();

    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_eq_evaluator), 2, /*result_kind=*/0);
    TEST_ASSERT(eq_closure.toBits() != 0);
    declareSlotKinds(eq_closure, /*slot0=Int, slot1=boxed*/ 1);

    uint64_t raw_5 = static_cast<uint64_t>(5);
    static constexpr auto kIntArg = makeEvalParamLayout<1>(0, {PK_Int});
    HPtr eq5_pap = eco_pap_extend_l(eq_closure, &raw_5, 1, asLayout(&kIntArg));
    TEST_ASSERT(eq5_pap.toBits() != 0);

    void* pap_ptr = hptrToRaw(eq5_pap.toBits());
    TEST_ASSERT(pap_ptr != nullptr);
    Closure* pap = static_cast<Closure*>(pap_ptr);
    TEST_ASSERT(pap->n_values == 1);
    TEST_ASSERT(pap->max_values == 2);
    TEST_ASSERT((pap->unboxed & 1) == 1);

    uint64_t boxed_5 = eco_alloc_int(5).toBits();
    TEST_ASSERT(boxed_5 != 0);

    HPtr result = eco_apply_closure(eq5_pap, &boxed_5, 1);

    TEST_ASSERT(g_evaluator_called);
    TEST_ASSERT(g_args_were_valid_hptrs);
    TEST_ASSERT(g_equality_result == true);

    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

/// Checks `((==) 5) 7`, with the 5 captured raw and the 7 passed boxed: the evaluator runs, finds a boxed Int in slot 1
/// and unequal numbers, and the result is False.
static void test_generic_apply_boxes_captured_unboxed_int_not_equal() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    reset_tracking();

    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_eq_evaluator), 2, /*result_kind=*/0);

    declareSlotKinds(eq_closure, /*slot0=Int, slot1=boxed*/ 1);

    uint64_t raw_5 = static_cast<uint64_t>(5);
    static constexpr auto kIntArg = makeEvalParamLayout<1>(0, {PK_Int});
    HPtr eq5_pap = eco_pap_extend_l(eq_closure, &raw_5, 1, asLayout(&kIntArg));

    uint64_t boxed_7 = eco_alloc_int(7).toBits();
    HPtr result = eco_apply_closure(eq5_pap, &boxed_7, 1);

    TEST_ASSERT(g_evaluator_called);
    TEST_ASSERT(g_args_were_valid_hptrs);
    TEST_ASSERT(g_equality_result == false);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == false);
}

/// Compares two Ints with `Elm_Kernel_Utils_equal`, as the evaluator of a closure whose slot 0 is a raw Int and whose
/// slot 1 is boxed, and returns the word of True or False.
///
/// It boxes slot 0, because the kernel function takes two heap words. That allocation may collect, and the copy of slot
/// 1 held here is not rooted, so the result can be trusted only if no collection happens there.
static void* real_eq_evaluator_asymmetric(void* args[]) {
    int64_t a_raw = reinterpret_cast<int64_t>(args[0]);
    uint64_t b = reinterpret_cast<uint64_t>(args[1]);
    HPtr a_boxed = eco_alloc_int(a_raw);
    HPtr result = Elm_Kernel_Utils_equal(a_boxed, HPtr::fromBits(b));
    return reinterpret_cast<void*>(result.toBits());
}

/// Compares two values with `Elm_Kernel_Utils_equal`, as the evaluator of a closure whose two slots are boxed, and
/// returns the word of True or False.
static void* real_eq_evaluator_all_boxed(void* args[]) {
    uint64_t a = reinterpret_cast<uint64_t>(args[0]);
    uint64_t b = reinterpret_cast<uint64_t>(args[1]);
    HPtr result = Elm_Kernel_Utils_equal(HPtr::fromBits(a), HPtr::fromBits(b));
    return reinterpret_cast<void*>(result.toBits());
}

/// Checks that a closure of the real `==` kernel function that has captured a raw 42 gives True for a boxed 42, and
/// that a second one like it gives False for a boxed 99.
static void test_generic_apply_with_real_kernel_equal() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();

    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&real_eq_evaluator_asymmetric), 2, /*result_kind=*/0);
    declareSlotKinds(eq_closure, /*slot0=Int, slot1=boxed*/ 1);

    uint64_t raw_42 = static_cast<uint64_t>(42);
    static constexpr auto kIntArg = makeEvalParamLayout<1>(0, {PK_Int});
    HPtr eq42_pap = eco_pap_extend_l(eq_closure, &raw_42, 1, asLayout(&kIntArg));

    uint64_t boxed_42 = eco_alloc_int(42).toBits();
    HPtr result_eq = eco_apply_closure(eq42_pap, &boxed_42, 1);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result_eq.toBits()) == true);

    // Applying a closure does not change it, so `eq42_pap` could be used again. This makes a second closure from
    // `eq_closure` instead.
    HPtr eq42_pap2 = eco_pap_extend_l(eq_closure, &raw_42, 1, asLayout(&kIntArg));
    uint64_t boxed_99 = eco_alloc_int(99).toBits();
    HPtr result_neq = eco_apply_closure(eq42_pap2, &boxed_99, 1);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result_neq.toBits()) == false);
}

/// Checks that a closure with nothing captured and two boxed slots, applied to two boxed Ints in one call, gives True
/// for 10 and 10 and False for 10 and 20. The same closure is applied both times.
static void test_generic_apply_both_args_boxed_at_callsite() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();

    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&real_eq_evaluator_all_boxed), 2, /*result_kind=*/0);

    uint64_t boxed_10 = eco_alloc_int(10).toBits();
    uint64_t boxed_10b = eco_alloc_int(10).toBits();
    uint64_t args[2] = { boxed_10, boxed_10b };

    HPtr result = eco_apply_closure(eq_closure, args, 2);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);

    uint64_t boxed_20 = eco_alloc_int(20).toBits();
    uint64_t args2[2] = { boxed_10, boxed_20 };
    HPtr result2 = eco_apply_closure(eq_closure, args2, 2);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result2.toBits()) == false);
}

/// Whether every argument was the expected Int when `eval70` last ran.
static bool g_eval70_ok = false;
/// The allocator's combined count of minor collections after the one `eval70` runs. Set only in builds with
/// `ENABLE_GC_STATS`.
[[maybe_unused]] static uint64_t g_eval70_minors = 0;

/// Allocates garbage, runs a minor collection, and then checks that argument i of 70 is a boxed Int of value 1000 + i.
/// Returns a boxed 1 if all are and a boxed 0 otherwise, and sets `g_eval70_ok` to match.
static void* eval70(void* args[]) {
    for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
    Allocator::instance().minorGC();
#if ENABLE_GC_STATS
    g_eval70_minors = Allocator::instance().getCombinedStats().minor_gc_count;
#endif
    bool ok = true;
    for (int i = 0; i < 70; ++i) {
        void* o = hptrToRaw(reinterpret_cast<uint64_t>(args[i]));
        ok = ok && o && getHeader(o)->tag == Tag_Int &&
             static_cast<ElmInt*>(o)->value == 1000 + i;
    }
    g_eval70_ok = ok;
    return reinterpret_cast<void*>(eco_alloc_int(ok ? 1 : 0).toBits());
}

/// Checks that all 70 arguments of one application can still be read after a minor collection inside the evaluator.
///
/// A root range covers at most 64 words, so the runtime must root the array it passes to the evaluator in more than one
/// range. If it rooted only the first, slots 64 to 69 would keep the addresses the Ints had before the collection.
///
/// Only `ECO_HEAP_VALIDATE` builds check for a stale word when it is resolved. In others, the forward header that the
/// collection left at the old address, if nothing has overwritten it, still leads a stale word to its Int, and the test
/// passes. The caller's `args` is rooted here as well, so the test does not show whether the runtime roots that array.
/// That a collection ran inside the evaluator is checked only in builds with `ENABLE_GC_STATS`.
static void test_generic_apply_70_args_roots_slots_beyond_64() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    HPointer c = alloc::allocClosureK(eval70, 70, PK_Boxed);
    StackRootGuard guard(&c);
    uint64_t args[70] = {0};
    const size_t saved = eco_gc_stack_range_point();
    pushRootsByKinds(args, 70, [](uint32_t) { return 0u; });
    for (int i = 0; i < 70; ++i) args[i] = eco_alloc_int(1000 + i).toBits();
#if ENABLE_GC_STATS
    const uint64_t minorsBefore = Allocator::instance().getCombinedStats().minor_gc_count;
#endif
    uint64_t cbits;
    std::memcpy(&cbits, &c, sizeof(cbits));
    HPtr result = eco_apply_closure(HPtr::fromBits(cbits), args, 70);
    eco_gc_restore_stack_range_point(saved);
#if ENABLE_GC_STATS
    TEST_ASSERT(g_eval70_minors > minorsBefore);
#endif
    TEST_ASSERT(g_eval70_ok);
    void* r = hptrToRaw(result.toBits());
    TEST_ASSERT(r && static_cast<ElmInt*>(r)->value == 1);
}

void registerGenericApplyBoxingTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase(
        "generic apply boxes captured unboxed int (equal)",
        test_generic_apply_boxes_captured_unboxed_int_equal));
    suite.add(Testing::TestCase(
        "generic apply boxes captured unboxed int (not equal)",
        test_generic_apply_boxes_captured_unboxed_int_not_equal));
    suite.add(Testing::TestCase(
        "generic apply with real Elm_Kernel_Utils_equal",
        test_generic_apply_with_real_kernel_equal));
    suite.add(Testing::TestCase(
        "generic apply both args boxed at callsite",
        test_generic_apply_both_args_boxed_at_callsite));
    suite.add(Testing::TestCase(
        "generic apply of 70 args roots slots >= 64",
        test_generic_apply_70_args_roots_slots_beyond_64));
}
