// A closure may be applied to more arguments than it still needs. The runtime then calls its evaluator with as many as
// it needs, and applies the rest, the trailing arguments, to the closure that the evaluator returns. Each such call is
// a stage. An evaluator may collect, so between two stages the trailing arguments can move, and each must also keep its
// kind: whether its word is a raw Int, Float or Char, or a boxed value, normally a reference into the heap. These tests
// exist because a runtime that lost track of either could hand the next stage a stale reference, or a number where it
// expects a reference.
//
// When the caller passes a layout, which gives the kind of each argument, the runtime keeps the trailing arguments
// current by rooting the caller's argument buffer in place, so a collection updates the buffer itself. For each later
// stage it builds a layout from the kinds of the arguments that are left.
//
// The fixture is two chains of hand-written evaluators, which record what they receive in the globals `g2` and `g3`.
// Every stage but the last runs a minor collection, and also a major one in the "minor+major" cases, and then returns a
// new closure that has captured that stage's arguments. The boxed arguments are boxed Ints, which compiled Elm code
// does not make; the test binary permits them. Each chain runs on the region nursery, which is the default, and on the
// legacy semi-space nursery, where a minor collection moves small objects, such as these, that survive it.
//
// What the tests establish:
//   - The two-stage cases call `eco_apply_closure_eval` for an Int result. They check that each evaluator runs once,
//     the value of every argument and capture it receives, and the result. They also check that the last stage received
//     the very word that the caller's buffer holds afterwards for the trailing boxed argument.
//   - The three-stage cases call `eco_apply_closure_typed`, whose last stage returns a Float. They check that each
//     evaluator runs once, the arguments and captures that the second and third stages receive, and that the result is
//     a boxed Float with the right value.
//   - On the legacy nursery, both fail if the trailing boxed argument did not move, since the run would then not show
//     that a moved argument is followed. On the region nursery the two-stage cases only print whether it moved,
//     and the three-stage cases do not look.
//
// Among what is not tested: whether the closure passed from one stage to the next is kept current, because no
// evaluator collects between that closure's creation and the runtime's last use of it; a null argument layout; and
// applications with too few arguments, or exactly enough, as the caller's own request.

#include "EcoApplyClosureEvalChainTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <cstdint>
#include <iostream>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Returns the address of the object that the HPointer word `hptr` refers to, or null if the word is 0 or has a
/// non-zero `constant` field. The address is valid until the next collection.
///
/// `False` has a `constant` field of 0, so it is not recognized and must not be passed.
void* hptrToRaw(uint64_t hptr) {
    if (hptr == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &hptr, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns the value of the boxed Int that the word `raw` refers to. If `raw` resolves to nothing or to another kind of
/// object, returns `bad` and sets `ok` to false; otherwise `ok` is unchanged.
///
/// A stale word is not always reported this way: its old memory may still hold the boxed Int, or a forward header that
/// leads to the moved one, and `Allocator::resolve` may stop the program instead.
int64_t boxedIntOr(uint64_t raw, int64_t bad, bool& ok) {
    void* p = hptrToRaw(raw);
    if (!p || getHeader(p)->tag != Tag_Int) {
        ok = false;
        return bad;
    }
    return static_cast<ElmInt*>(p)->value;
}

/// Sets the parameter kinds of `closure` to `bitmap`, which holds 2 bits for each parameter, the first in the lowest
/// bits, with the values of `ParamKind`. `closure` must have at most 20 parameters, as many as this field covers.
void setSlotKinds(HPtr closure, uint64_t bitmap) {
    Closure* c = static_cast<Closure*>(hptrToRaw(closure.toBits()));
    TEST_ASSERT(c != nullptr);
    c->unboxed = bitmap;
}

/// Returns the Float whose bits are held in the argument word `slot`.
double asDouble(void* slot) {
    double d;
    uint64_t bits = reinterpret_cast<uint64_t>(slot);
    std::memcpy(&d, &bits, sizeof(d));
    return d;
}

/// Runs a minor collection, followed by a major one if `major` is true.
void forceCollections(bool major) {
    Allocator& a = Allocator::instance();
    a.minorGC();
    if (major) a.majorGC();
}

// The two-stage chain. It is applied to [42, boxed 77, 2.5, 'Q', boxed 1000], and an Int result is asked for.
//
//   A: takes [Int, boxed, Float], collects, and returns B with those three arguments captured.
//   B: takes [Int, boxed, Float, Char, boxed], and returns an Int.

/// What the two evaluators of the two-stage chain received in one run, and whether A is to run a major collection.
struct TwoStageRecord {
    int a_calls = 0;
    int b_calls = 0;
    bool a_ok = true;  ///< False if A's boxed argument did not resolve to a boxed Int.
    bool b_ok = true;  ///< False if either boxed argument of B did not resolve to a boxed Int.
    int64_t a_int = 0;
    double a_float = 0;
    int64_t a_boxed_val = 0;
    uint64_t b_args[5] = {};  ///< The words B received, as they were.
    int64_t b_int = 0;
    int64_t b_cap_boxed_val = 0;
    double b_float = 0;
    uint32_t b_char = 0;
    int64_t b_trail_boxed_val = 0;
    bool major = false;  ///< Set by the test: whether A also runs a major collection.
};
/// The record of the current two-stage run. `runTwoStage` resets it.
TwoStageRecord g2;

/// Evaluates stage B: records its five arguments, and returns the sum of their values, with the Float doubled. It does
/// not allocate, so the words it records are still current when the application returns.
int64_t evalB_int(void* args[]) {
    g2.b_calls++;
    for (int i = 0; i < 5; ++i) g2.b_args[i] = reinterpret_cast<uint64_t>(args[i]);
    g2.b_int = reinterpret_cast<int64_t>(args[0]);
    g2.b_cap_boxed_val = boxedIntOr(g2.b_args[1], -1, g2.b_ok);
    g2.b_float = asDouble(args[2]);
    g2.b_char = static_cast<uint32_t>(g2.b_args[3] & 0xFFFFFFFFu);
    g2.b_trail_boxed_val = boxedIntOr(g2.b_args[4], -1, g2.b_ok);
    return g2.b_int + g2.b_cap_boxed_val + static_cast<int64_t>(g2.b_float * 2.0) +
           static_cast<int64_t>(g2.b_char) + g2.b_trail_boxed_val;
}

/// Evaluates stage A: records its arguments, collects, and returns the word of a new B closure that has captured them.
///
/// It reads its boxed argument only after collecting. That is valid because the runtime roots the array `args`.
void* evalA_returnsB(void* args[]) {
    g2.a_calls++;
    g2.a_int = reinterpret_cast<int64_t>(args[0]);
    g2.a_float = asDouble(args[2]);
    forceCollections(g2.major);
    g2.a_boxed_val = boxedIntOr(reinterpret_cast<uint64_t>(args[1]), -1, g2.a_ok);

    HPtr b = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalB_int), 5, /*K=*/PK_Int);
    // Int, boxed, Float, Char, boxed.
    setSlotKinds(b, 0x1ULL | (0x2ULL << 4) | (0x3ULL << 6));
    // The kinds of the three arguments that B captures.
    static constexpr auto kCap = makeEvalParamLayout<3>(0, {PK_Int, PK_Boxed, PK_Float});
    HPtr bp = eco_pap_extend_l(b, reinterpret_cast<uint64_t*>(args), 3, asLayout(&kCap));
    return reinterpret_cast<void*>(bp.toBits());
}

