//===- TensorOps.hpp - Shared operations on Tag_Tensor values --------------===//
//
// Two kernels share these operations on tensors, the heap objects that `ElmTensor` in allocator/Heap.hpp describes:
// the one behind eco/experimental's `Tensor` module, and that of elm-explorations/linear-algebra, whose vectors and
// matrices are F64 tensors. This file gives them one definition of how tensors are allocated and read, how numbers
// convert to and from each element type, and how arithmetic, reductions and shapes behave.
//
// Some terms. A tensor's *shape* is the list of its dimensions, and its *rank* is how many there are. Elements are
// stored in *row-major* order, in which the last dimension varies fastest. The *stride* of a dimension is how many
// elements apart two neighbours along it are. To *broadcast* a tensor is to read it as if it had another shape, by
// using the same elements for every index along dimensions where it has 1 or none. An element type, or *dtype*, is a
// `TensorDType`.
//
// The results are meant to be the same, bit for bit, as those of the JVM and JavaScript versions of the `Tensor`
// kernel, which are written separately. The exception is Ints beyond 2^53, not all of which JavaScript can hold
// exactly. Three rules follow, and a change to one of them here changes results:
//
// - *Conversion.* Every element can be read as a double (`readF64`). `writeFromF64` and `writeFromI64` say how a
//   Float and an Int convert to each element type. The conversions of a double to an integer handle values out of
//   range themselves, because a C++ cast of such a value is undefined.
// - *Arithmetic.* `arithAt` computes in the element type: integers wrap around, and an F32 result is rounded to
//   single precision after each operation. `matmul` and `dot` are built on it. `reduceSum` is not: it adds doubles
//   whatever the element type.
// - *Order.* `reduceSum`, `matmul` and `dot` start from the first term and add the others one at a time, in order.
//   Floating-point addition is not associative, so the sums must not be regrouped, vectorised or split.
//
// A multiplication and an addition must also not be fused into one operation that rounds once. Each function that
// does floating-point arithmetic of its own therefore begins with `#pragma clang fp contract(off)`. Inside the body
// it does not affect the including file, and that file need not be compiled with `-ffp-contract=off`. `matmul` and
// `dot` have no pragma, because they do their arithmetic through `arithAt`, which has it.
//
// `newTensor` and `newF64` are GC points, as allocator/HeapHelpers.hpp defines them. Nothing else here allocates on
// the Elm heap, so element pointers passed to the other functions stay good during the call. A pointer to a tensor or
// its elements must not be kept across an allocation or a call into Elm. A kernel that needs its operands after
// allocating the result must root them and take their addresses again, or copy them out first. It must write every
// element of the result before the next GC point.
//
// A pointer parameter must not be null, except that `inverseGaussJordan` accepts null for a 0 by 0 matrix.
//
// The file is header-only and includes only allocator headers from this project, so that a program using
// linear-algebra does not have to link the experimental kernel. A function that linear-algebra uses must therefore be
// defined in this header.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_EXPERIMENTAL_TENSOR_TENSOR_OPS_HPP
#define ECO_EXPERIMENTAL_TENSOR_TENSOR_OPS_HPP

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootedSlots.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>

namespace Eco::TensorOps {

using Elm::i64;
using Elm::u8;
using Elm::u32;

// ---- Shapes ------------------------------------------------------------------------------------------

/// A tensor shape held outside the heap: the first `rank` entries of `dims`.
///
/// `rank` must be at most `kTensorMaxRank` and no dimension negative. The struct enforces neither. Entries past `rank`
/// mean nothing.
struct Shape {
    u32 rank = 0;
    i64 dims[Elm::kTensorMaxRank] = {};

    /// Returns the number of elements: the product of the dimensions, which is 1 for rank 0. If any dimension is 0 the
    /// result is 0, whatever the others are.
    ///
    /// Otherwise the product must fit in an `i64`. That is not checked here, so check a shape that comes from outside
    /// against `kTensorMaxElements` first.
    i64 count() const {
        for (u32 i = 0; i < rank; i++)
            if (dims[i] == 0) return 0;
        i64 n = 1;
        for (u32 i = 0; i < rank; i++) n *= dims[i];
        return n;
    }

