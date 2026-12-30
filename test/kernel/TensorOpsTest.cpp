// Tests of the tensor operations in TensorOps.hpp, and of a few of the kernels in TensorExports.cpp that use them, both
// in experimental-kernel/src/eco-experimental/Tensor/.
//
// The JVM and JavaScript versions of the Tensor kernel are written separately, and the C++ results are meant to equal
// theirs, except for Ints beyond 2^53, not all of which JavaScript can hold exactly. Without these tests, a C++
// operation could come to round, wrap or convert differently and nothing in the C++ would show it. The places where
// that is easiest are conversions that a C++ cast leaves undefined, integer division by zero, and a compiler that fuses
// a multiplication and an addition into one operation that rounds once (an FMA).
//
// The fixtures are constants written out in this file. All but the last test work on C++ arrays and use no Elm heap.
// The last one resets the allocator, with a small nursery, and calls the kernels on tensors in the new heap.
//
// What the tests establish:
//
// - *Conversion.* `toInt32`, `toUint8`, `toInt64Clamped` and `toBool` give the listed results, among them results for
//   NaN, infinities and values out of range. So do chosen doubles and Ints stored in each element type and read back.
// - *Arithmetic.* Chosen cases of wrap-around, of integer division by 0, of the most negative I64 and I32 divided by
//   -1, of F32 rounding, and of F64 division by 0 give the listed results.
// - *Broadcasting.* Four pairs of shapes broadcast to the expected shape and two are refused. An addition and a
//   subtraction of broadcast F64 operands put their results in row-major order.
// - *Inverse.* Four small matrices, one of which needs a row swap, have exactly the expected inverse, and one singular
//   matrix has none.
// - *FMA canary.* A matrix whose second pivot is 0 unless the elimination is computed with an FMA is found singular.
// - *Reductions.* The sum of a lone -0 is -0, the sum of nothing is 0, and three terms are added from left to right.
//   `argmaxFirst` gives the position of a NaN, and of the first of two equal maxima.
// - *Collections.* A sum built up by 100000 calls of the add kernel is right in the three elements checked, although at
//   least one collection moves an operand meanwhile.
//
// Among what is not tested: `castCopy`, `dot`, `sliceCopy` and `concatCopy`; the elements that a transposition gives;
// reductions of element types other than F64; the inverse of a matrix with NaN; every kernel that the last
// test does not call; and the errors that the kernels report.

#include "TensorOpsTest.hpp"

#include "../allocator/TestHelpers.hpp"

#include "../../experimental-kernel/src/eco-experimental/Tensor/TensorOps.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;
namespace ops = Eco::TensorOps;

// Kernels defined in TensorExports.cpp, whose comments give their contracts. A `uint64_t` parameter or result is the
// heap word of an Elm value. `Eco_Kernel_Tensor_toList` is declared but no test calls it.
extern "C" {
uint64_t Eco_Kernel_Tensor_fromList(int64_t code, uint64_t shape, uint64_t xs);
uint64_t Eco_Kernel_Tensor_add(uint64_t a, uint64_t b);
uint64_t Eco_Kernel_Tensor_matmul(uint64_t a, uint64_t b);
uint64_t Eco_Kernel_Tensor_inverse(uint64_t t);
uint64_t Eco_Kernel_Tensor_transpose(uint64_t t);
uint64_t Eco_Kernel_Tensor_toList(uint64_t t);
double Eco_Kernel_Tensor_sum(uint64_t t);
}

