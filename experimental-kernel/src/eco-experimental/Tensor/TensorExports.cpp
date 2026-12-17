//===- TensorExports.cpp - C exports of Eco.Kernel.Tensor ------------------===//
//
// The native kernel behind eco/experimental's `Tensor` and `Tensor.Math`
// (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md), over the runtime's tensor object
// (HEAP_099, `ElmTensor` in allocator/Heap.hpp) and the shared operations of TensorOps.hpp.
//
// Validation lives in Elm (Design 2): every check whose failure is a `Maybe` runs in `Tensor.elm` before the
// kernel call, so these kernels return plain values and build no package type except `inverse`'s `Maybe`.
// The kernels still check their preconditions and crash with an "internal error" message when Elm passed
// bad input (a defect, not a user error). The crashes the API decides (D7) go through `eco_crash` with the
// messages of Design 2:
//   Tensor.<op>: shapes <a> and <b> do not broadcast           add, sub, mul, div
//   Tensor.<op>: dtypes <x> and <y> differ                      every binary operation
//   Tensor.<op>: Boolean tensors have no arithmetic             add .. div, sum, mean, matmul, dot, outer
//   Tensor.matmul: shapes <a> and <b> do not match
//   Tensor.dot: shapes <a> and <b> do not match
//   Tensor.outer: shapes <a> and <b> are not both rank 1
// and, for a result past the element limit, `Tensor.<op>: the result would have <n> elements, more than
// 2147483639`.
//
// The ABI: a boxed value (a tensor, a list, a closure, Bytes, a Maybe) crosses as its `uint64_t` word, an
// Int as `int64_t`, a Float as `double`; nothing primitive is boxed. A dtype crosses as its code (02's
// `TensorDType`: F64 0, F32 1, I64 2, I32 3, U8 4, Boolean 5).
//
// GC (Design 5): each kernel reads what it needs, roots its heap operands, allocates its result, then
// re-resolves every operand and writes; `map` re-reads both tensors after every call of the closure.
//
// The eight `Tensor.Math` conversions return their argument: linear-algebra's Vec2, Vec3, Vec4 and Mat4 are
// F64 tensors of shape [2], [3], [4] and [4,4] (plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-
// tensor.md), so the conversion is the identity; `Tensor.Math` checks dtype and shape before a `to*`.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "eco-experimental/Tensor/TensorOps.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"
#include "DirectCall.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// No FMA contraction anywhere in this file (ruling M6); TensorOps.hpp's functions carry their own pragma.
#pragma clang fp contract(off)

using namespace Eco::System;
using Eco::TensorOps::Op;
using Eco::TensorOps::Shape;
namespace ops = Eco::TensorOps;

namespace {

// ---- Crashes

/// Ends the program with `Elm runtime error: <msg>` and status 1 (`eco_crash`).
[[noreturn]] void crash(const std::string& msg) {
    eco_crash(HPtr::fromHPointer(alloc::allocStringFromUTF8(msg)));
}

/// A defect: Elm passed what its validation should have refused.
[[noreturn]] void internal(const char* fn, const std::string& what) {
    crash(std::string("Tensor.") + fn + ": internal error: " + what);
}

// ---- Reading arguments

/// The Int in list element `v` of slot kind `kind` (unboxed, or a boxed ElmInt).
i64 elemInt(Unboxable v, u8 kind) {
    if (kind != 0) return v.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(v.p))->value;
}

/// The Float in list element `v` of slot kind `kind` (unboxed, or a boxed ElmFloat).
double elemFloat(Unboxable v, u8 kind) {
    if (kind != 0) return v.f;
    return static_cast<ElmFloat*>(Allocator::resolveFast(v.p))->value;
}

/// The Ints of the `List Int` word `w`. Does not allocate on the heap.
std::vector<i64> readInts(uint64_t w) {
    std::vector<i64> out;
    for (alloc::ListCursor c(dec(w)); !c.done(); c.next()) out.push_back(elemInt(c.current(), c.currentKind()));
    return out;
}