    /// Returns whether both shapes have the same rank and the same dimensions, ignoring entries past `rank`.
    bool operator==(const Shape& o) const {
        if (rank != o.rank) return false;
        for (u32 i = 0; i < rank; i++)
            if (dims[i] != o.dims[i]) return false;
        return true;
    }
};

/// Returns a copy of the shape of `t`, which must not be null.
inline Shape shapeOf(const Elm::ElmTensor* t) {
    Shape s;
    s.rank = t->rank;
    for (u32 i = 0; i < s.rank; i++) s.dims[i] = t->dims[i];
    return s;
}

/// Returns `s` as Elm prints a list of Ints, such as `[2,3]`, or `[]` for rank 0.
inline std::string shapeText(const Shape& s) {
    std::string out = "[";
    for (u32 i = 0; i < s.rank; i++) {
        if (i > 0) out += ',';
        out += std::to_string(static_cast<long long>(s.dims[i]));
    }
    out += ']';
    return out;
}

/// Returns the name of the element type `dtype` as its constructor in the Elm type `Tensor.DType` is spelled, or `?` if
/// `dtype` is not a `TensorDType`. The string is a literal, so it stays valid.
inline const char* dtypeName(u8 dtype) {
    static const char* const kNames[] = {"F64", "F32", "I64", "I32", "U8", "Boolean"};
    return dtype <= Elm::TDT_Bool ? kNames[dtype] : "?";
}

/// Works out the shape that `a` and `b` broadcast to, and returns whether there is one.
///
/// The shapes are aligned at their last dimensions, and the shorter one counts as having 1 where it has none. Two
/// aligned dimensions must be equal, or one of them must be 1, in which case the result has the other. So 1 against 0
/// gives 0.
///
/// `out` must not be null. It is left alone if the result is false. The new shape can have more than
/// `kTensorMaxElements` elements even if `a` and `b` do not.
inline bool broadcast(const Shape& a, const Shape& b, Shape* out) {
    const u32 r = a.rank > b.rank ? a.rank : b.rank;
    Shape s;
    s.rank = r;
    for (u32 k = 0; k < r; k++) {
        // k counts from the last dimension.
        const i64 da = k < a.rank ? a.dims[a.rank - 1 - k] : 1;
        const i64 db = k < b.rank ? b.dims[b.rank - 1 - k] : 1;
        i64 d;
        if (da == db) d = da;
        else if (da == 1) d = db;
        else if (db == 1) d = da;
        else return false;
        s.dims[r - 1 - k] = d;
    }
    *out = s;
    return true;
}

/// Writes to `strides` how far, in elements, to move in an operand of shape `in` for a step along each dimension of
/// `out`, the shape it is broadcast to.
///
/// `in` must broadcast to `out`, and `strides` must have room for `out.rank` entries. An entry is 0 where `in` has no
/// dimension, or has 1 and `out` does not, so that the same elements are read again. Any other is the row-major stride
/// of `in`'s dimension.
inline void broadcastStrides(const Shape& in, const Shape& out, i64* strides) {
    i64 stride = 1;
    for (u32 k = 0; k < out.rank; k++) {
        const u32 o = out.rank - 1 - k;
        if (k < in.rank) {
            const i64 d = in.dims[in.rank - 1 - k];
            strides[o] = (d == 1 && out.dims[o] != 1) ? 0 : stride;
            stride *= d;
        } else {
            strides[o] = 0;
        }
    }
}

// ---- Allocation and access ---------------------------------------------------------------------------

/// Returns the address of the tensor whose heap word is `v`, valid until the next GC point.
///
/// `v` must refer to a tensor (asserted), and must not be an embedded constant. The tensor may be in the collected heap
/// or in permanent space.
inline const Elm::ElmTensor* tensorAt(uint64_t v) {
    Elm::HPointer hp;
    std::memcpy(&hp, &v, sizeof hp);
    return Elm::alloc::tensorOf(hp);
}

/// Returns the address of the tensor `hp` for writing, valid until the next GC point.
///
/// `hp` must be a tensor (asserted) that the current kernel call allocated, and there must have been no GC point
/// since. Nor may a tensor that Elm code can reach be written to.
inline Elm::ElmTensor* tensorMut(Elm::HPointer hp) {
    return const_cast<Elm::ElmTensor*>(Elm::alloc::tensorOf(hp));
}

/// Allocates a tensor with elements of type `dtype` and shape `s`, and returns it, not rooted. A GC point.
///
/// `*data` is set to the address of the first element, which is valid until the next GC point. The elements are not
/// initialised, and the caller must write all of them before that GC point, and before the tensor is read or Elm code
/// can reach it.
///
/// `s.rank` must be at most `kTensorMaxRank`. That is not checked, and a higher one overruns an array. For any other
/// shape or type that a tensor cannot have, `allocTensorBlank` aborts.
inline Elm::HPointer newTensor(u8 dtype, const Shape& s, u8** data) {
    i64 dims[Elm::kTensorMaxRank];   // Outside the heap, as `allocTensorBlank` requires.
    for (u32 i = 0; i < s.rank; i++) dims[i] = s.dims[i];
    Elm::alloc::BlankTensor b = Elm::alloc::allocTensorBlank(dtype, s.rank, dims);
    *data = b.data;
    return b.hp;
}

/// Allocates an F64 tensor with the dimensions `dims`, and returns it, not rooted. A GC point.
///
/// `*out` is set to the address of the first element, which is valid until the next GC point. The elements are not
/// initialised, and the caller must write all of them before that GC point, and before the tensor is read or Elm code
/// can reach it.
///
/// There must be at most `kTensorMaxRank` dimensions (asserted). For dimensions that a tensor cannot have,
/// `allocTensorBlank` aborts.
inline Elm::HPointer newF64(std::initializer_list<i64> dims, double** out) {
    assert(dims.size() <= Elm::kTensorMaxRank && "newF64: rank above kTensorMaxRank");
    i64 shape[Elm::kTensorMaxRank];   // Outside the heap, as `allocTensorBlank` requires.
    u32 rank = 0;
    for (i64 d : dims) shape[rank++] = d;
    Elm::alloc::BlankTensor b = Elm::alloc::allocTensorBlank(Elm::TDT_F64, rank, shape);
    *out = reinterpret_cast<double*>(b.data);
    return b.hp;
}

/// Returns the address of the first element of the F64 tensor whose heap word is `v`, valid until the next GC point.
///
/// `v` must be as `tensorAt` requires, and the tensor must have element type F64 and exactly `count` elements (both
/// asserted).
inline const double* f64(uint64_t v, i64 count) {
    const Elm::ElmTensor* t = tensorAt(v);
    assert(t->dtype == Elm::TDT_F64 && "TensorOps::f64: not an F64 tensor");
    assert(Elm::tensorCount(t) == count && "TensorOps::f64: element count");
    (void)count;
    return reinterpret_cast<const double*>(Elm::tensorData(t));
}

// ---- Scalar conversions ------------------------------------------------------------------------------

/// Returns `x` converted as JavaScript's ToInt32 does it: truncated toward zero and wrapped modulo 2^32 into the signed
/// range. NaN and the infinities give 0.
inline int32_t toInt32(double x) {
#pragma clang fp contract(off)
    if (!std::isfinite(x)) return 0;
    double m = std::fmod(std::trunc(x), 4294967296.0);   // Exact: `fmod` does not round.
    if (m < 0) m += 4294967296.0;                        // Exact: `m` is an integer above -2^32.
    return static_cast<int32_t>(static_cast<uint32_t>(m));
}

/// Returns `x` converted as JavaScript's ToUint8 does it: truncated toward zero and wrapped modulo 256. NaN and the
/// infinities give 0.
inline uint8_t toUint8(double x) {
#pragma clang fp contract(off)
    if (!std::isfinite(x)) return 0;
    double m = std::fmod(std::trunc(x), 256.0);
    if (m < 0) m += 256.0;
    return static_cast<uint8_t>(m);
}

/// Returns `x` truncated toward zero, or the nearest bound of the 64-bit signed range if it is outside that range. NaN
/// gives 0.
inline int64_t toInt64Clamped(double x) {
    if (std::isnan(x)) return 0;
    if (x >= 9223372036854775808.0) return INT64_MAX;
    if (x < -9223372036854775808.0) return INT64_MIN;
    return static_cast<int64_t>(x);   // In range, so the cast is defined.
}

/// Returns `x` as a Boolean element: 0 for 0, -0 and NaN, and 1 for anything else.
inline uint8_t toBool(double x) {
    return (x == 0 || std::isnan(x)) ? 0 : 1;
}

// ---- Element access ----------------------------------------------------------------------------------

/// Returns element `i` of the elements at `data`, which are of type `dtype`, as a double.
///
/// F64, F32, I32 and U8 elements convert exactly, and an I64 element is rounded to the nearest double. A Boolean
/// element gives its stored byte, 0 or 1.
inline double readF64(u8 dtype, const u8* data, i64 i) {
    switch (dtype) {
        case Elm::TDT_F64: { double v; std::memcpy(&v, data + i * 8, 8); return v; }
        case Elm::TDT_F32: { float v; std::memcpy(&v, data + i * 4, 4); return static_cast<double>(v); }
        case Elm::TDT_I64: { int64_t v; std::memcpy(&v, data + i * 8, 8); return static_cast<double>(v); }
        case Elm::TDT_I32: { int32_t v; std::memcpy(&v, data + i * 4, 4); return static_cast<double>(v); }
        default: return static_cast<double>(data[i]);   // U8, Boolean
    }
}

/// Returns element `i` of the elements at `data`, which are of type `dtype`, as an Int. An I64 element is exact. Any
/// other is read by `readF64` and converted by `toInt64Clamped`.
inline int64_t readI64(u8 dtype, const u8* data, i64 i) {
    if (dtype == Elm::TDT_I64) {
        int64_t v;
        std::memcpy(&v, data + i * 8, 8);
        return v;
    }
    return toInt64Clamped(readF64(dtype, data, i));
}

/// Converts `x` to the element type `dtype` and stores it as element `i` of `data`.
///
/// F64 keeps it unchanged and F32 rounds it to the nearest single. I64 converts by `toInt64Clamped`, I32 by `toInt32`,
/// U8 by `toUint8` and Boolean by `toBool`.
inline void writeFromF64(u8 dtype, u8* data, i64 i, double x) {
    switch (dtype) {
        case Elm::TDT_F64: std::memcpy(data + i * 8, &x, 8); break;
        case Elm::TDT_F32: { float v = static_cast<float>(x); std::memcpy(data + i * 4, &v, 4); break; }
        case Elm::TDT_I64: { int64_t v = toInt64Clamped(x); std::memcpy(data + i * 8, &v, 8); break; }
        case Elm::TDT_I32: { int32_t v = toInt32(x); std::memcpy(data + i * 4, &v, 4); break; }
        case Elm::TDT_U8: data[i] = toUint8(x); break;
        default: data[i] = toBool(x); break;
    }
}

/// Converts the Int `x` to the element type `dtype` and stores it as element `i` of `data`.
///
/// I64 keeps it unchanged, and I32 and U8 keep its low bits. F64 and F32 round it to the nearest value, F32 directly
/// from the integer and not through a double. Boolean stores 0 for 0 and 1 for anything else.
inline void writeFromI64(u8 dtype, u8* data, i64 i, int64_t x) {
    switch (dtype) {
        case Elm::TDT_F64: { double v = static_cast<double>(x); std::memcpy(data + i * 8, &v, 8); break; }
        case Elm::TDT_F32: { float v = static_cast<float>(x); std::memcpy(data + i * 4, &v, 4); break; }
        case Elm::TDT_I64: std::memcpy(data + i * 8, &x, 8); break;
        case Elm::TDT_I32: {
            int32_t v = static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(x)));
            std::memcpy(data + i * 4, &v, 4);
            break;
        }
        case Elm::TDT_U8: data[i] = static_cast<uint8_t>(static_cast<uint64_t>(x)); break;
        default: data[i] = x != 0 ? 1 : 0; break;
    }
}