namespace {

/// Returns the heap word `p` as the integer that the kernels take.
uint64_t bitsOf(HPointer p) {
    uint64_t w;
    std::memcpy(&w, &p, 8);
    return w;
}

/// Returns the heap word that a kernel gave as the integer `w`.
HPointer ptrOf(uint64_t w) {
    HPointer p;
    std::memcpy(&p, &w, 8);
    return p;
}

/// Stores `x` as an element of type `dtype` with `writeFromF64`, and returns that element as `readF64` reads it.
double viaF64(u8 dtype, double x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromF64(dtype, cell, 0, x);
    return ops::readF64(dtype, cell, 0);
}

/// Stores the Int `x` as an element of type `dtype` with `writeFromI64`, and returns that element as `readF64` reads
/// it.
double viaI64(u8 dtype, int64_t x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromI64(dtype, cell, 0, x);
    return ops::readF64(dtype, cell, 0);
}

/// Stores `x` as an element of type `dtype` with `writeFromF64`, and returns that element as `readI64` reads it.
int64_t i64Of(u8 dtype, double x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromF64(dtype, cell, 0, x);
    return ops::readI64(dtype, cell, 0);
}

/// A quiet NaN.
const double kNaN = std::numeric_limits<double>::quiet_NaN();
/// Positive infinity.
const double kInf = std::numeric_limits<double>::infinity();
/// 2^31, one more than the largest I32.
const double k2p31 = 2147483648.0;
/// 2^63, one more than the largest I64.
const double k2p63 = 9223372036854775808.0;

/// Checks the conversions between numbers and element types on listed values.
///
/// The first part calls the four scalar conversions directly. The second stores doubles in each element type, and the
/// third stores Ints. For I64, both parts have a check that reads the element back as an Int, because a double cannot
/// tell `INT64_MAX` from 2^63 or hold 2^53 + 1.
void test_conversion_table() {
    // JavaScript's ToInt32, which `x | 0` applies: modulo 2^32.
    TEST_ASSERT(ops::toInt32(kNaN) == 0);
    TEST_ASSERT(ops::toInt32(kInf) == 0);
    TEST_ASSERT(ops::toInt32(-kInf) == 0);
    TEST_ASSERT(ops::toInt32(k2p31) == INT32_MIN);
    TEST_ASSERT(ops::toInt32(-k2p31 - 1) == INT32_MAX);
    TEST_ASSERT(ops::toInt32(k2p63) == 0);
    TEST_ASSERT(ops::toInt32(255.9) == 255);
    TEST_ASSERT(ops::toInt32(-1) == -1);
    TEST_ASSERT(ops::toInt32(-0.5) == 0);
    TEST_ASSERT(ops::toInt32(4294967297.5) == 1);
    TEST_ASSERT(ops::toInt32(-4294967297.5) == -1);
    TEST_ASSERT(ops::toInt32(1e300) == 0);
    // JavaScript's ToUint8, which a store in a Uint8Array applies: modulo 256.
    TEST_ASSERT(ops::toUint8(kNaN) == 0);
    TEST_ASSERT(ops::toUint8(-kInf) == 0);
    TEST_ASSERT(ops::toUint8(255.9) == 255);
    TEST_ASSERT(ops::toUint8(-1) == 255);
    TEST_ASSERT(ops::toUint8(256) == 0);
    TEST_ASSERT(ops::toUint8(257.5) == 1);
    TEST_ASSERT(ops::toUint8(-257.5) == 255);
    TEST_ASSERT(ops::toUint8(k2p31) == 0);
    // Values beyond the I64 range give its nearest bound.
    TEST_ASSERT(ops::toInt64Clamped(kNaN) == 0);
    TEST_ASSERT(ops::toInt64Clamped(k2p63) == INT64_MAX);
    TEST_ASSERT(ops::toInt64Clamped(kInf) == INT64_MAX);
    TEST_ASSERT(ops::toInt64Clamped(-k2p63) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-2 * k2p63) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-kInf) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-1.9) == -1);
    TEST_ASSERT(ops::toInt64Clamped(k2p31) == 2147483648LL);
    // Only 0, -0 and NaN are false.
    TEST_ASSERT(ops::toBool(0.0) == 0 && ops::toBool(-0.0) == 0 && ops::toBool(kNaN) == 0);
    TEST_ASSERT(ops::toBool(0.1) == 1 && ops::toBool(-kInf) == 1);

    // Doubles stored in each element type.
    TEST_ASSERT(viaF64(TDT_F64, 0.1) == 0.1);
    TEST_ASSERT(viaF64(TDT_F32, 0.1) == static_cast<double>(0.1f));
    TEST_ASSERT(viaF64(TDT_F32, 1e40) == kInf);
    TEST_ASSERT(std::isnan(viaF64(TDT_F32, kNaN)));
    TEST_ASSERT(viaF64(TDT_I64, -2.5) == -2);
    TEST_ASSERT(i64Of(TDT_I64, k2p63) == INT64_MAX);
    TEST_ASSERT(viaF64(TDT_I32, k2p31) == -2147483648.0);
    TEST_ASSERT(viaF64(TDT_I32, -k2p31 - 1) == 2147483647.0);
    TEST_ASSERT(viaF64(TDT_U8, 255.9) == 255);
    TEST_ASSERT(viaF64(TDT_U8, -1) == 255);
    TEST_ASSERT(viaF64(TDT_Bool, kNaN) == 0 && viaF64(TDT_Bool, -0.0) == 0 && viaF64(TDT_Bool, 2) == 1);
    // An element of another type read as an Int is converted as a store in I64 is.
    TEST_ASSERT(i64Of(TDT_F64, 1e19) == INT64_MAX);
    TEST_ASSERT(i64Of(TDT_F64, kNaN) == 0);
    TEST_ASSERT(i64Of(TDT_U8, 300) == 44);

    // Ints stored in each element type: exact in I64, wrapped in I32 and U8, rounded in F64 and F32.
    {
        alignas(8) u8 cell[8] = {};
        ops::writeFromI64(TDT_I64, cell, 0, (int64_t{1} << 53) + 1);
        TEST_ASSERT(ops::readI64(TDT_I64, cell, 0) == (int64_t{1} << 53) + 1);
    }
    TEST_ASSERT(viaI64(TDT_I32, (int64_t{1} << 32) + 5) == 5);
    TEST_ASSERT(viaI64(TDT_I32, -1) == -1);
    TEST_ASSERT(viaI64(TDT_U8, 300) == 44);
    TEST_ASSERT(viaI64(TDT_U8, -1) == 255);
    TEST_ASSERT(viaI64(TDT_Bool, 2) == 1 && viaI64(TDT_Bool, 0) == 0);
    TEST_ASSERT(viaI64(TDT_F64, (int64_t{1} << 53) + 1) == 9007199254740992.0);
    TEST_ASSERT(viaI64(TDT_F32, 16777217) == 16777216.0);
}