/// The Floats of the `List Float` word `w`. Does not allocate on the heap.
std::vector<double> readFloats(uint64_t w) {
    std::vector<double> out;
    for (alloc::ListCursor c(dec(w)); !c.done(); c.next())
        out.push_back(elemFloat(c.current(), c.currentKind()));
    return out;
}

/// The element count of `s`, or -1 when it exceeds `kTensorMaxElements` (overflow included).
i64 checkedCount(const Shape& s) {
    for (u32 i = 0; i < s.rank; i++)
        if (s.dims[i] == 0) return 0;
    i64 n = 1;
    for (u32 i = 0; i < s.rank; i++)
        if (__builtin_mul_overflow(n, s.dims[i], &n) || n > kTensorMaxElements) return -1;
    return n;
}

/// The shape the `List Int` word `w` gives, checked as `Tensor.elm` checks it (at most 8 dimensions, none
/// negative, at most `kTensorMaxElements` elements).
Shape readShape(const char* fn, uint64_t w) {
    std::vector<i64> dims = readInts(w);
    if (dims.size() > kTensorMaxRank) internal(fn, "rank " + std::to_string(dims.size()));
    Shape s;
    s.rank = static_cast<u32>(dims.size());
    for (u32 i = 0; i < s.rank; i++) {
        if (dims[i] < 0) internal(fn, "negative dimension");
        s.dims[i] = dims[i];
    }
    if (checkedCount(s) < 0) internal(fn, "too many elements");
    return s;
}

/// The dtype code `code`, checked.
u8 readDType(const char* fn, int64_t code) {
    if (code < 0 || code > TDT_Bool) internal(fn, "dtype code " + std::to_string(code));
    return static_cast<u8>(code);
}

/// Crashes unless `s` (the result of `op` on shapes `a` and `b`) fits the element limit.
void checkResultSize(const char* op, const Shape& s) {
    if (checkedCount(s) >= 0) return;
    // The exact count may overflow; report it as a double product.
    double n = 1;
    for (u32 i = 0; i < s.rank; i++) n = n * static_cast<double>(s.dims[i]);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.0f", n);
    crash(std::string("Tensor.") + op + ": the result would have " + buf + " elements, more than " +
          std::to_string(kTensorMaxElements));
}

/// The common checks of a binary arithmetic operation `op` on `ta` and `tb`: equal dtypes, not Boolean.
void checkArith(const char* op, const ElmTensor* ta, const ElmTensor* tb) {
    if (ta->dtype != tb->dtype)
        crash(std::string("Tensor.") + op + ": dtypes " + ops::dtypeName(ta->dtype) + " and " +
              ops::dtypeName(tb->dtype) + " differ");
    if (ta->dtype == TDT_Bool) crash(std::string("Tensor.") + op + ": Boolean tensors have no arithmetic");
}

std::string shapesText(const Shape& a, const Shape& b) {
    return ops::shapeText(a) + " and " + ops::shapeText(b);
}

// ---- Kernel bodies

uint64_t binary(const char* name, Op op, uint64_t aw, uint64_t bw) {
    HPointer a = dec(aw), b = dec(bw);
    const ElmTensor* ta = alloc::tensorOf(a);
    const ElmTensor* tb = alloc::tensorOf(b);
    checkArith(name, ta, tb);
    const u8 dt = ta->dtype;
    const Shape sa = ops::shapeOf(ta), sb = ops::shapeOf(tb);
    Shape so;
    if (!ops::broadcast(sa, sb, &so))
        crash(std::string("Tensor.") + name + ": shapes " + shapesText(sa, sb) + " do not broadcast");
    checkResultSize(name, so);
    StackRootGuard guard(&a, &b);
    u8* out;
    HPointer r = ops::newTensor(dt, so, &out);
    ops::binaryBroadcast(op, dt, tensorData(alloc::tensorOf(a)), sa, tensorData(alloc::tensorOf(b)), sb, out, so);
    return enc(r);
}