// ---- Element arithmetic ------------------------------------------------------------------------------

/// An arithmetic operation on two elements. What `Div` does with a zero divisor depends on the element type: see
/// `arithF64` and `arithI64`.
enum class Op { Add, Sub, Mul, Div };

/// Returns `a op b` in IEEE double arithmetic, so division by zero gives an infinity or NaN.
inline double arithF64(Op op, double a, double b) {
#pragma clang fp contract(off)
    switch (op) {
        case Op::Add: return a + b;
        case Op::Sub: return a - b;
        case Op::Mul: return a * b;
        default: return a / b;
    }
}

/// Returns `a op b` on 64-bit integers, wrapping around on overflow. Division truncates toward zero, and dividing by 0
/// gives 0. `INT64_MIN` divided by -1 wraps to `INT64_MIN`.
inline int64_t arithI64(Op op, int64_t a, int64_t b) {
    const uint64_t ua = static_cast<uint64_t>(a), ub = static_cast<uint64_t>(b);
    switch (op) {
        case Op::Add: return static_cast<int64_t>(ua + ub);
        case Op::Sub: return static_cast<int64_t>(ua - ub);
        case Op::Mul: return static_cast<int64_t>(ua * ub);
        default:
            if (b == 0) return 0;
            if (a == INT64_MIN && b == -1) return INT64_MIN;
            return a / b;
    }
}

