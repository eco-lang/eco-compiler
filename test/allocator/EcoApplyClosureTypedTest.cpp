// Tests of `eco_apply_closure_typed`, which applies a closure to arguments that the caller holds as raw words.
//
// Each argument is one 64-bit word, and an `EvalParamLayout` gives the kind of each: a heap word (boxed), or the bits
// of an Int, Float or Char. The closure has a kind of its own for each of its slots, and the function that it runs, its
// evaluator, reads each word as its slot's kind says. Where a raw argument meets a boxed slot, the runtime must first
// make a heap object holding the value (a box). Where the two kinds agree, the argument must arrive without conversion.
// A mistake could make the evaluator follow the bits of a number as a pointer, or make the runtime allocate an object
// for nothing.
//
// The closures capture nothing and are made with `eco_alloc_closure_fn`, which marks every slot boxed. Two evaluators
// record what they receive: `mock_recording_evaluator` expects boxed arguments and `mock_typed_evaluator` raw ones.
// By default the runtime aborts a program that makes a box. test/main.cpp permits boxes for unit tests, and the tests
// that box an argument or pass a boxed Int rely on that.
//
// What the tests establish:
//   - Boxed slots given a raw Int, Float and Char and a boxed Int: the evaluator receives an object of the right tag
//     and value for each, and the word of the boxed Int is unchanged.
//   - A null layout with two boxed Ints: both words arrive unchanged.
//   - No arguments: the evaluator is not called, and the result is not the zero word.
//   - Slots marked Int, Float and Char, given arguments of those kinds: the evaluator receives the raw values, and the
//     call allocates nothing.
//   - Boxed slots given the same three kinds: the call allocates at least three objects. This is the control for the
//     test before it.
//
// The two allocation counts are compared only in builds with `ENABLE_GC_STATS`.
//
// Among what is not tested: closures with captured values, too many arguments, too few arguments other than none,
// evaluators that return a raw value, a boxed argument for a raw slot, and a collection during the call.

#include "EcoApplyClosureTypedTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <cstdint>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Storage for an `EvalParamLayout` with up to `MaxN` kinds, which can be a local variable.
///
/// `EvalParamLayout` ends in an array of unspecified length, so it has no room for kinds of its own. The 4 is the size
/// of the fields before that array. With a smaller buffer the last kinds would lie outside it, and the runtime could
/// read some other value as a kind, such as 0, which would pass a raw argument to the evaluator as a heap word.
template <unsigned MaxN>
struct LayoutStorage {
    alignas(EvalParamLayout) unsigned char buf[4 + MaxN] = {};

    /// Returns the layout held here. The pointer is valid as long as this object is.
    EvalParamLayout* layout() {
        return reinterpret_cast<EvalParamLayout*>(buf);
    }

    /// Returns storage holding a layout with the parameter kinds `kinds` (`ParamKind` values) and result kind 0.
    /// There must be at most `MaxN` of them, which is not checked.
    static LayoutStorage build(std::initializer_list<unsigned char> kinds) {
        LayoutStorage s;
        EvalParamLayout* l = s.layout();
        l->num_params = static_cast<unsigned short>(kinds.size());
        unsigned i = 0;
        for (unsigned char k : kinds) l->kinds[i++] = k;
        return s;
    }
};