/// A copy of the tensor `t` with shape `s` (same count) and its elements in order.
uint64_t copyWithShape(uint64_t tw, const Shape& s) {
    HPointer t = dec(tw);
    const ElmTensor* tt = alloc::tensorOf(t);
    const u8 dt = tt->dtype;
    const i64 n = tensorCount(tt);
    StackRootGuard guard(&t);
    u8* out;
    HPointer r = ops::newTensor(dt, s, &out);
    if (n > 0) std::memcpy(out, tensorData(alloc::tensorOf(t)), static_cast<size_t>(n) * tensorElemWidth(dt));
    return enc(r);
}

// `map`'s fallback call layout: one unboxed Float argument.
constexpr auto kLayoutFloat1 = makeEvalParamLayout<1>(2, {2});

}  // namespace

extern "C" {

// ---- Construction

/// `fromList code shape xs`: `xs` (as many as the shape's count) written into a new tensor.
uint64_t Eco_Kernel_Tensor_fromList(int64_t code, uint64_t shapeW, uint64_t xsW) {
    ECO_KERNEL_GUARD(
        const u8 dt = readDType("fromList", code);
        const Shape s = readShape("fromList", shapeW);
        std::vector<double> xs = readFloats(xsW);
        if (static_cast<i64>(xs.size()) != s.count()) internal("fromList", "element count");
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        for (size_t i = 0; i < xs.size(); i++) ops::writeFromF64(dt, out, static_cast<i64>(i), xs[i]);
        return enc(r);
    )
}

/// `fromIntList code shape xs`: as `fromList` from Ints (exact for I64).
uint64_t Eco_Kernel_Tensor_fromIntList(int64_t code, uint64_t shapeW, uint64_t xsW) {
    ECO_KERNEL_GUARD(
        const u8 dt = readDType("fromIntList", code);
        const Shape s = readShape("fromIntList", shapeW);
        std::vector<i64> xs = readInts(xsW);
        if (static_cast<i64>(xs.size()) != s.count()) internal("fromIntList", "element count");
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        for (size_t i = 0; i < xs.size(); i++) ops::writeFromI64(dt, out, static_cast<i64>(i), xs[i]);
        return enc(r);
    )
}

/// `fill code shape x`: every element `x`, converted.
uint64_t Eco_Kernel_Tensor_fill(int64_t code, uint64_t shapeW, double x) {
    ECO_KERNEL_GUARD(
        const u8 dt = readDType("fill", code);
        const Shape s = readShape("fill", shapeW);
        const i64 n = s.count();
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        for (i64 i = 0; i < n; i++) ops::writeFromF64(dt, out, i, x);
        return enc(r);
    )
}

/// `range start step count`: the rank-1 F64 tensor of `start + toFloat i * step` for i in [0, count).
uint64_t Eco_Kernel_Tensor_range(double start, double step, int64_t count) {
    ECO_KERNEL_GUARD(
        if (count < 0 || count > kTensorMaxElements) internal("range", "count " + std::to_string(count));
        Shape s;
        s.rank = 1;
        s.dims[0] = count;
        u8* out;
        HPointer r = ops::newTensor(TDT_F64, s, &out);
        double* d = reinterpret_cast<double*>(out);
        for (int64_t i = 0; i < count; i++) d[i] = start + static_cast<double>(i) * step;
        return enc(r);
    )
}

// ---- Inspection

uint64_t Eco_Kernel_Tensor_shape(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        std::vector<i64> dims(t->dims, t->dims + t->rank);
        return enc(alloc::listFromInts(dims));
    )
}

int64_t Eco_Kernel_Tensor_dtype(uint64_t tw) {
    ECO_KERNEL_GUARD(return ops::tensorAt(tw)->dtype;)
}

int64_t Eco_Kernel_Tensor_size(uint64_t tw) {
    ECO_KERNEL_GUARD(return tensorCount(ops::tensorAt(tw));)
}

/// Element `i` (row-major) read as a Float; `Tensor.get` computed `i` from a checked index.
double Eco_Kernel_Tensor_getFlat(int64_t i, uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (i < 0 || i >= tensorCount(t)) internal("getFlat", "index " + std::to_string(i));
        return ops::readF64(t->dtype, tensorData(t), i);
    )
}

