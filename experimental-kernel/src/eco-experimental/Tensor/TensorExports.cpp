//===- TensorExports.cpp - C exports of Eco.Kernel.Tensor ------------------===//
//
// The Elm modules `Tensor` and `Tensor.Math` of eco/experimental leave the work on a tensor's elements to a
// kernel, a set of functions that compiled Elm code calls. This file is that kernel for native programs.
//
// A tensor is one heap object, `ElmTensor` in allocator/Heap.hpp, which holds an element type (its *dtype*), a shape
// and the elements in row-major order. TensorOps.hpp says how elements are computed and converted. What is left for
// this file is the boundary with Elm: it reads the arguments, checks them, allocates the result, and keeps the operands
// current meanwhile.
//
// Bad input is met in one of three ways:
//
// - Where the Elm API answers with a `Maybe`, the Elm code checks the input before it calls the kernel. The kernel then
//   returns a plain value. `inverse` is the exception: only the computation shows whether there is an inverse, so its
//   kernel makes the `Maybe`.
// - Most of those conditions are checked again here. A failure means that the Elm side let through what it should have
//   refused, and it ends the program with a message that says "internal error" (`internal`).
// - Misuse that the Elm API answers with a crash, such as adding tensors of different dtypes, is detected here. It ends
//   the program with a message for the user (`crash`).
//
// Both kinds of message go through `eco_crash`. A C++ exception, such as running out of memory for a `std::vector`, is
// reported by `ECO_KERNEL_GUARD` instead, which aborts.
//
// In the signatures, an Int is an `int64_t` and a Float a `double`. Any other Elm value is a `uint64_t`, the word of
// its `HPointer`, which `dec` and `enc` convert. A dtype is passed as the number of its `TensorDType`. A word that is
// returned is not rooted.
//
// A `const char*` parameter is the name of the Elm function, for a message, and must not be null.
//
// Allocating on the Elm heap may run a collection, which may move the operands. A kernel that needs an operand after
// that roots it, allocates the result, takes the operand's address again, and then writes every element of the result
// before anything else can collect. Others copy what they need out of the heap first. `map` cannot keep to this,
// because it calls Elm code between its writes. Its comment says what follows.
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

// Stops the compiler from fusing a multiplication and an addition into one operation that rounds once, as in `range`,
// which would change results. TensorOps.hpp sees to its own functions.
#pragma clang fp contract(off)

using namespace Eco::System;
using Eco::TensorOps::Op;
using Eco::TensorOps::Shape;
namespace ops = Eco::TensorOps;

namespace {

// ---- Crashes

/// Ends the program through `eco_crash`, which prints `Elm runtime error: ` and `msg` to stderr. The exit status is 1.
[[noreturn]] void crash(const std::string& msg) {
    eco_crash(HPtr::fromHPointer(alloc::allocStringFromUTF8(msg)));
}

/// Ends the program as `crash` does, with the message `Tensor.<fn>: internal error: <what>`. It is for input that the
/// Elm side should have refused.
[[noreturn]] void internal(const char* fn, const std::string& what) {
    crash(std::string("Tensor.") + fn + ": internal error: " + what);
}

// ---- Reading arguments

/// Returns the Int in the list element `v`, whose slot kind is `kind`: 0 if `v` refers to an `ElmInt`, and otherwise
/// the Int is in `v` itself.
i64 elemInt(Unboxable v, u8 kind) {
    if (kind != 0) return v.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(v.p))->value;
}

/// Returns the Float in the list element `v`, whose slot kind is `kind`: 0 if `v` refers to an `ElmFloat`, and
/// otherwise the Float is in `v` itself.
double elemFloat(Unboxable v, u8 kind) {
    if (kind != 0) return v.f;
    return static_cast<ElmFloat*>(Allocator::resolveFast(v.p))->value;
}

/// Returns a copy of the Ints in the `List Int` whose word is `w`. Does not allocate on the Elm heap.
std::vector<i64> readInts(uint64_t w) {
    std::vector<i64> out;
    for (alloc::ListCursor c(dec(w)); !c.done(); c.next()) out.push_back(elemInt(c.current(), c.currentKind()));
    return out;
}