/// Computes element `ia` of `a` `op` element `ib` of `b`, and stores the result as element `io` of `out`.
///
/// All three hold elements of type `dtype`, which must not be Boolean. That is not checked. The result may replace one
/// of the operands.
///
/// F64 is IEEE double arithmetic. F32 computes in double and rounds the result to single, which for these four
/// operations gives the same as single arithmetic. I64, I32 and U8 follow `arithI64`, with the result wrapped to the
/// width of the element.
inline void arithAt(Op op, u8 dtype, const u8* a, i64 ia, const u8* b, i64 ib, u8* out, i64 io) {
#pragma clang fp contract(off)
    switch (dtype) {
        case Elm::TDT_F64: {
            double x, y;
            std::memcpy(&x, a + ia * 8, 8);
            std::memcpy(&y, b + ib * 8, 8);
            double r = arithF64(op, x, y);
            std::memcpy(out + io * 8, &r, 8);
            break;
        }
        case Elm::TDT_F32: {
            float x, y;
            std::memcpy(&x, a + ia * 4, 4);
            std::memcpy(&y, b + ib * 4, 4);
            float r = static_cast<float>(arithF64(op, static_cast<double>(x), static_cast<double>(y)));
            std::memcpy(out + io * 4, &r, 4);
            break;
        }
        case Elm::TDT_I64: {
            int64_t x, y;
            std::memcpy(&x, a + ia * 8, 8);
            std::memcpy(&y, b + ib * 8, 8);
            int64_t r = arithI64(op, x, y);
            std::memcpy(out + io * 8, &r, 8);
            break;
        }
        case Elm::TDT_I32: {
            int32_t x, y;
            std::memcpy(&x, a + ia * 4, 4);
            std::memcpy(&y, b + ib * 4, 4);
            // Exact in 64 bits for every pair, including INT32_MIN / -1 = 2^31. The cast then wraps it.
            int64_t r64 = arithI64(op, x, y);
            int32_t r = static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(r64)));
            std::memcpy(out + io * 4, &r, 4);
            break;
        }
        default: {   // U8
            int64_t r64 = arithI64(op, a[ia], b[ib]);
            out[io] = static_cast<uint8_t>(static_cast<uint64_t>(r64));
            break;
        }
    }
}