/// Returns `a op b` as `arithAt` computes it on elements of type `dtype`, which must not be Boolean. The operands are
/// stored by `writeFromF64`, and the result is read by `readF64`.
double arith(ops::Op op, u8 dtype, double a, double b) {
    alignas(8) u8 x[8] = {}, y[8] = {}, r[8] = {};
    ops::writeFromF64(dtype, x, 0, a);
    ops::writeFromF64(dtype, y, 0, b);
    ops::arithAt(op, dtype, x, 0, y, 0, r, 0);
    return ops::readF64(dtype, r, 0);
}

/// Checks `arithI64` directly, and `arithAt` for I32, U8, F32 and F64, on listed operands.
void test_arithmetic() {
    using ops::Op;
    // I64 wraps around. Division truncates toward zero, and dividing by 0 gives 0.
    TEST_ASSERT(ops::arithI64(Op::Add, INT64_MAX, 1) == INT64_MIN);
    TEST_ASSERT(ops::arithI64(Op::Mul, INT64_MAX, 2) == -2);
    TEST_ASSERT(ops::arithI64(Op::Div, 7, 0) == 0);
    TEST_ASSERT(ops::arithI64(Op::Div, INT64_MIN, -1) == INT64_MIN);
    TEST_ASSERT(ops::arithI64(Op::Div, -7, 2) == -3);
    // I32 and U8 follow the same rules at their own widths.
    TEST_ASSERT(arith(Op::Add, TDT_I32, 2147483647, 1) == -2147483648.0);
    TEST_ASSERT(arith(Op::Mul, TDT_I32, 65536, 65536) == 0);
    TEST_ASSERT(arith(Op::Div, TDT_I32, -2147483648.0, -1) == -2147483648.0);
    TEST_ASSERT(arith(Op::Div, TDT_I32, -7, 2) == -3);
    TEST_ASSERT(arith(Op::Div, TDT_I32, 5, 0) == 0);
    TEST_ASSERT(arith(Op::Add, TDT_U8, 250, 10) == 4);
    TEST_ASSERT(arith(Op::Sub, TDT_U8, 3, 5) == 254);
    TEST_ASSERT(arith(Op::Mul, TDT_U8, 16, 17) == 16);
    TEST_ASSERT(arith(Op::Div, TDT_U8, 7, 2) == 3);
    TEST_ASSERT(arith(Op::Div, TDT_U8, 7, 0) == 0);
    // `arithAt` computes F32 in double and then rounds, which must equal arithmetic done in single.
    const float a = 0.1f, b = 0.2f;
    TEST_ASSERT(arith(Op::Add, TDT_F32, a, b) == static_cast<double>(a + b));
    TEST_ASSERT(arith(Op::Div, TDT_F32, 1, 3) == static_cast<double>(1.0f / 3.0f));
    // F64 division by zero follows IEEE 754.
    TEST_ASSERT(arith(Op::Div, TDT_F64, 1, 0) == kInf);
    TEST_ASSERT(std::isnan(arith(Op::Div, TDT_F64, 0, 0)));
}

