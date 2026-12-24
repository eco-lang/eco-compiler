// In native and JVM output, eco represents Elm's Int as a signed 64-bit integer whose arithmetic wraps, and some inputs
// that C++ leaves undefined have a defined result. `eco_int_pow`, the C function that the native back end lowers the
// `eco.int.pow` operation to, and the Int kernel exports `Elm_Kernel_Basics_*` have to follow those rules. If
// `eco_int_pow` gave another result, a natively compiled Elm program could compute a wrong number without any error.
// These tests call the functions directly and compare the results with fixed values.
//
// The operands are constants. All but the second operand of `modBy` pass through a `volatile` variable, so that the
// compiler cannot fold a call. No test uses the Elm heap.
//
// The tests establish:
//
// - `Elm_Kernel_Basics_add_Int`, `sub_Int` and `mul_Int` wrap in four cases at the ends of the Int range.
// - `Elm_Kernel_Basics_pow_Int` gives the exact result for three large powers that fit, one of them the smallest Int,
//   and gives 1 for 0 to the power 0. For a negative exponent it gives the real result truncated to an integer (four
//   cases), and 0 for base 0, which has no real result (one case).
// - `eco_int_pow` gives the exact result for the same three powers and for 7^22, 1 for 0 to the power 0, and the
//   truncated real result in five cases with a negative exponent. Base 0 with a negative exponent is not among them.
// - `Elm_Kernel_Basics_modBy` returns 0 for a modulus of 0, with 7 and with -3. This case forks, so it is registered in
//   the isolated suite, and it is absent on Windows.
//
// Among what is not tested: undefined signed overflow inside these functions. It can leave the result correct, as when
// the overflowing value is never used, so comparing results may not reveal it. `test/static-asserts/IntArith.cpp`
// reveals it, for the operands it tries: it evaluates the helpers that the add, sub, mul and pow functions call in
// constant expressions, where the compiler rejects undefined overflow. Also not tested here: powers that overflow,
// `modBy` with any other modulus, `remainderBy`, integer division, and code that computes these operations inline.

#include "IntArithTest.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

namespace {

/// The largest Int.
constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
/// The smallest Int.
constexpr int64_t kMin = std::numeric_limits<int64_t>::min();

/// Returns `v`, read back from a `volatile` so that the compiler cannot treat it as a known constant.
int64_t opaque(int64_t v) {
    volatile int64_t x = v;
    return x;
}

/// Checks that Int `+`, `-` and `*` wrap modulo 2^64: one past each end of the range, twice the largest Int, and the
/// smallest Int times -1, which is the smallest Int again.
void testIntWrapRegression() {
    TEST_ASSERT(Elm_Kernel_Basics_add_Int(opaque(kMax), opaque(1)) == kMin);
    TEST_ASSERT(Elm_Kernel_Basics_sub_Int(opaque(kMin), opaque(1)) == kMax);
    TEST_ASSERT(Elm_Kernel_Basics_mul_Int(opaque(kMax), opaque(2)) == -2);
    TEST_ASSERT(Elm_Kernel_Basics_mul_Int(opaque(kMin), opaque(-1)) == kMin);
}

/// Checks `Elm_Kernel_Basics_pow_Int` on three large powers that fit an Int, on 0 to the power 0, and on negative
/// exponents of the bases 5, 1, -1 and 0.
///
/// The check cannot tell whether the function squares once more than the exponent needs. For 2^62 that square would
/// overflow, but its value would not be used.
void testPowIntRegression() {
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(2), opaque(62)) == 4611686018427387904LL);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(3), opaque(39)) == 4052555153018976267LL);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(-2), opaque(63)) == kMin);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(5), opaque(-1)) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(0), opaque(0)) == 1);
    // A negative exponent truncates the real result, so only the bases 1 and -1 give something other than 0. Base 0 has
    // no real result, and gives 0.
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(1), opaque(-1)) == 1);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(-1), opaque(-3)) == -1);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(-1), opaque(-2)) == 1);
    TEST_ASSERT(Elm_Kernel_Basics_pow_Int(opaque(0), opaque(-1)) == 0);
}

/// Checks `eco_int_pow` on four large powers that fit an Int, on 0 to the power 0, and on negative exponents of the
/// bases 5, 1, -1 and the largest Int.
void testEcoIntPowRegression() {
    TEST_ASSERT(eco_int_pow(opaque(2), opaque(62)) == 4611686018427387904LL);
    TEST_ASSERT(eco_int_pow(opaque(3), opaque(39)) == 4052555153018976267LL);
    TEST_ASSERT(eco_int_pow(opaque(7), opaque(22)) == 3909821048582988049LL);
    TEST_ASSERT(eco_int_pow(opaque(-2), opaque(63)) == kMin);
    TEST_ASSERT(eco_int_pow(opaque(5), opaque(-1)) == 0);
    TEST_ASSERT(eco_int_pow(opaque(0), opaque(0)) == 1);
    TEST_ASSERT(eco_int_pow(opaque(1), opaque(-1)) == 1);
    TEST_ASSERT(eco_int_pow(opaque(-1), opaque(-3)) == -1);
    TEST_ASSERT(eco_int_pow(opaque(-1), opaque(-2)) == 1);
    TEST_ASSERT(eco_int_pow(opaque(kMax), opaque(-1)) == 0);
}

#if !defined(_WIN32)

/// Returns a description of the wait status `status`: the exit code, the signal number, or else the raw value.
std::string describeStatus(int status) {
    if (WIFEXITED(status)) return "exit " + std::to_string(WEXITSTATUS(status));
    if (WIFSIGNALED(status)) return "signal " + std::to_string(WTERMSIG(status));
    return "status " + std::to_string(status);
}

/// Checks that `Elm_Kernel_Basics_modBy` returns 0 for a modulus of 0, with 7 and with -3.
///
/// This guards against the export throwing a C++ exception for a zero modulus, which Elm code has no way to catch. The
/// calls run in a forked child, which exits with 0 only if both results are 0. `ForkedChild::runInChild` turns a
/// `std::exception` into exit code 99 and its message on stderr, and a failure reports the child's status and stderr.
void testModByZeroKernelExport() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        volatile int64_t zero = 0;   // Keeps the calls from being folded.
        const int64_t got = Elm_Kernel_Basics_modBy(zero, 7);
        const int64_t gotNeg = Elm_Kernel_Basics_modBy(zero, -3);
        std::fprintf(stderr, "modBy 0 7 = %lld, modBy 0 -3 = %lld\n",
                     static_cast<long long>(got), static_cast<long long>(gotNeg));
        return (got == 0 && gotNeg == 0) ? 0 : 1;
    });
    const bool ok = WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0;
    if (!ok) {
        TEST_FAIL("ABI-01: Elm_Kernel_Basics_modBy(0, x): " + describeStatus(r.status) + ", stderr: " +
                  r.stderrText);
    }
}

#endif  // !_WIN32

}  // namespace

void registerIntArithTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("int-arith/add-sub-mul-wrap", testIntWrapRegression));
    suite.add(Testing::UnitTest("int-arith/pow-int-exact-when-it-fits", testPowIntRegression));
    suite.add(Testing::UnitTest("int-arith/eco-int-pow-exact-when-it-fits", testEcoIntPowRegression));
}

void registerIntArithIsolatedTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("int-arith/mod-by-zero-returns-zero", testModByZeroKernelExport));
#else
    (void)suite;
#endif
}