/// Runs the two-stage chain on a fresh heap, with the legacy nursery if `legacy` is true and the region nursery
/// otherwise, and checks what the stages received and the result. Stage A also runs a major collection if `major` is
/// true.
///
/// After the call it reads the argument buffer again, which `eco_apply_closure_eval` tells its callers not to do. The
/// test does so to see that the runtime updated the buffer in place.
void runTwoStage(bool legacy, bool major) {
    if (legacy) initLegacyAllocator(); else initAllocator();
    g2 = TwoStageRecord{};
    g2.major = major;

    HPtr a = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalA_returnsB), 3, /*K=*/PK_Boxed);
    // Int, boxed, Float.
    setSlotKinds(a, 0x1ULL | (0x2ULL << 4));
    // Rooted because allocating the boxed arguments below may collect.
    uint64_t a_bits = a.toBits();
    EcoRootMark mark = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&a_bits));

    int64_t typed[5];
    typed[0] = 42;
    typed[1] = 0;
    double f = 2.5;
    std::memcpy(&typed[2], &f, sizeof(f));
    typed[3] = 'Q';
    typed[4] = 0;
    typed[1] = static_cast<int64_t>(eco_alloc_int(77).toBits());
    ecoRoot1Push(reinterpret_cast<HPointer*>(&typed[1]));
    typed[4] = static_cast<int64_t>(eco_alloc_int(1000).toBits());
    ecoRootRelease(mark);
    // Nothing allocates from here to the call, so the words are current without roots.
    const uint64_t trail_before = static_cast<uint64_t>(typed[4]);

    auto layout = makeEvalParamLayout<5>(PK_Boxed, {PK_Int, PK_Boxed, PK_Float, PK_Char, PK_Boxed});
    int64_t result = -12345;
    eco_apply_closure_eval(HPtr::fromBits(a_bits), typed, 5, asLayout(&layout), &result,
                           /*desired_kind=*/PK_Int);

    TEST_ASSERT(g2.a_calls == 1);
    TEST_ASSERT(g2.b_calls == 1);
    TEST_ASSERT(g2.a_int == 42);
    TEST_ASSERT(g2.a_float == 2.5);
    TEST_ASSERT(g2.a_ok && g2.a_boxed_val == 77);
    TEST_ASSERT(g2.b_ok);
    TEST_ASSERT(g2.b_int == 42);
    TEST_ASSERT(g2.b_cap_boxed_val == 77);
    TEST_ASSERT(g2.b_float == 2.5);
    TEST_ASSERT(g2.b_char == 'Q');
    TEST_ASSERT(g2.b_trail_boxed_val == 1000);
    TEST_ASSERT(result == 42 + 77 + 5 + 'Q' + 1000);

    // B must have been given the word from the caller's buffer as the collection left it.
    TEST_ASSERT(g2.b_args[4] == static_cast<uint64_t>(typed[4]));
    const bool moved = trail_before != static_cast<uint64_t>(typed[4]);
    if (legacy) {
        if (!moved) TEST_FAIL("precondition: the legacy minor GC did not move the trailing "
                              "boxed arg, so the GC-between-stages check is vacuous");
    } else {
        std::cout << "    region nursery: trailing boxed arg "
                  << (moved ? "moved" : "did not move") << " across the stage-1 GC\n";
    }
    bool ok = true;
    TEST_ASSERT(boxedIntOr(static_cast<uint64_t>(typed[4]), -1, ok) == 1000 && ok);
}

// The three-stage chain. It is applied to [7, 0.5, 'z', boxed 5], and a boxed result is asked for.
//
//   A: takes [Int], collects, and returns B with that argument captured.
//   B: takes [Int, Float], collects, and returns C with both arguments captured.
//   C: takes [Int, Float, Char, boxed], and returns a Float, which the runtime boxes.
//
// The boxed argument is a trailing one in both of the first two stages, so it must survive the collections of both.

/// What the evaluators of the three-stage chain received in one run, and whether A and B are to run major collections.
/// A's own argument is not recorded; it is seen as B's capture.
struct ThreeStageRecord {
    int a_calls = 0, b_calls = 0, c_calls = 0;
    int64_t b_cap_int = 0;
    double b_float = 0;
    int64_t c_int = 0;
    double c_float = 0;
    uint32_t c_char = 0;
    int64_t c_boxed_val = 0;
    bool c_ok = true;  ///< False if C's boxed argument did not resolve to a boxed Int.
    bool major = false;  ///< Set by the test: whether A and B also run a major collection.
};
/// The record of the current three-stage run. `runThreeStage` resets it.
ThreeStageRecord g3;