/// Returns the address of the heap object that the word `hptr` refers to, or null if `hptr` is 0 or an embedded
/// constant other than False. The address is valid until the object moves, which a later allocation may cause.
///
/// `hptr` must not be False: its constant number is 0, so the test for constants here does not recognise it.
void* hptrToRaw(uint64_t hptr) {
    if (hptr == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &hptr, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// What `mock_recording_evaluator` received since the last reset, with one array entry for each argument.
///
/// Only the value array that matches an argument's tag is written for it. The others keep 0.
struct EvalRecord {
    bool called = false;
    int n_args = 0;          ///< Set by the test: how many arguments the evaluator is to read.
    int tags[8] = {};        ///< The heap tag of the object, or -1 if `hptrToRaw` gave null.
    int64_t int_vals[8] = {};
    double  float_vals[8] = {};
    uint32_t char_vals[8] = {};
    uint64_t boxed_raw[8] = {};  ///< The argument words as received.
};

/// The record that `mock_recording_evaluator` reads `n_args` from and writes the rest of.
EvalRecord g_record;

/// Clears `g_record`, including `n_args`.
void resetRecord() {
    g_record = EvalRecord{};
}

/// Records the first `g_record.n_args` arguments, at most 8, in `g_record`, and returns the word of True.
///
/// It is an evaluator for a closure whose slots are all boxed: every argument must be a heap word.
void* mock_recording_evaluator(void* args[]) {
    g_record.called = true;
    int n = g_record.n_args;
    for (int i = 0; i < n && i < 8; ++i) {
        uint64_t raw = reinterpret_cast<uint64_t>(args[i]);
        g_record.boxed_raw[i] = raw;
        void* p = hptrToRaw(raw);
        if (!p) {
            g_record.tags[i] = -1;
            continue;
        }
        Header* h = static_cast<Header*>(p) - 0;
        Header* hdr = getHeader(p);
        g_record.tags[i] = hdr->tag;
        switch (hdr->tag) {
            case Tag_Int:   g_record.int_vals[i]   = static_cast<ElmInt*>(p)->value;   break;
            case Tag_Float: g_record.float_vals[i] = static_cast<ElmFloat*>(p)->value; break;
            case Tag_Char:  g_record.char_vals[i]  = static_cast<ElmChar*>(p)->value;  break;
            default: break;
        }
    }
    return reinterpret_cast<void*>(Elm::Kernel::Export::encodeBoxedBool(true));
}

} // namespace

/// Checks that a closure with four boxed slots, applied to a raw Int, Float and Char and a boxed Int, passes its
/// evaluator objects of tag Int, Float, Char and Int with the values given, and the boxed Int by the word it was given.
/// Also checks that the evaluator's True is returned.
static void test_eco_apply_closure_typed_mixed_kinds() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    resetRecord();

    g_record.n_args = 4;
    HPtr closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_recording_evaluator), 4, /*result_kind=*/0);
    TEST_ASSERT(closure.toBits() != 0);

    uint64_t pre_boxed = eco_alloc_int(123).toBits();
    TEST_ASSERT(pre_boxed != 0);

    int64_t typed_args[4];
    typed_args[0] = 42;
    double f = 3.5;
    std::memcpy(&typed_args[1], &f, sizeof(double));
    typed_args[2] = static_cast<int64_t>(0x5A);
    typed_args[3] = static_cast<int64_t>(pre_boxed);

    auto layoutBuf = LayoutStorage<4>::build(
        {/*PK_Int*/1, /*PK_Float*/2, /*PK_Char*/3, /*PK_Boxed*/0});

    HPtr result = eco_apply_closure_typed(closure, typed_args, 4, layoutBuf.layout());

    TEST_ASSERT(g_record.called);
    TEST_ASSERT(g_record.n_args == 4);

    TEST_ASSERT(g_record.tags[0] == Tag_Int);
    TEST_ASSERT(g_record.int_vals[0] == 42);

    TEST_ASSERT(g_record.tags[1] == Tag_Float);
    TEST_ASSERT(g_record.float_vals[1] == 3.5);

    TEST_ASSERT(g_record.tags[2] == Tag_Char);
    TEST_ASSERT(g_record.char_vals[2] == 0x5A);

    // The words can be compared because nothing has collected, so the object has not moved.
    TEST_ASSERT(g_record.tags[3] == Tag_Int);
    TEST_ASSERT(g_record.int_vals[3] == 123);
    TEST_ASSERT(g_record.boxed_raw[3] == pre_boxed);

    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

/// Checks that with a null layout two boxed Ints reach the evaluator as the words that were passed, still holding their
/// values, and that the evaluator's True is returned.
///
/// A null layout means that every argument is boxed.
static void test_eco_apply_closure_typed_null_layout_treats_all_as_boxed() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    resetRecord();

    g_record.n_args = 2;
    HPtr closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_recording_evaluator), 2, /*result_kind=*/0);

    uint64_t a = eco_alloc_int(7).toBits();
    uint64_t b = eco_alloc_int(11).toBits();
    int64_t typed_args[2] = { static_cast<int64_t>(a), static_cast<int64_t>(b) };

    HPtr result = eco_apply_closure_typed(closure, typed_args, 2, /*args_layout=*/nullptr);

    TEST_ASSERT(g_record.called);
    TEST_ASSERT(g_record.tags[0] == Tag_Int);
    TEST_ASSERT(g_record.int_vals[0] == 7);
    TEST_ASSERT(g_record.tags[1] == Tag_Int);
    TEST_ASSERT(g_record.int_vals[1] == 11);
    TEST_ASSERT(g_record.boxed_raw[0] == a);
    TEST_ASSERT(g_record.boxed_raw[1] == b);
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

/// Checks that applying a closure to no arguments does not call its evaluator and does not return the zero word.
///
/// The runtime returns the closure itself, but the test does not compare the result with it.
static void test_eco_apply_closure_typed_zero_args() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    resetRecord();

    g_record.n_args = 0;
    HPtr closure = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_recording_evaluator), 1, /*result_kind=*/0);

    HPtr result = eco_apply_closure_typed(closure, nullptr, 0, /*args_layout=*/nullptr);
    TEST_ASSERT(result.toBits() != 0);
    TEST_ASSERT(!g_record.called);
}

namespace {

/// The Int, Float and Char that `mock_typed_evaluator` last received, and whether it was called since the last reset.
struct TypedRecord {
    bool called = false;
    int64_t  int_val   = 0;
    double   float_val = 0.0;
    uint32_t char_val  = 0;
};

/// The record that `mock_typed_evaluator` writes.
TypedRecord g_typed_record;

/// Clears `g_typed_record`.
void resetTypedRecord() {
    g_typed_record = TypedRecord{};
}

/// Records its three arguments, which must be the raw bits of an Int, a Float and a Char in that order, in
/// `g_typed_record`, and returns the word of True.
///
/// The entries of `args` are declared as pointers, as in every evaluator, but here hold the values themselves. Only the
/// low 32 bits of the Char's word are kept, so a test cannot see what the upper ones held.
void* mock_typed_evaluator(void* args[]) {
    g_typed_record.called = true;
    int64_t* slots = reinterpret_cast<int64_t*>(args);

    g_typed_record.int_val = slots[0];
    std::memcpy(&g_typed_record.float_val, &slots[1], sizeof(double));
    g_typed_record.char_val = static_cast<uint32_t>(
        static_cast<uint64_t>(slots[2]) & 0xFFFFFFFFu);

    return reinterpret_cast<void*>(Elm::Kernel::Export::encodeBoxedBool(true));
}

}  // namespace