/// Returns a copy of the Floats in the `List Float` whose word is `w`. Does not allocate on the Elm heap.
std::vector<double> readFloats(uint64_t w) {
    std::vector<double> out;
    for (alloc::ListCursor c(dec(w)); !c.done(); c.next())
        out.push_back(elemFloat(c.current(), c.currentKind()));
    return out;
}

/// Returns the number of elements a tensor of shape `s` has, or -1 if that is more than `kTensorMaxElements`. Unlike
/// `Shape::count`, it is safe for a product that does not fit in an `i64`.
i64 checkedCount(const Shape& s) {
    for (u32 i = 0; i < s.rank; i++)
        if (s.dims[i] == 0) return 0;
    i64 n = 1;
    for (u32 i = 0; i < s.rank; i++)
        if (__builtin_mul_overflow(n, s.dims[i], &n) || n > kTensorMaxElements) return -1;
    return n;
}

/// Returns the shape whose dimensions are the `List Int` with the word `w`. Does not allocate on the Elm heap.
///
/// Ends the program through `internal`, on behalf of the kernel `fn`, if there are more than `kTensorMaxRank`
/// dimensions, if one is negative, or if they give more than `kTensorMaxElements` elements.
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

/// Returns `code` as a `TensorDType`. If it is not one, ends the program through `internal`, on behalf of the kernel
/// `fn`.
u8 readDType(const char* fn, int64_t code) {
    if (code < 0 || code > TDT_Bool) internal(fn, "dtype code " + std::to_string(code));
    return static_cast<u8>(code);
}

/// Ends the program unless a result of shape `s` has at most `kTensorMaxElements` elements. The message is
/// `Tensor.<op>: the result would have <n> elements, more than <limit>`.
void checkResultSize(const char* op, const Shape& s) {
    if (checkedCount(s) >= 0) return;
    // The count may not fit in an `i64`, so the message gives the product computed in double.
    double n = 1;
    for (u32 i = 0; i < s.rank; i++) n = n * static_cast<double>(s.dims[i]);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.0f", n);
    crash(std::string("Tensor.") + op + ": the result would have " + buf + " elements, more than " +
          std::to_string(kTensorMaxElements));
}

/// Ends the program unless `ta` and `tb` have the same dtype and it is not Boolean. The message is
/// `Tensor.<op>: dtypes <x> and <y> differ` or `Tensor.<op>: Boolean tensors have no arithmetic`.
///
/// The first is tested first, so a Boolean tensor with one of another dtype is reported as a difference. `ta`
/// and `tb` must not be null.
void checkArith(const char* op, const ElmTensor* ta, const ElmTensor* tb) {
    if (ta->dtype != tb->dtype)
        crash(std::string("Tensor.") + op + ": dtypes " + ops::dtypeName(ta->dtype) + " and " +
              ops::dtypeName(tb->dtype) + " differ");
    if (ta->dtype == TDT_Bool) crash(std::string("Tensor.") + op + ": Boolean tensors have no arithmetic");
}

/// Returns the text of both shapes for a message, such as `[2,3] and [4]`.
std::string shapesText(const Shape& a, const Shape& b) {
    return ops::shapeText(a) + " and " + ops::shapeText(b);
}

// ---- Kernel bodies

/// Returns a new tensor holding `aw` `op` `bw`, computed element by element with the operands broadcast against each
/// other, as `ops::binaryBroadcast` does it. `name` is the Elm function's name, for messages.
///
/// Ends the program if `checkArith` or `checkResultSize` does, and, with the message
/// `Tensor.<name>: shapes <a> and <b> do not broadcast`, if the shapes are not compatible.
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

/// Returns a new tensor with the dtype and elements of `tw`, in the same order, and the shape `s`. `s` must have as
/// many elements as `tw`, which is not checked.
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

/// The layout that tells `eco_apply_closure_eval` the kinds of what `map` passes: one argument, a raw Float (kind 2).
constexpr auto kLayoutFloat1 = makeEvalParamLayout<1>(2, {2});

}  // namespace