uint64_t Eco_Kernel_Tensor_toList(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        std::vector<double> xs(static_cast<size_t>(n));
        for (i64 i = 0; i < n; i++) xs[static_cast<size_t>(i)] = ops::readF64(t->dtype, tensorData(t), i);
        return enc(alloc::listFromFloats(xs));
    )
}

uint64_t Eco_Kernel_Tensor_toIntList(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        std::vector<i64> xs(static_cast<size_t>(n));
        for (i64 i = 0; i < n; i++) xs[static_cast<size_t>(i)] = ops::readI64(t->dtype, tensorData(t), i);
        return enc(alloc::listFromInts(xs));
    )
}

// ---- Element-wise

uint64_t Eco_Kernel_Tensor_add(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("add", Op::Add, a, b);) }
uint64_t Eco_Kernel_Tensor_sub(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("sub", Op::Sub, a, b);) }
uint64_t Eco_Kernel_Tensor_mul(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("mul", Op::Mul, a, b);) }
uint64_t Eco_Kernel_Tensor_div(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("div", Op::Div, a, b);) }

/// `map f t`: each element read as a Float, `f` applied, the result written back converted. The closure,
/// the input and the result are rooted; both tensors are re-resolved after every call, which may collect.
uint64_t Eco_Kernel_Tensor_map(uint64_t fw, uint64_t tw) {
    ECO_KERNEL_GUARD(
        HPointer f = dec(fw);
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const u8 dt = tt->dtype;
        const Shape s = ops::shapeOf(tt);
        const i64 n = s.count();
        HPointer r = alloc::listNil();   // a constant until the result exists
        StackRootGuard guard(&f, &t, &r);
        u8* out;
        r = ops::newTensor(dt, s, &out);
        if (n == 0) return enc(r);
        {
            DirectCall dc(&f, 1);
            if (dc.ok() && dc.argKind(0) == 2 && dc.resultKind() == 2) {
                for (i64 i = 0; i < n; i++) {
                    const double x = ops::readF64(dt, tensorData(alloc::tensorOf(t)), i);
                    uint64_t arg;
                    std::memcpy(&arg, &x, 8);
                    const uint64_t res = dc.call(&arg);
                    double y;
                    std::memcpy(&y, &res, 8);
                    ops::writeFromF64(dt, tensorData(ops::tensorMut(r)), i, y);
                }
                return enc(r);
            }
        }
        const auto* layout = asLayout(&kLayoutFloat1);
        for (i64 i = 0; i < n; i++) {
            const double x = ops::readF64(dt, tensorData(alloc::tensorOf(t)), i);
            int64_t args[1];
            std::memcpy(&args[0], &x, 8);
            double y = 0;
            eco_apply_closure_eval(HPtr::fromHPointer(f), args, 1, layout, &y, /*desired_kind=*/2);
            ops::writeFromF64(dt, tensorData(ops::tensorMut(r)), i, y);
        }
        return enc(r);
    )
}

/// `cast code t`: every element converted to the element type `code`.
uint64_t Eco_Kernel_Tensor_cast(int64_t code, uint64_t tw) {
    ECO_KERNEL_GUARD(
        const u8 to = readDType("cast", code);
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const u8 from = tt->dtype;
        const Shape s = ops::shapeOf(tt);
        StackRootGuard guard(&t);
        u8* out;
        HPointer r = ops::newTensor(to, s, &out);
        ops::castCopy(from, tensorData(alloc::tensorOf(t)), to, out, s.count());
        return enc(r);
    )
}

// ---- Shape operations

uint64_t Eco_Kernel_Tensor_reshape(uint64_t shapeW, uint64_t tw) {
    ECO_KERNEL_GUARD(
        const Shape s = readShape("reshape", shapeW);
        if (s.count() != tensorCount(ops::tensorAt(tw))) internal("reshape", "element count");
        return copyWithShape(tw, s);
    )
}

uint64_t Eco_Kernel_Tensor_transpose(uint64_t tw) {
    ECO_KERNEL_GUARD(
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const u8 dt = tt->dtype;
        const Shape s = ops::shapeOf(tt);
        Shape rs;
        rs.rank = s.rank;
        for (u32 i = 0; i < s.rank; i++) rs.dims[i] = s.dims[s.rank - 1 - i];
        StackRootGuard guard(&t);
        u8* out;
        HPointer r = ops::newTensor(dt, rs, &out);
        ops::transposeCopy(tensorData(alloc::tensorOf(t)), s, tensorElemWidth(dt), out);
        return enc(r);
    )
}

