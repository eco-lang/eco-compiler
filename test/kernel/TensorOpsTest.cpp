/**
 * Unit tests of eco/experimental's tensor operations (experimental-kernel/src/eco-experimental/Tensor/
 * TensorOps.hpp, TensorExports.cpp; plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md).
 *
 * - The conversion table of Design 3, each expected value what JavaScript computes (ToInt32, ToUint8, the
 *   typed-array stores, the I64 clamp), including the inputs where a C cast is undefined.
 * - Element arithmetic: wrap-around, integer division by 0 and of the most negative value by -1, F32
 *   rounding.
 * - Broadcasting shapes and the element order of a broadcast operation.
 * - Gauss-Jordan elimination: exact inverses, a row swap, a singular matrix, the first pivot on ties.
 * - The FMA canary (Unverified of the plan): `inverseGaussJordan` of [[1, 1+2^-27], [1-2^-27, 1]]. Without
 *   contraction the elimination computes 1 - a*b as 1 - 1 = 0 (a*b = 1 - 2^-54 rounds to 1), so the matrix
 *   is singular, as in JavaScript and Java; contracted into an FMA it gives 2^-54 and an inverse. This file
 *   is compiled without -ffp-contract=off, so on a contracting preset (release, mac-build) only the pragma
 *   in TensorOps.hpp keeps the case green.
 * - Reductions from the first element: the sum of a lone -0 is -0.
 * - The kernels called 10^5 times under the smallest nursery, their operands moved by collections.
 */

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

// The kernel exports under test (TensorExports.cpp; the test binary links EcoExperimental_Tensor whole).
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

uint64_t bitsOf(HPointer p) {
    uint64_t w;
    std::memcpy(&w, &p, 8);
    return w;
}

HPointer ptrOf(uint64_t w) {
    HPointer p;
    std::memcpy(&p, &w, 8);
    return p;
}

// Element `i` of `dtype` written from `x` with writeFromF64, read back raw as an int64 (or the double for
// F64/F32 through readF64).
double viaF64(u8 dtype, double x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromF64(dtype, cell, 0, x);
    return ops::readF64(dtype, cell, 0);
}

double viaI64(u8 dtype, int64_t x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromI64(dtype, cell, 0, x);
    return ops::readF64(dtype, cell, 0);
}

int64_t i64Of(u8 dtype, double x) {
    alignas(8) u8 cell[8] = {};
    ops::writeFromF64(dtype, cell, 0, x);
    return ops::readI64(dtype, cell, 0);
}

const double kNaN = std::numeric_limits<double>::quiet_NaN();
const double kInf = std::numeric_limits<double>::infinity();
const double k2p31 = 2147483648.0;
const double k2p63 = 9223372036854775808.0;

void test_conversion_table() {
    // ToInt32 (JS `x | 0`).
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
    // ToUint8 (a Uint8Array store).
    TEST_ASSERT(ops::toUint8(kNaN) == 0);
    TEST_ASSERT(ops::toUint8(-kInf) == 0);
    TEST_ASSERT(ops::toUint8(255.9) == 255);
    TEST_ASSERT(ops::toUint8(-1) == 255);
    TEST_ASSERT(ops::toUint8(256) == 0);
    TEST_ASSERT(ops::toUint8(257.5) == 1);
    TEST_ASSERT(ops::toUint8(-257.5) == 255);
    TEST_ASSERT(ops::toUint8(k2p31) == 0);
    // The I64 clamp.
    TEST_ASSERT(ops::toInt64Clamped(kNaN) == 0);
    TEST_ASSERT(ops::toInt64Clamped(k2p63) == INT64_MAX);
    TEST_ASSERT(ops::toInt64Clamped(kInf) == INT64_MAX);
    TEST_ASSERT(ops::toInt64Clamped(-k2p63) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-2 * k2p63) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-kInf) == INT64_MIN);
    TEST_ASSERT(ops::toInt64Clamped(-1.9) == -1);
    TEST_ASSERT(ops::toInt64Clamped(k2p31) == 2147483648LL);
    // Boolean.
    TEST_ASSERT(ops::toBool(0.0) == 0 && ops::toBool(-0.0) == 0 && ops::toBool(kNaN) == 0);
    TEST_ASSERT(ops::toBool(0.1) == 1 && ops::toBool(-kInf) == 1);

    // Each dtype through writeFromF64 and readF64.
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
    // readI64 is `cast I64` then exact.
    TEST_ASSERT(i64Of(TDT_F64, 1e19) == INT64_MAX);
    TEST_ASSERT(i64Of(TDT_F64, kNaN) == 0);
    TEST_ASSERT(i64Of(TDT_U8, 300) == 44);

    // Ints written: I64 exact, I32 and U8 wrap, floats rounded directly, Boolean 1 unless 0.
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

// `a op b` of one element of `dtype`, the operands written from doubles, the result read as a double.
double arith(ops::Op op, u8 dtype, double a, double b) {
    alignas(8) u8 x[8] = {}, y[8] = {}, r[8] = {};
    ops::writeFromF64(dtype, x, 0, a);
    ops::writeFromF64(dtype, y, 0, b);
    ops::arithAt(op, dtype, x, 0, y, 0, r, 0);
    return ops::readF64(dtype, r, 0);
}