extern "C" {

// ---- Construction

/// Returns a new tensor with the dtype `code`, the shape `shapeW` and the elements `xsW`, a `List Float` in row-major
/// order. Each is converted as `ops::writeFromF64` does.
///
/// A bad `code` or shape, or a list that is not as long as the shape needs, is an internal error.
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

/// Returns a new tensor as `fromList` does, but from a `List Int`. Each element is converted as `ops::writeFromI64`
/// does, so an I64 element is exact.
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

/// Returns a new tensor with the dtype `code` and the shape `shapeW`, in which every element is `x`, converted as
/// `ops::writeFromF64` does. A bad `code` or shape is an internal error.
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

/// Returns a new F64 tensor of rank 1 with `count` elements, where element i is `start + i * step`. Each is computed
/// from i and not from the element before it, so rounding errors do not add up. A `count` that is negative or above
/// `kTensorMaxElements` is an internal error.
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

/// Returns the dimensions of `tw` as a `List Int`.
uint64_t Eco_Kernel_Tensor_shape(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        std::vector<i64> dims(t->dims, t->dims + t->rank);
        return enc(alloc::listFromInts(dims));
    )
}

/// Returns the dtype of `tw`, as the number of its `TensorDType`.
int64_t Eco_Kernel_Tensor_dtype(uint64_t tw) {
    ECO_KERNEL_GUARD(return ops::tensorAt(tw)->dtype;)
}

/// Returns the number of elements of `tw`.
int64_t Eco_Kernel_Tensor_size(uint64_t tw) {
    ECO_KERNEL_GUARD(return tensorCount(ops::tensorAt(tw));)
}

/// Returns element `i` of `tw`, counted in row-major order, as a Float, converted as `ops::readF64` does. An `i` out of
/// range is an internal error.
double Eco_Kernel_Tensor_getFlat(int64_t i, uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (i < 0 || i >= tensorCount(t)) internal("getFlat", "index " + std::to_string(i));
        return ops::readF64(t->dtype, tensorData(t), i);
    )
}

/// Returns the elements of `tw` as a `List Float` in row-major order, converted as `ops::readF64` does.
uint64_t Eco_Kernel_Tensor_toList(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        std::vector<double> xs(static_cast<size_t>(n));
        for (i64 i = 0; i < n; i++) xs[static_cast<size_t>(i)] = ops::readF64(t->dtype, tensorData(t), i);
        return enc(alloc::listFromFloats(xs));
    )
}

/// Returns the elements of `tw` as a `List Int` in row-major order, converted as `ops::readI64` does.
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

/// Returns `a + b` as `binary` computes it.
uint64_t Eco_Kernel_Tensor_add(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("add", Op::Add, a, b);) }
/// Returns `a - b` as `binary` computes it.
uint64_t Eco_Kernel_Tensor_sub(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("sub", Op::Sub, a, b);) }
/// Returns the product of `a` and `b`, element by element, as `binary` computes it.
uint64_t Eco_Kernel_Tensor_mul(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("mul", Op::Mul, a, b);) }
/// Returns `a` divided by `b`, element by element, as `binary` computes it. An integer divided by 0 gives 0.
uint64_t Eco_Kernel_Tensor_div(uint64_t a, uint64_t b) { ECO_KERNEL_GUARD(return binary("div", Op::Div, a, b);) }