/// Computes `a op b` element by element, with both operands broadcast to the shape `so`, and writes the results to
/// `out` in row-major order.
///
/// `a` has shape `sa` and `b` has shape `sb`. `so` must be the shape `broadcast` gives for them, and `out` must have
/// room for its elements. All elements are of type `dtype`, and each result is computed as `arithAt` says, which also
/// rules out Boolean. `out` must not overlap `a` or `b`, except that it may be an operand whose shape is `so`.
inline void binaryBroadcast(Op op, u8 dtype, const u8* a, const Shape& sa, const u8* b, const Shape& sb,
                            u8* out, const Shape& so) {
    const i64 n = so.count();
    if (n == 0) return;
    if (sa == so && sb == so) {
        for (i64 i = 0; i < n; i++) arithAt(op, dtype, a, i, b, i, out, i);
        return;
    }
    i64 stA[Elm::kTensorMaxRank], stB[Elm::kTensorMaxRank], idx[Elm::kTensorMaxRank] = {};
    broadcastStrides(sa, so, stA);
    broadcastStrides(sb, so, stB);
    i64 ia = 0, ib = 0;
    for (i64 i = 0; i < n; i++) {
        arithAt(op, dtype, a, ia, b, ib, out, i);
        // Steps `idx` to the next element of `so`, and `ia` and `ib` with it.
        for (u32 k = so.rank; k-- > 0;) {
            if (++idx[k] < so.dims[k]) {
                ia += stA[k];
                ib += stB[k];
                break;
            }
            ia -= stA[k] * (so.dims[k] - 1);
            ib -= stB[k] * (so.dims[k] - 1);
            idx[k] = 0;
        }
    }
}