/// Evaluates stage C: records its four arguments, and returns the sum of their values.
double evalC_float(void* args[]) {
    g3.c_calls++;
    g3.c_int = reinterpret_cast<int64_t>(args[0]);
    g3.c_float = asDouble(args[1]);
    g3.c_char = static_cast<uint32_t>(reinterpret_cast<uint64_t>(args[2]) & 0xFFFFFFFFu);
    g3.c_boxed_val = boxedIntOr(reinterpret_cast<uint64_t>(args[3]), -1, g3.c_ok);
    return static_cast<double>(g3.c_int) + g3.c_float + static_cast<double>(g3.c_char) +
           static_cast<double>(g3.c_boxed_val);
}

/// Evaluates stage B: records its arguments, collects, and returns the word of a new C closure that has captured them.
void* evalB_returnsC(void* args[]) {
    g3.b_calls++;
    g3.b_cap_int = reinterpret_cast<int64_t>(args[0]);
    g3.b_float = asDouble(args[1]);
    forceCollections(g3.major);
    HPtr c = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalC_float), 4, /*K=*/PK_Float);
    // Int, Float, Char, boxed.
    setSlotKinds(c, 0x1ULL | (0x2ULL << 2) | (0x3ULL << 4));
    // The kinds of the two arguments that C captures.
    static constexpr auto kCap = makeEvalParamLayout<2>(0, {PK_Int, PK_Float});
    return reinterpret_cast<void*>(
        eco_pap_extend_l(c, reinterpret_cast<uint64_t*>(args), 2, asLayout(&kCap)).toBits());
}

/// Evaluates stage A: counts the call, collects, and returns the word of a new B closure that has captured its
/// argument.
void* evalA_returnsBC(void* args[]) {
    g3.a_calls++;
    forceCollections(g3.major);
    HPtr b = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalB_returnsC), 2, /*K=*/PK_Boxed);
    // Int, Float.
    setSlotKinds(b, 0x1ULL | (0x2ULL << 2));
    // The kind of the argument that B captures.
    static constexpr auto kCap = makeEvalParamLayout<1>(0, {PK_Int});
    return reinterpret_cast<void*>(
        eco_pap_extend_l(b, reinterpret_cast<uint64_t*>(args), 1, asLayout(&kCap)).toBits());
}

/// Runs the three-stage chain on a fresh heap, with the legacy nursery if `legacy` is true and the region nursery
/// otherwise, and checks what the second and third stages received and the result. Stages A and B also run a major
/// collection if `major` is true.
void runThreeStage(bool legacy, bool major) {
    if (legacy) initLegacyAllocator(); else initAllocator();
    g3 = ThreeStageRecord{};
    g3.major = major;

    HPtr a = eco_alloc_closure_fn(reinterpret_cast<void*>(&evalA_returnsBC), 1, /*K=*/PK_Boxed);
    setSlotKinds(a, 0x1ULL);   // Int.
    uint64_t a_bits = a.toBits();

    int64_t typed[4];
    typed[0] = 7;
    double f = 0.5;
    std::memcpy(&typed[1], &f, sizeof(f));
    typed[2] = 'z';
    typed[3] = 0;
    EcoRootMark mark = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&a_bits));
    typed[3] = static_cast<int64_t>(eco_alloc_int(5).toBits());
    ecoRootRelease(mark);
    const uint64_t trail_before = static_cast<uint64_t>(typed[3]);

    auto layout = makeEvalParamLayout<4>(PK_Boxed, {PK_Int, PK_Float, PK_Char, PK_Boxed});
    HPtr result = eco_apply_closure_typed(HPtr::fromBits(a_bits), typed, 4, asLayout(&layout));

    TEST_ASSERT(g3.a_calls == 1);
    TEST_ASSERT(g3.b_calls == 1);
    TEST_ASSERT(g3.c_calls == 1);
    TEST_ASSERT(g3.b_cap_int == 7);
    TEST_ASSERT(g3.b_float == 0.5);
    TEST_ASSERT(g3.c_int == 7);
    TEST_ASSERT(g3.c_float == 0.5);
    TEST_ASSERT(g3.c_char == 'z');
    TEST_ASSERT(g3.c_ok && g3.c_boxed_val == 5);

    void* rp = hptrToRaw(result.toBits());
    TEST_ASSERT(rp != nullptr);
    TEST_ASSERT(getHeader(rp)->tag == Tag_Float);
    TEST_ASSERT(static_cast<ElmFloat*>(rp)->value == 7.0 + 0.5 + 'z' + 5.0);

    const bool moved = trail_before != static_cast<uint64_t>(typed[3]);
    if (legacy && !moved) {
        TEST_FAIL("precondition: the legacy minor GC did not move the trailing boxed arg, "
                  "so the GC-between-stages check is vacuous");
    }
}

