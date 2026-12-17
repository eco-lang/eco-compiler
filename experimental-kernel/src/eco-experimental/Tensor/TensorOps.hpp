//===- TensorOps.hpp - Shared operations on Tag_Tensor values --------------===//
//
// The operations that the kernels working on tensors (HEAP_099, `ElmTensor` in allocator/Heap.hpp) share:
// eco/experimental's `Tensor` module (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, which
// owns this header; its kernel is TensorExports.cpp beside it) and elm-explorations/linear-algebra's MJS
// kernel (elm-explorations-kernel/src/linear-algebra/MJSExports.cpp, which includes it through a PRIVATE
// include path and created the core `newF64`/`f64`, plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-
// tensor.md step 2).
//
// Rules (rulings M6 and M7 of plans/eco-0.3.0-elm-explorations.md):
// - Header-only: `inline` functions and templates only, so that a program using linear-algebra links no
//   eco/experimental archive for it. If an operation ever needs a .cpp, its object goes into
//   EcoExperimental_Tensor and the plan that adds it checks that the native link places the explorations
//   archives before the experimental ones.
// - It includes the runtime's allocator headers and nothing from any kernel folder.
// - A function that does floating-point arithmetic starts its body with `#pragma clang fp contract(off)`
//   (ruling M6: no FMA contraction, so results equal JavaScript's and Java's bit for bit), inside the body so
//   that the pragma neither leaks into the includer nor depends on its flags. Every target that includes
//   this header also compiles with -ffp-contract=off.
// - Reductions, `matmul` and `dot` add in row-major order, left to right, starting from the first term
//   (the Tensor module's contract, Design 3): no reassociation, no vectorised or parallel sum.
//
// GC discipline (Design 5). The functions here that allocate (`newTensor`, `newF64`) are GC points; the
// others do not allocate. A kernel computes its result's shape, allocates the result with its operands
// rooted, then re-resolves every operand (`tensorAt`) and writes. No raw element pointer is kept across an
// allocation or a call into Elm.
//
// Element conversions (Design 3's table). Every element reads as a double (`readF64`); a double written
// into an element converts as `writeFromF64` says (ToInt32, ToUint8 and the I64 clamp are written out,
// never C casts, whose out-of-range behaviour is undefined); an Int written converts as `writeFromI64`.
//
// Element arithmetic (`arith`): F64 IEEE double; F32 computed in double from the widened operands and
// rounded to single (the same result as single arithmetic for + - * /); I64, I32 and U8 wrap around;
// integer division truncates toward zero, x / 0 is 0, and the most negative value divided by -1 wraps to
// itself. Boolean has no arithmetic (the kernels crash before calling it).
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

/// A tensor shape held outside the heap: `rank` dimensions, each >= 0.
struct Shape {
    u32 rank = 0;
    i64 dims[Elm::kTensorMaxRank] = {};

    /// The element count: the product of the dimensions, 1 for rank 0. A zero dimension gives 0 whatever
    /// the others are. The caller keeps the shape within `kTensorMaxElements` (asserted products never
    /// overflow: each kernel validates first).
    i64 count() const {
        for (u32 i = 0; i < rank; i++)
            if (dims[i] == 0) return 0;
        i64 n = 1;
        for (u32 i = 0; i < rank; i++) n *= dims[i];
        return n;
    }

    bool operator==(const Shape& o) const {
        if (rank != o.rank) return false;
        for (u32 i = 0; i < rank; i++)
            if (dims[i] != o.dims[i]) return false;
        return true;
    }
};

/// The shape of `t`.
inline Shape shapeOf(const Elm::ElmTensor* t) {
    Shape s;
    s.rank = t->rank;
    for (u32 i = 0; i < s.rank; i++) s.dims[i] = t->dims[i];
    return s;
}

/// `s` as Elm prints a list of Ints: `[2,3]`, `[]` for rank 0 (the crash messages of Design 2).
inline std::string shapeText(const Shape& s) {
    std::string out = "[";
    for (u32 i = 0; i < s.rank; i++) {
        if (i > 0) out += ',';
        out += std::to_string(static_cast<long long>(s.dims[i]));
    }
    out += ']';
    return out;
}