void test_arithmetic() {
    using ops::Op;
    // I64: wrap, x / 0 = 0, MIN / -1 = MIN, truncating division.
    TEST_ASSERT(ops::arithI64(Op::Add, INT64_MAX, 1) == INT64_MIN);
    TEST_ASSERT(ops::arithI64(Op::Mul, INT64_MAX, 2) == -2);
    TEST_ASSERT(ops::arithI64(Op::Div, 7, 0) == 0);
    TEST_ASSERT(ops::arithI64(Op::Div, INT64_MIN, -1) == INT64_MIN);
    TEST_ASSERT(ops::arithI64(Op::Div, -7, 2) == -3);
    // I32 and U8 wrap.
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
    // F32: computed in double, rounded to single: equal to single arithmetic.
    const float a = 0.1f, b = 0.2f;
    TEST_ASSERT(arith(Op::Add, TDT_F32, a, b) == static_cast<double>(a + b));
    TEST_ASSERT(arith(Op::Div, TDT_F32, 1, 3) == static_cast<double>(1.0f / 3.0f));
    // F64: IEEE.
    TEST_ASSERT(arith(Op::Div, TDT_F64, 1, 0) == kInf);
    TEST_ASSERT(std::isnan(arith(Op::Div, TDT_F64, 0, 0)));
}

ops::Shape shape(std::initializer_list<i64> dims) {
    ops::Shape s;
    for (i64 d : dims) s.dims[s.rank++] = d;
    return s;
}

void test_broadcasting() {
    ops::Shape out;
    TEST_ASSERT(ops::broadcast(shape({2, 3}), shape({3}), &out) && out == shape({2, 3}));
    TEST_ASSERT(ops::broadcast(shape({2, 1}), shape({1, 3}), &out) && out == shape({2, 3}));
    TEST_ASSERT(ops::broadcast(shape({}), shape({2}), &out) && out == shape({2}));
    TEST_ASSERT(ops::broadcast(shape({1}), shape({0}), &out) && out == shape({0}));
    TEST_ASSERT(!ops::broadcast(shape({2, 3}), shape({4}), &out));
    TEST_ASSERT(!ops::broadcast(shape({2}), shape({3, 3}), &out));
    TEST_ASSERT(ops::shapeText(shape({2, 3})) == "[2,3]" && ops::shapeText(shape({})) == "[]");

    // [2,1] + [1,3] in row-major order.
    const double a[2] = {10, 20};
    const double b[3] = {1, 2, 3};
    double r[6] = {};
    ops::broadcast(shape({2, 1}), shape({1, 3}), &out);
    ops::binaryBroadcast(ops::Op::Add, TDT_F64, reinterpret_cast<const u8*>(a), shape({2, 1}),
                         reinterpret_cast<const u8*>(b), shape({1, 3}), reinterpret_cast<u8*>(r), out);
    const double want[6] = {11, 12, 13, 21, 22, 23};
    for (int i = 0; i < 6; i++) TEST_ASSERT(r[i] == want[i]);
    // [2,3] - [3].
    const double m[6] = {1, 2, 3, 4, 5, 6};
    ops::broadcast(shape({2, 3}), shape({3}), &out);
    ops::binaryBroadcast(ops::Op::Sub, TDT_F64, reinterpret_cast<const u8*>(m), shape({2, 3}),
                         reinterpret_cast<const u8*>(b), shape({3}), reinterpret_cast<u8*>(r), out);
    const double want2[6] = {0, 0, 0, 3, 3, 3};
    for (int i = 0; i < 6; i++) TEST_ASSERT(r[i] == want2[i]);
}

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
        // Ties in column 0 (|1| = |-1|): the first row is the pivot.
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

void test_fma_canary() {
    const double e = std::ldexp(1.0, -27);
    const double a[4] = {1, 1 + e, 1 - e, 1};
    double inv[4], work[8];
    // Uncontracted: 1 - (1-e)(1+e) = 1 - 1 = 0, a zero pivot (JavaScript and Java agree).
    TEST_ASSERT(!ops::inverseGaussJordan(a, inv, work, 2));
}

void test_reductions() {
    const double negZero[1] = {-0.0};
    const double s = ops::reduceSum(TDT_F64, reinterpret_cast<const u8*>(negZero), 1);
    TEST_ASSERT(s == 0 && std::signbit(s));
    TEST_ASSERT(ops::reduceSum(TDT_F64, nullptr, 0) == 0);
    // Left to right: (1e16 + 1) + 1 = 1e16 in double, where 1e16 + (1 + 1) would not be.
    const double xs[3] = {1e16, 1, 1};
    TEST_ASSERT(ops::reduceSum(TDT_F64, reinterpret_cast<const u8*>(xs), 3) == 1e16);
    const double ys[4] = {1, 3, kNaN, 3};
    TEST_ASSERT(ops::argmaxFirst(TDT_F64, reinterpret_cast<const u8*>(ys), 4) == 2);
    const double zs[4] = {1, 3, 2, 3};
    TEST_ASSERT(ops::argmaxFirst(TDT_F64, reinterpret_cast<const u8*>(zs), 4) == 1);
}

uint64_t f64Tensor(std::vector<i64> dims, const std::vector<double>& xs) {
    HPointer shape = alloc::listFromInts(dims);
    RootSet& roots = Allocator::instance().getRootSet();
    roots.addRoot(&shape);
    HPointer list = alloc::listFromFloats(xs);
    roots.removeRoot(&shape);
    return Eco_Kernel_Tensor_fromList(0, bitsOf(shape), bitsOf(list));
}

std::vector<double> elements(uint64_t t) {
    const ElmTensor* o = ops::tensorAt(t);
    std::vector<double> out;
    for (i64 i = 0; i < tensorCount(o); i++) out.push_back(ops::readF64(o->dtype, tensorData(o), i));
    return out;
}

void test_kernels_under_collections() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator(scaledHeapConfig(0));   // the smallest nursery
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
    TEST_ASSERT(a.resolve(b) != b0);   // the operand moved: collections ran during the loop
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