/// `slice starts ends t`: the box `[starts[d], ends[d])` of each leading dimension, the rest whole.
uint64_t Eco_Kernel_Tensor_slice(uint64_t startsW, uint64_t endsW, uint64_t tw) {
    ECO_KERNEL_GUARD(
        std::vector<i64> st = readInts(startsW);
        std::vector<i64> en = readInts(endsW);
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const u8 dt = tt->dtype;
        const Shape s = ops::shapeOf(tt);
        if (st.size() != en.size() || st.size() > s.rank) internal("slice", "bounds");
        i64 start[kTensorMaxRank];
        i64 end[kTensorMaxRank];
        Shape rs;
        rs.rank = s.rank;
        for (u32 d = 0; d < s.rank; d++) {
            start[d] = d < st.size() ? st[d] : 0;
            end[d] = d < en.size() ? en[d] : s.dims[d];
            if (start[d] < 0 || start[d] > end[d] || end[d] > s.dims[d]) internal("slice", "bounds");
            rs.dims[d] = end[d] - start[d];
        }
        StackRootGuard guard(&t);
        u8* out;
        HPointer r = ops::newTensor(dt, rs, &out);
        ops::sliceCopy(tensorData(alloc::tensorOf(t)), s, tensorElemWidth(dt), start, end, out);
        return enc(r);
    )
}

/// `concat axis ts`: the tensors joined along `axis`; same dtype and rank, other dimensions equal (checked
/// by Elm).
uint64_t Eco_Kernel_Tensor_concat(int64_t axis, uint64_t listW) {
    ECO_KERNEL_GUARD(
        HPointer list = dec(listW);
        Shape first;
        u8 dt = 0;
        i64 total = 0;
        size_t count = 0;
        for (alloc::ListCursor c(list); !c.done(); c.next()) {
            const ElmTensor* t = alloc::tensorOf(c.current().p);
            const Shape s = ops::shapeOf(t);
            if (count == 0) {
                first = s;
                dt = t->dtype;
                if (axis < 0 || axis >= static_cast<int64_t>(s.rank)) internal("concat", "axis");
            } else {
                if (t->dtype != dt || s.rank != first.rank) internal("concat", "dtype or rank");
                for (u32 d = 0; d < s.rank; d++)
                    if (d != static_cast<u32>(axis) && s.dims[d] != first.dims[d]) internal("concat", "dimensions");
            }
            total += s.dims[axis];
            count++;
        }
        if (count == 0) internal("concat", "empty list");
        Shape rs = first;
        rs.dims[axis] = total;
        if (checkedCount(rs) < 0) internal("concat", "too many elements");
        const u32 w = tensorElemWidth(dt);
        i64 outer = 1;
        i64 inner = 1;
        for (u32 d = 0; d < static_cast<u32>(axis); d++) outer *= rs.dims[d];
        for (u32 d = static_cast<u32>(axis) + 1; d < rs.rank; d++) inner *= rs.dims[d];
        StackRootGuard guard(&list);
        u8* out;
        HPointer r = ops::newTensor(dt, rs, &out);
        if (rs.count() > 0) {
            const size_t rowBytes = static_cast<size_t>(total * inner) * w;
            size_t offset = 0;
            for (alloc::ListCursor c(list); !c.done(); c.next()) {
                const ElmTensor* t = alloc::tensorOf(c.current().p);
                const size_t block = static_cast<size_t>(t->dims[axis] * inner) * w;
                ops::concatCopy(tensorData(t), outer, block, out, rowBytes, offset);
                offset += block;
            }
        }
        return enc(r);
    )
}

// ---- Reductions

double Eco_Kernel_Tensor_sum(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (t->dtype == TDT_Bool) crash("Tensor.sum: Boolean tensors have no arithmetic");
        return ops::reduceSum(t->dtype, tensorData(t), tensorCount(t));
    )
}