/// The Elm constructor name of the element type `dtype` (`Tensor.DType`).
inline const char* dtypeName(u8 dtype) {
    static const char* const kNames[] = {"F64", "F32", "I64", "I32", "U8", "Boolean"};
    return dtype <= Elm::TDT_Bool ? kNames[dtype] : "?";
}

/// numpy broadcasting: the shapes are aligned at their last dimension; each pair of dimensions must be
/// equal or one of them 1, and the result takes the other one (so 1 against 0 gives 0). Writes the result
/// shape to `*out` and returns true, or returns false when the shapes do not broadcast.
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

/// The element strides of an operand of shape `in` broadcast to the shape `out` (whose rank is at least
/// `in`'s): the row-major stride of each of `in`'s dimensions, 0 where `in` has 1 (or no dimension) and
/// `out` does not.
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

/// The object of the tensor word `v` (an encoded HPointer), which must be a tensor (asserted). Valid until
/// the next allocation on this thread. `v` may name an object of the heap or of PermanentSpace.
inline const Elm::ElmTensor* tensorAt(uint64_t v) {
    Elm::HPointer hp;
    std::memcpy(&hp, &v, sizeof hp);
    return Elm::alloc::tensorOf(hp);
}

/// The object of the rooted tensor `hp`; as `tensorAt`. Writable: only for a tensor this kernel call
/// allocated and has not returned yet.
inline Elm::ElmTensor* tensorMut(Elm::HPointer hp) {
    return const_cast<Elm::ElmTensor*>(Elm::alloc::tensorOf(hp));
}

/// Allocates a tensor of element type `dtype` and shape `s`, returns its word and sets `*data` to its first
/// element. The elements are not written; `*data` is valid until the next allocation on this thread. A GC
/// point: the caller holds no unrooted heap value across it.
inline Elm::HPointer newTensor(u8 dtype, const Shape& s, u8** data) {
    i64 dims[Elm::kTensorMaxRank];   // not in the heap, as allocTensorBlank requires
    for (u32 i = 0; i < s.rank; i++) dims[i] = s.dims[i];
    Elm::alloc::BlankTensor b = Elm::alloc::allocTensorBlank(dtype, s.rank, dims);
    *data = b.data;
    return b.hp;
}

/// Allocates an F64 tensor of shape `dims` (at most `kTensorMaxRank` of them) and returns its word, with
/// `*out` set to its first element. The elements are not written; `*out` is valid until the next
/// allocation on this thread, so the caller writes every element before anything else allocates. A GC
/// point: the caller holds no unrooted heap value across it.
inline Elm::HPointer newF64(std::initializer_list<i64> dims, double** out) {
    assert(dims.size() <= Elm::kTensorMaxRank && "newF64: rank above kTensorMaxRank");
    i64 shape[Elm::kTensorMaxRank];   // not in the heap, as allocTensorBlank requires
    u32 rank = 0;
    for (i64 d : dims) shape[rank++] = d;
    Elm::alloc::BlankTensor b = Elm::alloc::allocTensorBlank(Elm::TDT_F64, rank, shape);
    *out = reinterpret_cast<double*>(b.data);
    return b.hp;
}

/// Returns the elements of the F64 tensor whose word is `v`, which must hold `count` elements (both
/// asserted). The pointer is valid until the next allocation on this thread. `v` may be an object of the
/// heap or of PermanentSpace (a promoted CAF).
inline const double* f64(uint64_t v, i64 count) {
    const Elm::ElmTensor* t = tensorAt(v);
    assert(t->dtype == Elm::TDT_F64 && "TensorOps::f64: not an F64 tensor");
    assert(Elm::tensorCount(t) == count && "TensorOps::f64: element count");
    (void)count;
    return reinterpret_cast<const double*>(Elm::tensorData(t));
}

