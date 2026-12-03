/**
 * Tests for generic apply behavior with PAPs whose captures are stored
 * unboxed.
 *
 * Simulates `((==) 5)` where 5 is captured unboxed in a 2-arg PAP. Under
 * the post-Phase-D ABI, `closure->unboxed` is the wrapper's contract for
 * BOTH captures and new args: a 2-bit kind per slot. Captures stored at
 * kind=Int reach the evaluator as raw `int64_t`; new args are converted
 * by the runtime to match the slot's declared kind. There is no implicit
 * auto-boxing of captures — the mock evaluators below honour the same
 * asymmetric encoding the compiler-generated wrappers do.
 */

#include "GenericApplyBoxingTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../elm-kernel-cpp/src/KernelExports.h"
#include "../../elm-kernel-cpp/src/ExportHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <cassert>

using namespace Elm;
using namespace Elm::TestHelpers;

// Helper: convert HPointer (as uint64_t) to raw pointer.
static void* hptrToRaw(uint64_t hptr) {
    if (hptr == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &hptr, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}


// Declare the closure's full-arity slot kinds, as the compiler's papCreate
// lowering does for typed wrappers (deriveAllParamKinds). The
// asymmetric mock evaluators below model a typed wrapper whose slot 0 is
// an unboxed Int, so the create must declare it — since the pap_extend
// kind-conversion fix, extends CONVERT args to the slot's declared kind
// instead of recording the caller's encoding, so an undeclared (legacy,
// all-boxed) closure would box the captured 5 and the mock would misread.
static void declareSlotKinds(HPtr closure, uint64_t kindBitmap) {
    Closure* c = static_cast<Closure*>(hptrToRaw(closure.toBits()));
    TEST_ASSERT(c != nullptr);
    c->unboxed = kindBitmap;
}

// ============================================================================
// Mock evaluator: matches the asymmetric (Int unboxed, Int boxed) signature a
// compiler-generated wrapper for `((==) 5)` produces when slot 0 is captured
// unboxed and slot 1 arrives via the boxed-args generic-apply path. The
// runtime passes args[0] as raw i64 (per `closure->unboxed[0] = Int`) and
// args[1] as a boxed HPointer (per `closure->unboxed[1] = Boxed`).
// ============================================================================

static bool g_evaluator_called = false;
static bool g_args_were_valid_hptrs = false;
static bool g_equality_result = false;

static void* mock_eq_evaluator(void* args[]) {
    g_evaluator_called = true;

    // Slot 0: raw int64_t (unboxed capture). Slot 1: HPointer to ElmInt.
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

// Reset global tracking state.
static void reset_tracking() {
    g_evaluator_called = false;
    g_args_were_valid_hptrs = false;
    g_equality_result = false;
}

// ============================================================================
// Test: PAP with unboxed capture, saturated via eco_apply_closure
//
// Simulates: let eq = (==) in eq 5 5
// 1. papCreate with mock_eq_evaluator, arity=2, no captures
// 2. papExtend to capture unboxed i64 5 (bitmap=1) → PAP with 1 remaining
// 3. eco_apply_closure with boxed i64 5 → saturated call
// Evaluator must receive two valid boxed HPointers.
// ============================================================================

static void test_generic_apply_boxes_captured_unboxed_int_equal() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    reset_tracking();

    // Step 1: Create a closure for (==) with arity 2, no captures.
    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_eq_evaluator), 2, /*result_kind=*/0);
    TEST_ASSERT(eq_closure.toBits() != 0);
    declareSlotKinds(eq_closure, /*slot0=Int, slot1=boxed*/ 1);

    // Step 2: Partially apply with unboxed i64 value 5.
    // This simulates ((==) 5) — the 5 is stored unboxed in the PAP.
    uint64_t raw_5 = static_cast<uint64_t>(5);
    static constexpr auto kIntArg = makeEvalParamLayout<1>(0, {PK_Int});  // arg[0] is unboxed
    HPtr eq5_pap = eco_pap_extend_l(eq_closure, &raw_5, 1, asLayout(&kIntArg));
    TEST_ASSERT(eq5_pap.toBits() != 0);

    // Verify the PAP has 1 captured value, 1 remaining.
    void* pap_ptr = hptrToRaw(eq5_pap.toBits());
    TEST_ASSERT(pap_ptr != nullptr);
    Closure* pap = static_cast<Closure*>(pap_ptr);
    TEST_ASSERT(pap->n_values == 1);
    TEST_ASSERT(pap->max_values == 2);
    TEST_ASSERT((pap->unboxed & 1) == 1); // captured value is unboxed

    // Step 3: Apply with one boxed arg (already an HPointer) to saturate.
    // eco_apply_closure expects HPointer-encoded args.
    uint64_t boxed_5 = eco_alloc_int(5).toBits();
    TEST_ASSERT(boxed_5 != 0);

    HPtr result = eco_apply_closure(eq5_pap, &boxed_5, 1);

    // Verify evaluator was called and received valid boxed HPointers.
    TEST_ASSERT(g_evaluator_called);
    TEST_ASSERT(g_args_were_valid_hptrs);
    TEST_ASSERT(g_equality_result == true); // 5 == 5

    // Verify result is boxed True.
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