// Each test opens a `G1SyntheticHeapScope`, in which `validateListSlotKind` and `validateCanonicalKinds` check nothing.
// Neither looks inside a closure or a boxed primitive, so the scope makes no difference to the objects that these tests
// make.

/// Runs the two-stage chain on the region nursery, with a minor collection in stage A.
void test_two_stage_region_minor()       { G1SyntheticHeapScope g1Synthetic; runTwoStage(false, false); }
/// Runs the two-stage chain on the region nursery, with a minor and a major collection in stage A.
void test_two_stage_region_minor_major() { G1SyntheticHeapScope g1Synthetic; runTwoStage(false, true); }
/// Runs the two-stage chain on the legacy nursery, with a minor collection in stage A.
void test_two_stage_legacy_minor()       { G1SyntheticHeapScope g1Synthetic; runTwoStage(true, false); }
/// Runs the two-stage chain on the legacy nursery, with a minor and a major collection in stage A.
void test_two_stage_legacy_minor_major() { G1SyntheticHeapScope g1Synthetic; runTwoStage(true, true); }
/// Runs the three-stage chain on the region nursery, with a minor collection in each of stages A and B.
void test_three_stage_region_minor()       { G1SyntheticHeapScope g1Synthetic; runThreeStage(false, false); }
/// Runs the three-stage chain on the region nursery, with a minor and a major collection in each of stages A and B.
void test_three_stage_region_minor_major() { G1SyntheticHeapScope g1Synthetic; runThreeStage(false, true); }
/// Runs the three-stage chain on the legacy nursery, with a minor collection in each of stages A and B.
void test_three_stage_legacy_minor()       { G1SyntheticHeapScope g1Synthetic; runThreeStage(true, false); }
/// Runs the three-stage chain on the legacy nursery, with a minor and a major collection in each of stages A and B.
void test_three_stage_legacy_minor_major() { G1SyntheticHeapScope g1Synthetic; runThreeStage(true, true); }

} // namespace

void registerEcoApplyClosureEvalChainTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 two-stage over-saturated eval, Int result, minor GC (region)",
        test_two_stage_region_minor));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 two-stage over-saturated eval, Int result, minor+major GC (region)",
        test_two_stage_region_minor_major));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 two-stage over-saturated eval, Int result, minor GC (legacy)",
        test_two_stage_legacy_minor));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 two-stage over-saturated eval, Int result, minor+major GC (legacy)",
        test_two_stage_legacy_minor_major));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 three-stage over-saturated apply, boxed Float result, minor GC (region)",
        test_three_stage_region_minor));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 three-stage over-saturated apply, boxed Float result, minor+major GC (region)",
        test_three_stage_region_minor_major));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 three-stage over-saturated apply, boxed Float result, minor GC (legacy)",
        test_three_stage_legacy_minor));
    suite.add(Testing::TestCase(
        "RUNTIME_CLOSURE_004 three-stage over-saturated apply, boxed Float result, minor+major GC (legacy)",
        test_three_stage_legacy_minor_major));
}