// ---- Scalar conversions (Design 3's table) -----------------------------------------------------------

/// JavaScript's ToInt32: NaN and ±Infinity give 0; otherwise truncate and wrap modulo 2^32.
inline int32_t toInt32(double x) {
#pragma clang fp contract(off)
    if (!std::isfinite(x)) return 0;
    double m = std::fmod(std::trunc(x), 4294967296.0);   // exact: fmod of doubles is exact
    if (m < 0) m += 4294967296.0;                        // exact: |m| < 2^32
    return static_cast<int32_t>(static_cast<uint32_t>(m));
}

/// JavaScript's ToUint8: NaN and ±Infinity give 0; otherwise truncate and wrap modulo 256.
inline uint8_t toUint8(double x) {
#pragma clang fp contract(off)
    if (!std::isfinite(x)) return 0;
    double m = std::fmod(std::trunc(x), 256.0);
    if (m < 0) m += 256.0;
    return static_cast<uint8_t>(m);
}

/// The I64 rule: NaN gives 0; truncate toward zero; below -2^63, or at or above 2^63, clamp to the bounds.
inline int64_t toInt64Clamped(double x) {
    if (std::isnan(x)) return 0;
    if (x >= 9223372036854775808.0) return INT64_MAX;
    if (x < -9223372036854775808.0) return INT64_MIN;
    return static_cast<int64_t>(x);   // in range: the conversion truncates toward zero
}

/// The Boolean rule: 0 for 0, -0 and NaN; 1 otherwise.
inline uint8_t toBool(double x) {
    return (x == 0 || std::isnan(x)) ? 0 : 1;
}

// ---- Element access ----------------------------------------------------------------------------------

/// Element `i` of `data` (of element type `dtype`) read as a double: F32 widens exactly, integers round to
/// the nearest double, Boolean is 0 or 1.
inline double readF64(u8 dtype, const u8* data, i64 i) {
    switch (dtype) {
        case Elm::TDT_F64: { double v; std::memcpy(&v, data + i * 8, 8); return v; }
        case Elm::TDT_F32: { float v; std::memcpy(&v, data + i * 4, 4); return static_cast<double>(v); }
        case Elm::TDT_I64: { int64_t v; std::memcpy(&v, data + i * 8, 8); return static_cast<double>(v); }
        case Elm::TDT_I32: { int32_t v; std::memcpy(&v, data + i * 4, 4); return static_cast<double>(v); }
        default: return static_cast<double>(data[i]);   // U8, Boolean
    }
}

/// Element `i` of `data` read as an Int, as by `cast I64`: an I64 element exactly, any other as
/// `toInt64Clamped` of its `readF64`.
inline int64_t readI64(u8 dtype, const u8* data, i64 i) {
    if (dtype == Elm::TDT_I64) {
        int64_t v;
        std::memcpy(&v, data + i * 8, 8);
        return v;
    }
    return toInt64Clamped(readF64(dtype, data, i));
}

/// Writes the double `x` into element `i` of `data` (of element type `dtype`), converted by the table:
/// F64 unchanged, F32 rounded to the nearest single, I64 clamped, I32 ToInt32, U8 ToUint8, Boolean 0 or 1.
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

/// Writes the Int `x` into element `i` of `data`: I64 unchanged, I32 and U8 wrap, F64 and F32 rounded to
/// the nearest (directly from the integer), Boolean 1 unless 0.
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

enum class Op { Add, Sub, Mul, Div };

/// `a op b` in IEEE double.
inline double arithF64(Op op, double a, double b) {
#pragma clang fp contract(off)
    switch (op) {
        case Op::Add: return a + b;
        case Op::Sub: return a - b;
        case Op::Mul: return a * b;
        default: return a / b;
    }
}

/// `a op b` on 64-bit integers, wrapping; division truncates, x / 0 is 0, INT64_MIN / -1 is INT64_MIN.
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

/// Element `ia` of `a` op element `ib` of `b`, both of element type `dtype` (not Boolean), written to
/// element `io` of `out` in that type's arithmetic.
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
            // In 64 bits (exact for every pair, and INT32_MIN / -1 = 2^31), then wrapped to 32.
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