/// Returns the shape with the dimensions `dims`, of which there must be at most `kTensorMaxRank`. That is not checked.
ops::Shape shape(std::initializer_list<i64> dims) {
    ops::Shape s;
    for (i64 d : dims) s.dims[s.rank++] = d;
    return s;
}

/// Checks the result of `broadcast` for six pairs of shapes, the text of two shapes, and the elements that
/// `binaryBroadcast` writes for two pairs of F64 operands.
void test_broadcasting() {
    ops::Shape out;
    TEST_ASSERT(ops::broadcast(shape({2, 3}), shape({3}), &out) && out == shape({2, 3}));
    TEST_ASSERT(ops::broadcast(shape({2, 1}), shape({1, 3}), &out) && out == shape({2, 3}));
    TEST_ASSERT(ops::broadcast(shape({}), shape({2}), &out) && out == shape({2}));
    TEST_ASSERT(ops::broadcast(shape({1}), shape({0}), &out) && out == shape({0}));
    TEST_ASSERT(!ops::broadcast(shape({2, 3}), shape({4}), &out));
    TEST_ASSERT(!ops::broadcast(shape({2}), shape({3, 3}), &out));
    TEST_ASSERT(ops::shapeText(shape({2, 3})) == "[2,3]" && ops::shapeText(shape({})) == "[]");

    // Shape [2,1] plus shape [1,3]: each operand is repeated along one dimension.
    const double a[2] = {10, 20};
    const double b[3] = {1, 2, 3};
    double r[6] = {};
    ops::broadcast(shape({2, 1}), shape({1, 3}), &out);
    ops::binaryBroadcast(ops::Op::Add, TDT_F64, reinterpret_cast<const u8*>(a), shape({2, 1}),
                         reinterpret_cast<const u8*>(b), shape({1, 3}), reinterpret_cast<u8*>(r), out);
    const double want[6] = {11, 12, 13, 21, 22, 23};
    for (int i = 0; i < 6; i++) TEST_ASSERT(r[i] == want[i]);
    // Shape [2,3] minus shape [3]: the second operand is repeated for each row.
    const double m[6] = {1, 2, 3, 4, 5, 6};
    ops::broadcast(shape({2, 3}), shape({3}), &out);
    ops::binaryBroadcast(ops::Op::Sub, TDT_F64, reinterpret_cast<const u8*>(m), shape({2, 3}),
                         reinterpret_cast<const u8*>(b), shape({3}), reinterpret_cast<u8*>(r), out);
    const double want2[6] = {0, 0, 0, 3, 3, 3};
    for (int i = 0; i < 6; i++) TEST_ASSERT(r[i] == want2[i]);
}