/// `mean t`: `sum t / toFloat (size t)`, NaN when empty. A kernel (not Elm over `sum`) so that its crash
/// names `Tensor.mean`.
double Eco_Kernel_Tensor_mean(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (t->dtype == TDT_Bool) crash("Tensor.mean: Boolean tensors have no arithmetic");
        const i64 n = tensorCount(t);
        return ops::reduceSum(t->dtype, tensorData(t), n) / static_cast<double>(n);
    )
}

/// The largest element (NaN if any is NaN); the tensor is not empty (Elm checked).
double Eco_Kernel_Tensor_max(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        if (n == 0) internal("max", "empty tensor");
        return ops::readF64(t->dtype, tensorData(t), ops::argmaxFirst(t->dtype, tensorData(t), n));
    )
}

int64_t Eco_Kernel_Tensor_argmax(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        if (n == 0) internal("argmax", "empty tensor");
        return ops::argmaxFirst(t->dtype, tensorData(t), n);
    )
}

// ---- Linear algebra

uint64_t Eco_Kernel_Tensor_matmul(uint64_t aw, uint64_t bw) {
    ECO_KERNEL_GUARD(
        HPointer a = dec(aw);
        HPointer b = dec(bw);
        const ElmTensor* ta = alloc::tensorOf(a);
        const ElmTensor* tb = alloc::tensorOf(b);
        checkArith("matmul", ta, tb);
        const Shape sa = ops::shapeOf(ta);
        const Shape sb = ops::shapeOf(tb);
        if (sa.rank != 2 || sb.rank != 2 || sa.dims[1] != sb.dims[0])
            crash("Tensor.matmul: shapes " + shapesText(sa, sb) + " do not match");
        const u8 dt = ta->dtype;
        Shape rs;
        rs.rank = 2;
        rs.dims[0] = sa.dims[0];
        rs.dims[1] = sb.dims[1];
        checkResultSize("matmul", rs);
        StackRootGuard guard(&a, &b);
        u8* out;
        HPointer r = ops::newTensor(dt, rs, &out);
        ops::matmul(dt, tensorData(alloc::tensorOf(a)), tensorData(alloc::tensorOf(b)), out, sa.dims[0], sa.dims[1],
                    sb.dims[1]);
        return enc(r);
    )
}

double Eco_Kernel_Tensor_dot(uint64_t aw, uint64_t bw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* ta = ops::tensorAt(aw);
        const ElmTensor* tb = ops::tensorAt(bw);
        checkArith("dot", ta, tb);
        const Shape sa = ops::shapeOf(ta);
        const Shape sb = ops::shapeOf(tb);
        if (sa.rank != 1 || sb.rank != 1 || sa.dims[0] != sb.dims[0])
            crash("Tensor.dot: shapes " + shapesText(sa, sb) + " do not match");
        return ops::dot(ta->dtype, tensorData(ta), tensorData(tb), sa.dims[0]);
    )
}

uint64_t Eco_Kernel_Tensor_outer(uint64_t aw, uint64_t bw) {
    ECO_KERNEL_GUARD(
        HPointer a = dec(aw);
        HPointer b = dec(bw);
        const ElmTensor* ta = alloc::tensorOf(a);
        const ElmTensor* tb = alloc::tensorOf(b);
        checkArith("outer", ta, tb);
        const Shape sa = ops::shapeOf(ta);
        const Shape sb = ops::shapeOf(tb);
        if (sa.rank != 1 || sb.rank != 1)
            crash("Tensor.outer: shapes " + shapesText(sa, sb) + " are not both rank 1");
        const u8 dt = ta->dtype;
        const i64 m = sa.dims[0];
        const i64 n = sb.dims[0];
        Shape rs;
        rs.rank = 2;
        rs.dims[0] = m;
        rs.dims[1] = n;
        checkResultSize("outer", rs);
        StackRootGuard guard(&a, &b);
        u8* out;
        HPointer r = ops::newTensor(dt, rs, &out);
        const u8* da = tensorData(alloc::tensorOf(a));
        const u8* db = tensorData(alloc::tensorOf(b));
        for (i64 i = 0; i < m; i++)
            for (i64 j = 0; j < n; j++) ops::arithAt(Op::Mul, dt, da, i, db, j, out, i * n + j);
        return enc(r);
    )
}