/// Converts the `n` elements at `src`, of type `from`, to the type `to`, and writes them to `dst`. The two must not
/// overlap.
///
/// Equal types are copied byte for byte. From I64, `writeFromI64` converts the exact integer. From any other type,
/// `writeFromF64` converts what `readF64` gives.
inline void castCopy(u8 from, const u8* src, u8 to, u8* dst, i64 n) {
    if (from == to) {
        std::memcpy(dst, src, static_cast<size_t>(n) * Elm::tensorElemWidth(from));
        return;
    }
    if (from == Elm::TDT_I64) {
        for (i64 i = 0; i < n; i++) writeFromI64(to, dst, i, readI64(from, src, i));
        return;
    }
    for (i64 i = 0; i < n; i++) writeFromF64(to, dst, i, readF64(from, src, i));
}

// ---- Reductions --------------------------------------------------------------------------------------

/// Returns the sum of the `n` elements at `data`, which are of type `dtype`, or 0 if `n` is 0.
///
/// The elements are read by `readF64` and added as doubles in row-major order, so integers do not wrap around and an
/// F32 sum is not rounded to single. The sum starts from the first element and not from 0, so a single -0 gives -0.
inline double reduceSum(u8 dtype, const u8* data, i64 n) {
#pragma clang fp contract(off)
    if (n == 0) return 0.0;
    double acc = readF64(dtype, data, 0);
    for (i64 i = 1; i < n; i++) acc = acc + readF64(dtype, data, i);
    return acc;
}

/// Returns the index of the first NaN among the `n` elements at `data`, or of the first largest element if there is no
/// NaN. `n` must be at least 1.
///
/// The elements, of type `dtype`, are compared as `readF64` gives them, so I64 elements that round to the same double
/// count as equal.
inline i64 argmaxFirst(u8 dtype, const u8* data, i64 n) {
    i64 best = 0;
    double bv = readF64(dtype, data, 0);
    if (std::isnan(bv)) return 0;
    for (i64 i = 1; i < n; i++) {
        const double v = readF64(dtype, data, i);
        if (std::isnan(v)) return i;
        if (v > bv) {
            bv = v;
            best = i;
        }
    }
    return best;
}

// ---- Linear algebra ----------------------------------------------------------------------------------