/// Checks that raw arguments whose kinds equal those of the closure's slots reach the evaluator as raw values, and that
/// the evaluator's True is returned. With `ENABLE_GC_STATS` it also checks that the call allocates no object.
///
/// The Char is U+1F600, which does not fit in 16 bits, so one cut to a UTF-16 unit would be seen.
static void test_typed_newargs_skips_reboxing() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    resetTypedRecord();

    HPtr closure_hptr = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_typed_evaluator), 3, /*result_kind=*/0);
    TEST_ASSERT(closure_hptr.toBits() != 0);

    // `eco_alloc_closure_fn` marks every slot boxed, so the slots' kinds are set by hand.
    {
        void* p = Allocator::instance().resolve(
            closure_hptr.toHPointer());
        TEST_ASSERT(p != nullptr);
        Closure* closure = static_cast<Closure*>(p);
        // Two bits for each slot, slot 0 lowest: Int (1), Float (2), Char (3).
        closure->unboxed = 0x39;
    }

    int64_t typed_args[3];
    typed_args[0] = 7;
    double f = 1.25;
    std::memcpy(&typed_args[1], &f, sizeof(double));
    typed_args[2] = static_cast<int64_t>(0x1F600);

    auto layoutBuf = LayoutStorage<3>::build(
        {/*PK_Int*/1, /*PK_Float*/2, /*PK_Char*/3});

#if ENABLE_GC_STATS
    uint64_t before = Allocator::instance().getCombinedStats().objects_allocated;
#endif

    HPtr result = eco_apply_closure_typed(
        closure_hptr, typed_args, 3, layoutBuf.layout());

#if ENABLE_GC_STATS
    uint64_t after = Allocator::instance().getCombinedStats().objects_allocated;
#endif

    TEST_ASSERT(g_typed_record.called);
    TEST_ASSERT(g_typed_record.int_val == 7);
    TEST_ASSERT(g_typed_record.float_val == 1.25);
    TEST_ASSERT(g_typed_record.char_val == 0x1F600);

    // The evaluator allocates nothing itself, because True is an embedded constant.
#if ENABLE_GC_STATS
    TEST_ASSERT(after - before == 0);
#endif

    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

/// Checks that a raw Int, Float and Char applied to a closure whose slots are boxed return the evaluator's True and,
/// with `ENABLE_GC_STATS`, that the call allocates at least three objects.
///
/// It is the control for `test_typed_newargs_skips_reboxing`: it shows that the counter used there does see boxes. The
/// values that the evaluator receives are not checked here.
static void test_legacy_path_still_reboxes() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    resetRecord();

    g_record.n_args = 3;
    HPtr closure_hptr = eco_alloc_closure_fn(
        reinterpret_cast<void*>(&mock_recording_evaluator), 3, /*result_kind=*/0);

    int64_t typed_args[3];
    typed_args[0] = 7;
    double f = 1.25;
    std::memcpy(&typed_args[1], &f, sizeof(double));
    typed_args[2] = static_cast<int64_t>(0x58);

    auto layoutBuf = LayoutStorage<3>::build(
        {/*PK_Int*/1, /*PK_Float*/2, /*PK_Char*/3});

#if ENABLE_GC_STATS
    uint64_t before = Allocator::instance().getCombinedStats().objects_allocated;
#endif
    HPtr result = eco_apply_closure_typed(
        closure_hptr, typed_args, 3, layoutBuf.layout());
#if ENABLE_GC_STATS
    uint64_t after = Allocator::instance().getCombinedStats().objects_allocated;

    TEST_ASSERT(after - before >= 3);
#endif
    TEST_ASSERT(Elm::Kernel::Export::decodeBoxedBool(result.toBits()) == true);
}

void registerEcoApplyClosureTypedTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase(
        "eco_apply_closure_typed mixed primitive kinds",
        test_eco_apply_closure_typed_mixed_kinds));
    suite.add(Testing::TestCase(
        "eco_apply_closure_typed null layout treats all as boxed",
        test_eco_apply_closure_typed_null_layout_treats_all_as_boxed));
    suite.add(Testing::TestCase(
        "eco_apply_closure_typed zero args",
        test_eco_apply_closure_typed_zero_args));
    suite.add(Testing::TestCase(
        "typed-newargs flag skips reboxing (zero allocs)",
        test_typed_newargs_skips_reboxing));
    suite.add(Testing::TestCase(
        "legacy path still reboxes primitive args",
        test_legacy_path_still_reboxes));
}