/// Returns a new tensor with the dtype and shape of `tw`, in which each element is the result of the Elm function `fw`,
/// a `Float -> Float`, for the element of `tw`. The elements are taken in row-major order, read as `ops::readF64` does
/// and stored as `ops::writeFromF64` does.
///
/// `fw` may allocate, so each call may run a collection. The function and both tensors are therefore rooted, and the
/// tensors' addresses are taken again for each element. That is not enough to keep the result intact. It is an ordinary
/// object and not marked as a builder, so once a collection has run, a background tenure job may copy it while it is
/// being filled. Elements written after they were copied can be missing from the tensor that Elm receives.
uint64_t Eco_Kernel_Tensor_map(uint64_t fw, uint64_t tw) {
    ECO_KERNEL_GUARD(
        HPointer f = dec(fw);
        HPointer t = dec(tw);
        const ElmTensor* tt = alloc::tensorOf(t);
        const u8 dt = tt->dtype;
        const Shape s = ops::shapeOf(tt);
        const i64 n = s.count();
        HPointer r = alloc::listNil();   // `guard` roots `r` before the result exists, so it needs a valid word.
        StackRootGuard guard(&f, &t, &r);
        u8* out;
        r = ops::newTensor(dt, s, &out);
        if (n == 0) return enc(r);
        {
            // `DirectCall` converts nothing, so it serves only a closure that takes and returns a raw Float (kind 2).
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

/// Returns a new tensor with the shape of `tw` and its elements converted to the dtype `code`, as `ops::castCopy` does.
/// A bad `code` is an internal error.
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

/// Returns a new tensor with the dtype and elements of `tw`, in the same order, and the shape `shapeW`. A bad shape, or
/// one with another number of elements, is an internal error.
uint64_t Eco_Kernel_Tensor_reshape(uint64_t shapeW, uint64_t tw) {
    ECO_KERNEL_GUARD(
        const Shape s = readShape("reshape", shapeW);
        if (s.count() != tensorCount(ops::tensorAt(tw))) internal("reshape", "element count");
        return copyWithShape(tw, s);
    )
}

/// Returns a new tensor with the dimensions of `tw` in reverse order, in which the element at an index is the element
/// of `tw` at the reversed index.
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

/// Returns a new tensor holding the part of `tw` whose index in each dimension d is at least `startsW[d]` and less than
/// `endsW[d]`. Both are a `List Int`. Dimensions beyond the end of the lists are kept whole.
///
/// It is an internal error if the lists differ in length or are longer than the rank, or if a pair does not satisfy
/// 0 <= start <= end <= dimension.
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

/// Returns a new tensor holding the tensors of `listW`, a `List Tensor`, joined in order along dimension `axis`, where
/// 0 is the outermost.
///
/// It is an internal error if the list is empty, if `axis` is not a dimension of the first tensor, if the tensors
/// differ in dtype, rank or a dimension other than `axis`, or if the result would have more than `kTensorMaxElements`
/// elements.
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

/// Returns the sum of the elements of `tw`, added as doubles whatever the dtype, as `ops::reduceSum` does. It is 0 if
/// there are none. A Boolean tensor ends the program with a message for the user.
double Eco_Kernel_Tensor_sum(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (t->dtype == TDT_Bool) crash("Tensor.sum: Boolean tensors have no arithmetic");
        return ops::reduceSum(t->dtype, tensorData(t), tensorCount(t));
    )
}

/// Returns the sum of the elements of `tw`, as `ops::reduceSum` gives it, divided by their number, or NaN if there are
/// none.
///
/// A Boolean tensor ends the program with a message for the user. The message names `Tensor.mean`, which is why this is
/// a kernel and not written in Elm with `sum`.
double Eco_Kernel_Tensor_mean(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        if (t->dtype == TDT_Bool) crash("Tensor.mean: Boolean tensors have no arithmetic");
        const i64 n = tensorCount(t);
        return ops::reduceSum(t->dtype, tensorData(t), n) / static_cast<double>(n);
    )
}

/// Returns the largest element of `tw` as a Float, or NaN if any element is NaN. I64 elements are compared, and
/// returned, rounded to double. An empty tensor is an internal error.
double Eco_Kernel_Tensor_max(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        if (n == 0) internal("max", "empty tensor");
        return ops::readF64(t->dtype, tensorData(t), ops::argmaxFirst(t->dtype, tensorData(t), n));
    )
}

/// Returns the row-major index of the first NaN in `tw`, or of the first largest element if there is no NaN. I64
/// elements that round to the same double count as equal. An empty tensor is an internal error.
int64_t Eco_Kernel_Tensor_argmax(uint64_t tw) {
    ECO_KERNEL_GUARD(
        const ElmTensor* t = ops::tensorAt(tw);
        const i64 n = tensorCount(t);
        if (n == 0) internal("argmax", "empty tensor");
        return ops::argmaxFirst(t->dtype, tensorData(t), n);
    )
}

// ---- Linear algebra

/// Returns the matrix product of `aw` and `bw` as a new tensor, computed in their dtype as `ops::matmul` does.
///
/// Ends the program with a message for the user if `checkArith` or `checkResultSize` does, or, with
/// `Tensor.matmul: shapes <a> and <b> do not match`, unless both have rank 2 and `aw` has as many columns as `bw` has
/// rows.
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

