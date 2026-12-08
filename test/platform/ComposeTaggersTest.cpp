/**
 * composeTaggers (plans/primitive-boxing-zero.md §3.4): `\x -> f (g x)` over two runtime closures whose parameters
 * and results are Ints and Floats keeps every value in its own kind, so the composition passes and returns raw
 * values and makes no box.
 */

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

// g : Int -> Float, `x * 1.5`.
double intToFloat(void* args[]) {
    const auto x = static_cast<int64_t>(reinterpret_cast<uint64_t>(args[0]));
    return static_cast<double>(x) * 1.5;
}

// f : Float -> Int, `truncate (y * 2)`.
int64_t floatToInt(void* args[]) {
    const uint64_t bits = reinterpret_cast<uint64_t>(args[0]);
    double y;
    std::memcpy(&y, &bits, sizeof y);
    return static_cast<int64_t>(y * 2);
}

// Returns a closure of one parameter of kind `paramKind` over `fn`, whose result kind is `resultKind`.
HPointer typedClosure(void* fn, u8 paramKind, u8 resultKind) {
    HPointer cl = alloc::allocClosureK(reinterpret_cast<EvalFunction>(fn), 1, resultKind);
    alloc::setClosureParamKind(Allocator::resolveFast(cl), 0, paramKind);
    return cl;
}

uint64_t boxesSoFar() {
    uint64_t t[3];
    eco_box_census_totals(t);
    return t[0] + t[1] + t[2];
}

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

// The intermediate value is a Float in both directions: g's result kind and f's parameter kind.
void testComposedChain() {
    initAllocator();
    eco_box_census_start();
    HPointer g = typedClosure(reinterpret_cast<void*>(&intToFloat), PK_Int, PK_Float);
    Elm::StackRootGuard gRoot(&g);
    HPointer f = typedClosure(reinterpret_cast<void*>(&floatToInt), PK_Float, PK_Int);
    Elm::StackRootGuard fRoot(&f);
    // (f . g) . (f . g): Int -> Int through two Floats.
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
