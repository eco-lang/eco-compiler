// `composeTaggers(f, g)` makes the closure `\x -> f (g x)`. An Int or Float is meant to pass through it raw, as a plain
// number, without a heap object (a box) being made to hold it. A box made on the way need not show in the result,
// because a call to a closure with a raw parameter reads the number back out of one. It would not stop these tests
// either, since the test program permits boxes here. So the tests also compare the counts of the box census, which
// `RuntimeExports.h` describes, before and after a call.
//
// The fixture is two closures over C++ functions, each of one parameter, with their kinds set: `g` takes an Int and
// returns a Float, `x * 1.5`, and `f` takes a Float and returns an Int, `truncate (y * 2)`. A kind says how to read a
// word: `PK_Int` and `PK_Float` mean a raw number.
//
// - `testComposedKinds`: the composition of `f` and `g` has an Int parameter and an Int result. Called with 5 it
//   returns a raw Int, 15, and the census counts no box during the call.
// - `testComposedChain`: the same composition, composed with itself, returns a raw Int, 18, when called with 2, and the
//   census counts no box during the call.
//
// Among what is not tested: Char and boxed parameters and results, a box made by `composeTaggers` itself, which would
// come before the first count, closures of more than one parameter, and a collection during a call.

#include "ComposeTaggersTest.hpp"

#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/platform/ClosureCall.hpp"
#include "../allocator/TestHelpers.hpp"

#include <cstring>

using namespace Elm;
using namespace Elm::Platform;

namespace {

/// Returns `x * 1.5` for the Int `x` in `args[0]`. The evaluator, the function a closure runs, of `g : Int -> Float`.
double intToFloat(void* args[]) {
    const auto x = static_cast<int64_t>(reinterpret_cast<uint64_t>(args[0]));
    return static_cast<double>(x) * 1.5;
}

/// Returns `y * 2`, truncated towards zero, for the Float `y` whose bits are in `args[0]`. The evaluator of
/// `f : Float -> Int`.
int64_t floatToInt(void* args[]) {
    const uint64_t bits = reinterpret_cast<uint64_t>(args[0]);
    double y;
    std::memcpy(&y, &bits, sizeof y);
    return static_cast<int64_t>(y * 2);
}

/// Returns a new closure over `fn` with one parameter, of kind `paramKind`, and the result kind `resultKind`. A GC
/// point. The caller must root the result to keep it across another.
///
/// `fn` must be a function that takes a `void**` of argument words and returns the C type of `resultKind`: `int64_t`
/// for `PK_Int`, `double` for `PK_Float`. Nothing checks this.
HPointer typedClosure(void* fn, u8 paramKind, u8 resultKind) {
    HPointer cl = alloc::allocClosureK(reinterpret_cast<EvalFunction>(fn), 1, resultKind);
    alloc::setClosureParamKind(Allocator::resolveFast(cl), 0, paramKind);
    return cl;
}

/// Returns the number of Int, Float and Char boxes the census has counted, all three together. It is 0 while the census
/// is off.
uint64_t boxesSoFar() {
    uint64_t t[3];
    eco_box_census_totals(t);
    return t[0] + t[1] + t[2];
}

/// Checks the parameter and result kinds of `f` composed with `g`, and that calling it with 5 returns a raw Int, 15,
/// with no box counted during the call.
void testComposedKinds() {
    initAllocator();
    eco_box_census_start();
    HPointer g = typedClosure(reinterpret_cast<void*>(&intToFloat), PK_Int, PK_Float);
    Elm::StackRootGuard gRoot(&g);
    HPointer f = typedClosure(reinterpret_cast<void*>(&floatToInt), PK_Float, PK_Int);
    Elm::StackRootGuard fRoot(&f);
    HPointer composed = composeTaggers(f, g);
    Elm::StackRootGuard cRoot(&composed);

    TEST_ASSERT(nextParamKind(composed) == PK_Int);
    TEST_ASSERT(appliedResultKind(composed, 1) == PK_Int);

    const uint64_t before = boxesSoFar();
    const KSlot x{5, PK_Int};
    const KSlot r = callClosureK(composed, &x, 1);
    TEST_ASSERT(r.kind == PK_Int);
    TEST_ASSERT(static_cast<int64_t>(r.bits) == 15);
    TEST_ASSERT(boxesSoFar() == before);
}

/// Checks that `f` composed with `g`, composed with itself, returns a raw Int, 18, when called with 2, and that no box
/// is counted during the call.
///
/// The value changes kind at every step, Int to Float to Int to Float to Int, so it is handed on once as an Int between
/// the two inner compositions and twice as a Float inside them. The parameter kind that the outer closure declares is
/// not checked directly.
void testComposedChain() {
    initAllocator();
    eco_box_census_start();
    HPointer g = typedClosure(reinterpret_cast<void*>(&intToFloat), PK_Int, PK_Float);
    Elm::StackRootGuard gRoot(&g);
    HPointer f = typedClosure(reinterpret_cast<void*>(&floatToInt), PK_Float, PK_Int);
    Elm::StackRootGuard fRoot(&f);
    HPointer fg = composeTaggers(f, g);
    Elm::StackRootGuard fgRoot(&fg);
    HPointer twice = composeTaggers(fg, fg);
    Elm::StackRootGuard twiceRoot(&twice);

    const uint64_t before = boxesSoFar();
    const KSlot x{2, PK_Int};
    const KSlot r = callClosureK(twice, &x, 1);
    TEST_ASSERT(r.kind == PK_Int);
    TEST_ASSERT(static_cast<int64_t>(r.bits) == 18);   // 2 -> 3.0 -> 6 -> 9.0 -> 18
    TEST_ASSERT(boxesSoFar() == before);
}

}  // namespace

void registerComposeTaggersTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("compose-taggers/kinds-kept-no-box", testComposedKinds));
    suite.add(Testing::TestCase("compose-taggers/chain-no-box", testComposedChain));
}