/// Returns the dot product of `aw` and `bw` as a Float. It is computed in their dtype, as `ops::dot` does, and then
/// converted.
///
/// Ends the program with a message for the user if `checkArith` does, or, with
/// `Tensor.dot: shapes <a> and <b> do not match`, unless both have rank 1 and the same length.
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

/// Returns the outer product of `aw` and `bw`, a new tensor of rank 2 in which element (i, j) is element i of `aw`
/// times element j of `bw`, computed in their dtype.
///
/// Ends the program with a message for the user if `checkArith` or `checkResultSize` does, or, with
/// `Tensor.outer: shapes <a> and <b> are not both rank 1`, if either has another rank.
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

/// Returns `Just` the inverse of the matrix `tw`, a new tensor of the same dtype, or `Nothing` if
/// `ops::inverseGaussJordan` meets a pivot of exactly 0. A matrix with NaN elements can therefore give `Just` a tensor
/// with NaN elements.
///
/// The computation is in double, and an F32 result is rounded at the end. It is an internal error if `tw` is not a
/// square matrix of dtype F64 or F32.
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
        // ordinary Maybe: Maybe Tensor, a kernel-owned payload
        if (!ops::inverseGaussJordan(a.data(), inv.data(), work.data(), n)) return enc(alloc::nothing());
        Shape s = ops::shapeOf(t);
        u8* out;
        HPointer r = ops::newTensor(dt, s, &out);
        for (size_t i = 0; i < nn; i++) ops::writeFromF64(dt, out, static_cast<i64>(i), inv[i]);
        // `just` allocates, and roots the tensor itself while it does.
        // ordinary Maybe: Maybe Tensor, a kernel-owned payload
        return enc(alloc::just(alloc::boxed(r), true));
    )
}

// ---- Bytes

/// Returns the elements of `tw` as a Bytes value: in row-major order, each little-endian and as wide as the dtype, with
/// nothing before or between them. A Boolean is one byte, 0 or 1. More than `UINT32_MAX` bytes abort the process.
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

/// Returns a new tensor with the dtype `code` and the shape `shapeW`, whose elements are read from the Bytes value
/// `bytesW` in the form `toBytes` writes. For a Boolean, any byte other than 0 is stored as 1.
///
/// A bad `code` or shape, or a number of bytes that is not what they need, is an internal error.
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

// ---- Tensor.Math
//
// The vectors and matrices of elm-explorations/linear-algebra are F64 tensors already: a Vec2, Vec3 or Vec4 has shape
// [2], [3] or [4], and a Mat4 has shape [4,4]. Each conversion therefore returns the word it is given, and copies and
// checks nothing. `Tensor.Math` checks the dtype and shape before it calls one of the `to` functions.

/// Returns the Vec2 `v` as a tensor: the same object.
uint64_t Eco_Kernel_Tensor_fromVec2(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
/// Returns the Vec3 `v` as a tensor: the same object.
uint64_t Eco_Kernel_Tensor_fromVec3(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
/// Returns the Vec4 `v` as a tensor: the same object.
uint64_t Eco_Kernel_Tensor_fromVec4(uint64_t v) { ECO_KERNEL_GUARD(return v;) }
/// Returns the Mat4 `m` as a tensor: the same object. A Mat4 is stored column by column and a tensor is read row by
/// row, so the tensor is the transpose of the matrix.
uint64_t Eco_Kernel_Tensor_fromMat4(uint64_t m) { ECO_KERNEL_GUARD(return m;) }
/// Returns the tensor `t` as a Vec2: the same object. `t` must be F64 with shape [2], which is not checked.
uint64_t Eco_Kernel_Tensor_toVec2(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
/// Returns the tensor `t` as a Vec3: the same object. `t` must be F64 with shape [3], which is not checked.
uint64_t Eco_Kernel_Tensor_toVec3(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
/// Returns the tensor `t` as a Vec4: the same object. `t` must be F64 with shape [4], which is not checked.
uint64_t Eco_Kernel_Tensor_toVec4(uint64_t t) { ECO_KERNEL_GUARD(return t;) }
/// Returns the tensor `t` as a Mat4: the same object, so the rows of `t` become the columns of the matrix. `t` must be
/// F64 with shape [4,4], which is not checked.
uint64_t Eco_Kernel_Tensor_toMat4(uint64_t t) { ECO_KERNEL_GUARD(return t;) }

}  // extern "C"