/// Multiplies the `m` by `k` matrix `a` by the `k` by `n` matrix `b`, and writes the `m` by `n` product to `out`.
///
/// All three are row-major with elements of type `dtype`, which must not be Boolean. `out` must not overlap `a` or `b`.
///
/// Each entry starts as the first product of its row and column, and the other products are added to it in order. Every
/// multiplication and addition is done by `arithAt`, so it wraps or rounds in the element type. If `k` is 0 every entry
/// is 0.
inline void matmul(u8 dtype, const u8* a, const u8* b, u8* out, i64 m, i64 k, i64 n) {
    alignas(8) u8 prod[8];
    for (i64 i = 0; i < m; i++) {
        for (i64 j = 0; j < n; j++) {
            const i64 o = i * n + j;
            if (k == 0) {
                writeFromI64(dtype, out, o, 0);
                continue;
            }
            arithAt(Op::Mul, dtype, a, i * k, b, j, out, o);
            for (i64 p = 1; p < k; p++) {
                arithAt(Op::Mul, dtype, a, i * k + p, b, p * n + j, prod, 0);
                arithAt(Op::Add, dtype, out, o, prod, 0, out, o);
            }
        }
    }
}

/// Returns the dot product of the `n` elements at `a` and the `n` at `b`, as a double, or 0 if `n` is 0.
///
/// The elements are of type `dtype`, which must not be Boolean. The products are computed and added in the element
/// type, as `matmul` does for one entry, and only the final sum is converted, by `readF64`.
inline double dot(u8 dtype, const u8* a, const u8* b, i64 n) {
    if (n == 0) return 0.0;
    alignas(8) u8 acc[8];
    alignas(8) u8 prod[8];
    arithAt(Op::Mul, dtype, a, 0, b, 0, acc, 0);
    for (i64 p = 1; p < n; p++) {
        arithAt(Op::Mul, dtype, a, p, b, p, prod, 0);
        arithAt(Op::Add, dtype, acc, 0, prod, 0, acc, 0);
    }
    return readF64(dtype, acc, 0);
}

/// Inverts the `n` by `n` row-major matrix `a` into `inv`, and returns whether it could. The result is false if a pivot
/// is exactly 0, and `inv` is then not written.
///
/// The method is Gauss-Jordan elimination in double on `a` with the identity matrix to its right, held in `work`, which
/// must have room for `2 * n * n` doubles and not overlap `a` or `inv`. For each column c in turn:
///
/// 1. The pivot is the entry at or below row c with the largest absolute value in the column, the first of equals. Its
///    row is swapped with row c.
/// 2. Row c is divided by the pivot.
/// 3. From every other row, above and below, row c is subtracted, multiplied by that row's entry in column c.
///
/// The swap, the division and the subtraction cover whole rows, with no shortcut for entries known to become 0 or 1.
/// The exact steps decide how the result is rounded, so they are part of the contract.
///
/// NaN is not treated as singular. A NaN already in row c is kept as the pivot, one further down is never chosen, and
/// the result can then be true with NaN in `inv`.
inline bool inverseGaussJordan(const double* a, double* inv, double* work, i64 n) {
#pragma clang fp contract(off)
    const i64 w = 2 * n;
    for (i64 r = 0; r < n; r++)
        for (i64 j = 0; j < w; j++)
            work[r * w + j] = j < n ? a[r * n + j] : (j - n == r ? 1.0 : 0.0);
    for (i64 c = 0; c < n; c++) {
        i64 p = c;
        double best = std::fabs(work[c * w + c]);
        for (i64 r = c + 1; r < n; r++) {
            const double v = std::fabs(work[r * w + c]);
            if (v > best) {
                best = v;
                p = r;
            }
        }
        if (work[p * w + c] == 0) return false;
        if (p != c)
            for (i64 j = 0; j < w; j++) {
                const double t = work[c * w + j];
                work[c * w + j] = work[p * w + j];
                work[p * w + j] = t;
            }
        const double pv = work[c * w + c];
        for (i64 j = 0; j < w; j++) work[c * w + j] = work[c * w + j] / pv;
        for (i64 r = 0; r < n; r++) {
            if (r == c) continue;
            const double f = work[r * w + c];
            for (i64 j = 0; j < w; j++) work[r * w + j] = work[r * w + j] - f * work[c * w + j];
        }
    }
    for (i64 r = 0; r < n; r++)
        for (i64 j = 0; j < n; j++) inv[r * n + j] = work[r * w + n + j];
    return true;
}

// ---- Shape operations --------------------------------------------------------------------------------