/// Checks `inverseGaussJordan` on four matrices with an exact inverse and on a singular one.
///
/// Which row becomes the pivot when two are tied is not checked: the matrix with a tie has the same computed inverse
/// whichever is chosen.
void test_gauss_jordan() {
    double inv[9], work[18];
    {
        const double a[4] = {2, 0, 0, 4};
        TEST_ASSERT(ops::inverseGaussJordan(a, inv, work, 2));
        TEST_ASSERT(inv[0] == 0.5 && inv[1] == 0 && inv[2] == 0 && inv[3] == 0.25);
    }
    {
        // Needs a row swap.
        const double a[4] = {0, 1, 1, 0};
        TEST_ASSERT(ops::inverseGaussJordan(a, inv, work, 2));
        TEST_ASSERT(inv[0] == 0 && inv[1] == 1 && inv[2] == 1 && inv[3] == 0);
    }
    {
        const double a[4] = {1, 2, 2, 4};
        TEST_ASSERT(!ops::inverseGaussJordan(a, inv, work, 2));
    }
    {
        // The candidates for the first pivot, 1 and -1, tie in absolute value.
        const double a[4] = {1, 1, -1, 1};
        TEST_ASSERT(ops::inverseGaussJordan(a, inv, work, 2));
        TEST_ASSERT(inv[0] == 0.5 && inv[1] == -0.5 && inv[2] == 0.5 && inv[3] == 0.5);
    }
    {
        const double a[9] = {1, 2, 0, 0, 1, 0, 0, 0, 2};
        TEST_ASSERT(ops::inverseGaussJordan(a, inv, work, 3));
        const double want[9] = {1, -2, 0, 0, 1, 0, 0, 0, 0.5};
        for (int i = 0; i < 9; i++) TEST_ASSERT(inv[i] == want[i]);
    }
}

/// Checks that `inverseGaussJordan` finds [[1, 1+e], [1-e, 1]] singular, with e = 2^-27.
///
/// The second pivot is 1 - (1-e)(1+e). The product is 1 - 2^-54, which rounds to 1, so with separate operations the
/// pivot is 0. An FMA does not round the product, so it gives the pivot 2^-54, and the matrix then has an inverse.
///
/// This file is not compiled with `-ffp-contract=off`, so that the pragma in `inverseGaussJordan` is what has to
/// prevent an FMA. The case can fail only in a build where the compiler would otherwise use one, which depends on the
/// target CPU and the options.
void test_fma_canary() {
    const double e = std::ldexp(1.0, -27);
    const double a[4] = {1, 1 + e, 1 - e, 1};
    double inv[4], work[8];
    TEST_ASSERT(!ops::inverseGaussJordan(a, inv, work, 2));
}

/// Checks `reduceSum` and `argmaxFirst` on listed F64 elements.
///
/// Starting the sum from 0 and not from the first element would turn a lone -0 into 0. The array with a NaN has only
/// one, so a choice between several is not checked.
void test_reductions() {
    const double negZero[1] = {-0.0};
    const double s = ops::reduceSum(TDT_F64, reinterpret_cast<const u8*>(negZero), 1);
    TEST_ASSERT(s == 0 && std::signbit(s));
    TEST_ASSERT(ops::reduceSum(TDT_F64, nullptr, 0) == 0);
    // Neighbouring doubles are 2 apart here, so (1e16 + 1) + 1 is 1e16, but 1e16 + (1 + 1) is not.
    const double xs[3] = {1e16, 1, 1};
    TEST_ASSERT(ops::reduceSum(TDT_F64, reinterpret_cast<const u8*>(xs), 3) == 1e16);
    const double ys[4] = {1, 3, kNaN, 3};
    TEST_ASSERT(ops::argmaxFirst(TDT_F64, reinterpret_cast<const u8*>(ys), 4) == 2);
    const double zs[4] = {1, 3, 2, 3};
    TEST_ASSERT(ops::argmaxFirst(TDT_F64, reinterpret_cast<const u8*>(zs), 4) == 1);
}

/// Returns the heap word of a new F64 tensor with the dimensions `dims` and the elements `xs`, in row-major order. It
/// is not rooted. Allocates, so a collection may run.
///
/// The dimensions must call for exactly `xs.size()` elements, or the kernel reports an internal error.
uint64_t f64Tensor(std::vector<i64> dims, const std::vector<double>& xs) {
    HPointer shape = alloc::listFromInts(dims);
    RootSet& roots = Allocator::instance().getRootSet();
    roots.addRoot(&shape);
    HPointer list = alloc::listFromFloats(xs);
    roots.removeRoot(&shape);
    return Eco_Kernel_Tensor_fromList(0, bitsOf(shape), bitsOf(list));
}