/// The element-wise `a op b` of `a` (shape `sa`) and `b` (shape `sb`), broadcast to `so`, all of element
/// type `dtype`, written to `out` in row-major order. Does not allocate.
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
        // Advance the row-major multi-index, keeping the operands' offsets in step.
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

/// Converts the `n` elements of `src` (element type `from`) into `dst` (element type `to`): a plain copy
/// for equal types, `writeFromI64` from I64 (exact for I64 targets), `writeFromF64` of `readF64` otherwise.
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

/// The sum of the `n` elements read as doubles, in row-major order from the first element (so a single
/// -0 sums to -0); 0 when `n` is 0.
inline double reduceSum(u8 dtype, const u8* data, i64 n) {
#pragma clang fp contract(off)
    if (n == 0) return 0.0;
    double acc = readF64(dtype, data, 0);
    for (i64 i = 1; i < n; i++) acc = acc + readF64(dtype, data, i);
    return acc;
}

/// The row-major index of the first NaN element if there is one, else of the first maximum; `n` > 0.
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

/// `[m,k]` `a` times `[k,n]` `b` into `[m,n]` `out`, all of element type `dtype` (not Boolean): each entry is
/// the `p = 0` product, then each further product added for `p` ascending, in the element type's
/// arithmetic (0 when `k` is 0). Does not allocate.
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

/// The dot product of the `n`-element `a` and `b` (element type `dtype`, not Boolean), by `matmul`'s rule,
/// read as a double. Does not allocate.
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

/// Gauss-Jordan elimination with partial pivoting of the `n`-by-`n` row-major matrix `a`, in double, into
/// `inv` (row-major). `work` holds `2*n*n` doubles of scratch. The pivot of column c is the row at or below
/// c with the largest absolute value in that column, the first on ties; returns false when a pivot is
/// exactly 0 (the matrix is singular). Each step: swap the pivot row up, divide it by the pivot, then for
/// every other row r subtract `a[r][c]` times it, across the whole augmented row, rows and columns
/// ascending.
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

/// Copies `src` (shape `s`, element width `w`) into `dst` with the dimensions reversed (the transpose).
inline void transposeCopy(const u8* src, const Shape& s, u32 w, u8* dst) {
    const i64 n = s.count();
    if (n == 0) return;
    if (s.rank <= 1) {
        std::memcpy(dst, src, static_cast<size_t>(n) * w);
        return;
    }
    // The destination's row-major strides, then each source index's position read through them reversed.
    i64 dstStride[Elm::kTensorMaxRank];
    {
        i64 st = 1;
        for (u32 k = 0; k < s.rank; k++) {   // destination dimension k is source dimension rank-1-k
            const u32 dk = s.rank - 1 - k;
            dstStride[dk] = st;
            st *= s.dims[k];
        }
    }
    // dstStride[dk] is the stride of destination dimension dk; source dimension d maps to destination
    // dimension rank-1-d.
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

/// Copies the box `[start[d], end[d])` of every dimension of `src` (shape `s`, element width `w`) into
/// `dst`, row-major.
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
    // Copy runs along the last dimension.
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

/// Appends to `dst` at block offset: copies, for each of `outer` outer indices, a block of `blockBytes`
/// bytes from `src` (whose blocks are contiguous) into `dst` at `outer index * dstRowBytes + dstOffset`.
/// The building block of `concat` along an axis.
inline void concatCopy(const u8* src, i64 outer, size_t blockBytes, u8* dst, size_t dstRowBytes,
                       size_t dstOffset) {
    for (i64 o = 0; o < outer; o++)
        std::memcpy(dst + static_cast<size_t>(o) * dstRowBytes + dstOffset,
                    src + static_cast<size_t>(o) * blockBytes, blockBytes);
}

} // namespace Eco::TensorOps

#endif // ECO_EXPERIMENTAL_TENSOR_TENSOR_OPS_HPP