// ============================================================================
// Test: Same setup but with unequal values → False
// Simulates: ((==) 5) 7
// ============================================================================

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
    TEST_ASSERT(g_equality_result == false); // 5 != 7
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == false);
}

// ============================================================================
// Test: Use real Elm_Kernel_Utils_equal via a wrapper evaluator.
//
// `real_eq_evaluator_asymmetric` matches the asymmetric (Int unboxed, Int
// boxed) signature used by the papExtend tests above — the wrapper boxes
// its raw-int slot before delegating to the boxed-args runtime kernel.
// `real_eq_evaluator_all_boxed` matches the symmetric all-boxed bitmap
// (closure->unboxed = 0) used by the direct-call test below.
// ============================================================================

static void* real_eq_evaluator_asymmetric(void* args[]) {
    int64_t a_raw = reinterpret_cast<int64_t>(args[0]);
    uint64_t b = reinterpret_cast<uint64_t>(args[1]);
    HPtr a_boxed = eco_alloc_int(a_raw);
    HPtr result = Elm_Kernel_Utils_equal(a_boxed, HPtr::fromBits(b));
    return reinterpret_cast<void*>(result.toBits());
}

static void* real_eq_evaluator_all_boxed(void* args[]) {
    uint64_t a = reinterpret_cast<uint64_t>(args[0]);
    uint64_t b = reinterpret_cast<uint64_t>(args[1]);
    HPtr result = Elm_Kernel_Utils_equal(HPtr::fromBits(a), HPtr::fromBits(b));
    return reinterpret_cast<void*>(result.toBits());
}

static void test_generic_apply_with_real_kernel_equal() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();

    // Create (==) closure, capture unboxed 42, then apply boxed 42.
    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&real_eq_evaluator_asymmetric), 2, /*result_kind=*/0);
    declareSlotKinds(eq_closure, /*slot0=Int, slot1=boxed*/ 1);

    uint64_t raw_42 = static_cast<uint64_t>(42);
    static constexpr auto kIntArg = makeEvalParamLayout<1>(0, {PK_Int});
    HPtr eq42_pap = eco_pap_extend_l(eq_closure, &raw_42, 1, asLayout(&kIntArg));

    // Apply with boxed 42 → should be True.
    uint64_t boxed_42 = eco_alloc_int(42).toBits();
    HPtr result_eq = eco_apply_closure(eq42_pap, &boxed_42, 1);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result_eq.toBits()) == true);

    // Apply with boxed 99 → should be False.
    // Need a fresh PAP since the old one was consumed by saturated call.
    HPtr eq42_pap2 = eco_pap_extend_l(eq_closure, &raw_42, 1, asLayout(&kIntArg));
    uint64_t boxed_99 = eco_alloc_int(99).toBits();
    HPtr result_neq = eco_apply_closure(eq42_pap2, &boxed_99, 1);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result_neq.toBits()) == false);
}

// ============================================================================
// Test: Both args unboxed (fully generic apply, no prior papExtend)
//
// Simulates what happens when lowerGenericApply boxes both i64 args at
// codegen time and calls eco_apply_closure directly.
// ============================================================================

static void test_generic_apply_both_args_boxed_at_callsite() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();

    HPtr eq_closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&real_eq_evaluator_all_boxed), 2, /*result_kind=*/0);

    // Both args boxed by caller (as lowerGenericApply does).
    uint64_t boxed_10 = eco_alloc_int(10).toBits();
    uint64_t boxed_10b = eco_alloc_int(10).toBits();
    uint64_t args[2] = { boxed_10, boxed_10b };

    HPtr result = eco_apply_closure(eq_closure, args, 2);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);

    // Different values.
    uint64_t boxed_20 = eco_alloc_int(20).toBits();
    uint64_t args2[2] = { boxed_10, boxed_20 };
    HPtr result2 = eco_apply_closure(eq_closure, args2, 2);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result2.toBits()) == false);
}

// ============================================================================
// Test: generic apply of 70 args roots slots >= 64
// (plans/wide-object-tail-kind-words-phase-2.md 2.2, B23)
//
// eco_apply_closure reaches eco_apply_closure_eval with a 70-slot all-boxed
// layout (getAllBoxedLayout no longer clamps at 63, B19); the args buffer and
// the spliced combined_args are rooted in 64-slot chunks. The evaluator forces
// a minor GC and then checks that every arg, including slots 64..69, still
// resolves to its Int.
// ============================================================================

static bool g_eval70_ok = false;
[[maybe_unused]] static uint64_t g_eval70_minors = 0;

static void* eval70(void* args[]) {
    for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);   // churn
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
    TEST_ASSERT(g_eval70_minors > minorsBefore);   // not vacuous: a GC ran inside
#endif
    TEST_ASSERT(g_eval70_ok);
    void* r = hptrToRaw(result.toBits());
    TEST_ASSERT(r && static_cast<ElmInt*>(r)->value == 1);
}

// ============================================================================
// Registration
// ============================================================================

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