/// Returns a copy of the elements of the tensor whose heap word is `t`, as doubles in row-major order.
std::vector<double> elements(uint64_t t) {
    const ElmTensor* o = ops::tensorAt(t);
    std::vector<double> out;
    for (i64 i = 0; i < tensorCount(o); i++) out.push_back(ops::readF64(o->dtype, tensorData(o), i));
    return out;
}

/// Checks the sum that 100000 calls of the add kernel build up while at least one collection moves an operand.
///
/// Each of 100000 rounds adds `b` to the running sum `acc`, inverts `m` and transposes `m`. The sums are exact, because
/// they are multiples of 0.25 well within a double's precision. Afterwards `b` must have moved, which shows that at
/// least one collection ran, and three of the six elements of `acc` are checked. In each round the inverse is checked
/// only for not being `Nothing`, and the transposed tensor not at all. `sum` and `matmul` are called once, after the
/// rounds.
///
/// During the test, the `G1SyntheticHeapScope` turns off `validateListSlotKind` and `validateCanonicalKinds` on this
/// thread. In builds with `ECO_HEAP_VALIDATE`, those look for boxed Ints, Floats and Chars in lists and some other heap
/// objects. The lists made here hold raw numbers.
///
/// The heap keeps this test's small configuration when it returns.
void test_kernels_under_collections() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator(scaledHeapConfig(0));   // The smallest nursery that `scaledHeapConfig` gives.
    RootSet& roots = a.getRootSet();
    constexpr int kIterations = 100000;

    HPointer acc = ptrOf(f64Tensor({2, 3}, {0, 0, 0, 0, 0, 0}));
    roots.addRoot(&acc);
    HPointer b = ptrOf(f64Tensor({3}, {0.5, -1, 0.25}));
    roots.addRoot(&b);
    HPointer m = ptrOf(f64Tensor({2, 2}, {2, 0, 0, 4}));
    roots.addRoot(&m);
    const void* b0 = a.resolve(b);
    for (int i = 0; i < kIterations; i++) {
        acc = ptrOf(Eco_Kernel_Tensor_add(bitsOf(acc), bitsOf(b)));
        HPointer inv = ptrOf(Eco_Kernel_Tensor_inverse(bitsOf(m)));
        if (inv.ptr_ind != 0) TEST_FAIL("inverse of an invertible matrix gave Nothing");
        HPointer t = ptrOf(Eco_Kernel_Tensor_transpose(bitsOf(m)));
        (void)t;
    }
    TEST_ASSERT(a.resolve(b) != b0);   // At least one collection ran during the loop.
    const std::vector<double> got = elements(bitsOf(acc));
    TEST_ASSERT(got.size() == 6);
    TEST_ASSERT(got[0] == 0.5 * kIterations && got[1] == -1.0 * kIterations && got[5] == 0.25 * kIterations);
    TEST_ASSERT(Eco_Kernel_Tensor_sum(bitsOf(b)) == -0.25);
    HPointer prod = ptrOf(Eco_Kernel_Tensor_matmul(bitsOf(m), bitsOf(m)));
    TEST_ASSERT(elements(bitsOf(prod)) == (std::vector<double>{4, 0, 0, 16}));
    for (HPointer* p : {&acc, &b, &m}) roots.removeRoot(p);
}

} // anonymous namespace

void registerTensorOpsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("TensorOps: the conversion table (ToInt32, ToUint8, I64 clamp, Boolean, Ints)", test_conversion_table));
    suite.add(Testing::TestCase("TensorOps: element arithmetic (wrap, division, F32 rounding)", test_arithmetic));
    suite.add(Testing::TestCase("TensorOps: broadcasting shapes and element order", test_broadcasting));
    suite.add(Testing::TestCase("TensorOps: Gauss-Jordan inverse (swap, singular, first pivot on ties)", test_gauss_jordan));
    suite.add(Testing::TestCase("TensorOps: FMA canary: no contraction in inverseGaussJordan", test_fma_canary));
    suite.add(Testing::TestCase("TensorOps: reductions from the first element, argmax of the first NaN", test_reductions));
    suite.add(Testing::TestCase("TensorOps: kernels 10^5 times under the smallest nursery", test_kernels_under_collections));
}