/// `inverse t`: Just the inverse of the square F64 or F32 matrix `t` (Gauss-Jordan in double, the result in
/// `t`'s element type), or Nothing when a pivot is exactly 0.
uint64_t Eco_Kernel_Tensor_inverse(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const u8 dt = t->dtype;
        if (t->rank != 2 || t->dims[0] != t->dims[1] || (dt != TDT_F64 && dt != TDT_F32))
            internal("inverse", "not a square F64 or F32 matrix");
        const i64 n = t->dims[0];
        const size_t nn = static_cast<size_t>(n * n);
        std::vector<double> a(nn);
        std::vector<double> inv(nn);
        std::vector<double> work(2 * nn);
        for (size_t i = 0; i < nn; i++) a[i] = ops::readF64(dt, tensorData(t), static_cast<i64>(i));
        if (!ops::inverseGaussJordan(a.data(), inv.data(), work.data(), n)) return enc(alloc::nothing());
        Shape s = ops::shapeOf(t);
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        for (size_t i = 0; i < nn; i++) ops::writeFromF64(dt, out, static_cast<i64>(i), inv[i]);
        // `just` roots the tensor across its allocation.
        return enc(alloc::just(alloc::boxed(r), true));
    )
}

// ---- Bytes

/// `toBytes t`: the elements, row-major, little-endian, no header; Boolean as 0 or 1.
uint64_t Eco_Kernel_Tensor_toBytes(uint64_t tw) {
    static_assert(std::endian::native == std::endian::little, "tensor storage is little-endian");
    ECO_KERNEL_GUARD(
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const size_t len = static_cast<size_t>(tensorCount(tt)) * tensorElemWidth(tt->dtype);
        StackRootGuard guard(&t);
        alloc::BlankByteBuffer b = alloc::allocByteBufferBlank(len);
        if (len > 0) std::memcpy(b.bytes, tensorData(alloc::tensorOf(t)), len);
        return enc(b.hp);
    )
}

/// `fromBytes code shape bytes`: a tensor whose elements are `bytes` read little-endian (width checked by
/// Elm); a Boolean byte other than 0 becomes 1.
uint64_t Eco_Kernel_Tensor_fromBytes(int64_t code, uint64_t shapeW, uint64_t bytesW) {
    ECO_KERNEL_GUARD(
        const u8 dt = readDType("fromBytes", code);
        const Shape s = readShape("fromBytes", shapeW);
        HPointer bytes = dec(bytesW);
        const size_t len = static_cast<size_t>(s.count()) * tensorElemWidth(dt);
        if (alloc::byteBufferLength(alloc::resolveBytesOrNull(bytes)) != len) internal("fromBytes", "width");
        StackRootGuard guard(&bytes);
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        if (len > 0) {
            alloc::ByteBufferView v = alloc::byteBufferView(alloc::resolveBytesOrNull(bytes));
            std::memcpy(out, v.data, len);
            if (dt == TDT_Bool)
                for (size_t i = 0; i < len; i++) out[i] = out[i] != 0 ? 1 : 0;
        }
        return enc(r);
    )
}

// ---- Tensor.Math: linear-algebra's values are F64 tensors already (zero copy)

uint64_t Eco_Kernel_Tensor_fromVec2(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
uint64_t Eco_Kernel_Tensor_fromVec3(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
uint64_t Eco_Kernel_Tensor_fromVec4(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
uint64_t Eco_Kernel_Tensor_fromMat4(uint64_t m) { ECO_KERNEL_GUARD(return m;) }
uint64_t Eco_Kernel_Tensor_toVec2(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
uint64_t Eco_Kernel_Tensor_toVec3(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
uint64_t Eco_Kernel_Tensor_toVec4(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
uint64_t Eco_Kernel_Tensor_toMat4(uint64_t t) { ECO_KERNEL_GUARD(return t;) }

}  // extern "C"