/// Copies the elements at `src`, which have shape `s` and are `w` bytes wide, to `dst` in the order of the transposed
/// tensor, whose dimensions are those of `s` reversed. `src` and `dst` must not overlap.
inline void transposeCopy(const u8* src, const Shape& s, u32 w, u8* dst) {
    const i64 n = s.count();
    if (n == 0) return;
    if (s.rank <= 1) {
        std::memcpy(dst, src, static_cast<size_t>(n) * w);
        return;
    }
    // The row-major strides of the destination.
    i64 dstStride[Elm::kTensorMaxRank];
    {
        i64 st = 1;
        for (u32 k = 0; k < s.rank; k++) {   // Source dimension `k` is destination dimension `dk`.
            const u32 dk = s.rank - 1 - k;
            dstStride[dk] = st;
            st *= s.dims[k];
        }
    }
    // Walks the source in order, keeping `off` at the destination position of the element at `idx`.
    i64 idx[Elm::kTensorMaxRank] = {};
    i64 off = 0;
    for (i64 i = 0; i < n; i++) {
        std::memcpy(dst + off * w, src + i * w, w);
        for (u32 d = s.rank; d-- > 0;) {
            const i64 st = dstStride[s.rank - 1 - d];
            if (++idx[d] < s.dims[d]) {
                off += st;
                break;
            }
            off -= st * (s.dims[d] - 1);
            idx[d] = 0;
        }
    }
}

/// Copies a box out of the elements at `src`, which have shape `s` and are `w` bytes wide, to `dst` in row-major order.
///
/// The box takes the indices from `start[d]` up to but not including `end[d]` in each dimension d. Both arrays must
/// have `s.rank` entries, with 0 <= `start[d]` <= `end[d]` <= `s.dims[d]`, which is not checked. `src` and `dst` must
/// not overlap.
inline void sliceCopy(const u8* src, const Shape& s, u32 w, const i64* start, const i64* end, u8* dst) {
    Shape out;
    out.rank = s.rank;
    for (u32 d = 0; d < s.rank; d++) out.dims[d] = end[d] - start[d];
    const i64 n = out.count();
    if (n == 0) return;
    if (s.rank == 0) {
        std::memcpy(dst, src, w);
        return;
    }
    i64 srcStride[Elm::kTensorMaxRank];
    {
        i64 st = 1;
        for (u32 d = s.rank; d-- > 0;) {
            srcStride[d] = st;
            st *= s.dims[d];
        }
    }
    // Elements that differ only in the last dimension are adjacent in `src`, so each run of them is one copy.
    const u32 last = s.rank - 1;
    const i64 run = out.dims[last];
    const i64 rows = n / run;
    i64 idx[Elm::kTensorMaxRank] = {};
    u8* o = dst;
    for (i64 r = 0; r < rows; r++) {
        i64 off = 0;
        for (u32 d = 0; d < s.rank; d++) off += (start[d] + idx[d]) * srcStride[d];
        std::memcpy(o, src + off * w, static_cast<size_t>(run) * w);
        o += run * w;
        for (u32 d = last; d-- > 0;) {
            if (++idx[d] < out.dims[d]) break;
            idx[d] = 0;
        }
    }
}

/// Copies one tensor's part of a concatenation into the result.
///
/// Joining tensors along an axis splits the result into `outer` rows of `dstRowBytes` bytes, one for each combination
/// of indices before the axis. Every tensor gives each row one block, and those of `src` are `blockBytes` long and
/// follow one another. Block number `o` goes to `dst + o * dstRowBytes + dstOffset`, where `dstOffset` is the total
/// block size of the tensors that come before this one. `src` and `dst` must not overlap.
inline void concatCopy(const u8* src, i64 outer, size_t blockBytes, u8* dst, size_t dstRowBytes,
                       size_t dstOffset) {
    for (i64 o = 0; o < outer; o++)
        std::memcpy(dst + static_cast<size_t>(o) * dstRowBytes + dstOffset,
                    src + static_cast<size_t>(o) * blockBytes, blockBytes);
}

} // namespace Eco::TensorOps

#endif // ECO_EXPERIMENTAL_TENSOR_TENSOR_OPS_HPP
