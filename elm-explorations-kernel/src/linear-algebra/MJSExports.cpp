//===- MJSExports.cpp - elm-explorations/linear-algebra's MJS kernel -------===//
//
// The native kernel of elm-explorations/linear-algebra must give the numbers that the package's JavaScript kernel,
// `src/Elm/Kernel/MJS.js` in linear-algebra 1.0.3, gives. This file is therefore a port of MJS.js, function by
// function. `ExplorationsKernelExports.h` states what each kernel returns, and how vectors, matrices and records are
// stored.
//
// Floating-point results depend on how a formula is written, so the arithmetic below is fixed, not a matter of style:
//
// - Each formula has the operations and the operand order of MJS.js. Where MJS.js computes `1.0 / x` and multiplies by
//   it, so does this file, because dividing by `x` can round differently.
// - A sum starts from its first term. Started from 0.0, a sum of terms that are all -0 would be +0. For this reason
//   the sums are written out.
// - A multiplication and an addition are not fused into one operation that rounds once. The pragma below forbids this
//   to a compiler that honours it, and `CMakeLists.txt` also passes `-ffp-contract=off` when this file is compiled.
//
// The exceptions to equal bits are `m4x4makePerspective`, `m4x4makeRotate` and `m4x4rotate`. They call `std::tan`,
// `std::sin` or `std::cos`, whose results can differ from those of JavaScript's functions.
//
// Each allocation on the Elm heap in this file is a GC point, as `HeapHelpers.hpp` defines it: it may move the
// objects that the arguments refer to. A kernel that returns an `HPtr` copies the numbers it needs into C++ arrays,
// computes there, and allocates only then, so no argument has to be rooted. A new tensor is filled before anything
// else is allocated. Only `m4x4inverse` allocates twice. The kernels that return a `double` allocate nothing, so they
// may read the heap in place.
//
// The formulas are MJS.js's, which carries this notice:
//
//   Copyright (c) 2010 Mozilla Corporation
//   Copyright (c) 2010 Vladimir Vukicevic
//   Copyright (c) 2013 John Mayer
//   Copyright (c) 2018 Andrey Kuzmin
//
//   Permission is hereby granted, free of charge, to any person
//   obtaining a copy of this software and associated documentation
//   files (the "Software"), to deal in the Software without
//   restriction, including without limitation the rights to use,
//   copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the
//   Software is furnished to do so, subject to the following
//   conditions:
//
//   The above copyright notice and this permission notice shall be
//   included in all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
//   EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
//   OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
//   HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
//   WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
//   FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
//   OTHER DEALINGS IN THE SOFTWARE.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "allocator/HeapHelpers.hpp"
#include "eco-experimental/Tensor/TensorOps.hpp"

#include <cmath>
#include <vector>

// No multiplication and addition below may be fused, as the file comment explains.
#pragma clang fp contract(off)

using namespace Elm;
using namespace Elm::Kernel;

namespace {

// ---- Reading and building values
//
// A pointer parameter in this section must not be null.

/// Copies the elements of `v`, a Vec2, Vec3, Vec4 or Mat4, into `out`, which must have room for `n`.
///
/// `v` must have exactly `n` elements (asserted).
void load(HPtr v, double* out, i64 n) {
    const double* d = Eco::TensorOps::f64(v.toBits(), n);
    for (i64 i = 0; i < n; i++) out[i] = d[i];
}

/// Returns a new F64 tensor of shape `dims` that holds a copy of the `n` elements at `xs`. A GC point.
///
/// `n` must be the product of `dims`; this is not checked. `xs` must not point into the Elm heap, because it is read
/// after the allocation.
HPtr make(std::initializer_list<i64> dims, const double* xs, i64 n) {
    double* out;
    HPointer t = Eco::TensorOps::newF64(dims, &out);
    for (i64 i = 0; i < n; i++) out[i] = xs[i];
    return HPtr::fromHPointer(t);
}

/// Returns a new Vec2 of the 2 elements at `xs`, which must be as `make` requires. A GC point.
HPtr make2(const double* xs) { return make({2}, xs, 2); }
/// Returns a new Vec3 of the 3 elements at `xs`, which must be as `make` requires. A GC point.
HPtr make3(const double* xs) { return make({3}, xs, 3); }
/// Returns a new Vec4 of the 4 elements at `xs`, which must be as `make` requires. A GC point.
HPtr make4(const double* xs) { return make({4}, xs, 4); }
/// Returns a new Mat4 of the 16 elements at `xs`, column by column. `xs` must be as `make` requires. A GC point.
HPtr make16(const double* xs) { return make({4, 4}, xs, 16); }

/// Returns the Float in slot `i` of `r`, whether the slot holds it raw or as a boxed `ElmFloat`.
///
/// A slot whose kind is not 2, the kind of a raw Float, is taken to hold a boxed one. This is not checked. `r` must not
/// be null, and `i` must be less than its number of fields.
double floatSlot(const Record* r, u32 i) {
    if (recordSlotKind(r, i) == 2) return r->values[i].f;
    const void* box = Export::toPtr(Export::encode(r->values[i].p));
    return static_cast<const ElmFloat*>(box)->value;
}

/// Copies the fields of the record `rec`, in slot order, into `out`, which must have room for `n`.
///
/// `rec` must have exactly `n` fields (asserted), and all of them must be Floats, which is not checked.
void loadRecord(HPtr rec, double* out, u32 n) {
    const Record* r = static_cast<const Record*>(Export::toPtr(rec.toBits()));
    assert(r && r->header.tag == Tag_Record && r->header.size == n && "MJS: record of the wrong shape");
    for (u32 i = 0; i < n; i++) out[i] = floatSlot(r, i);
}

/// Returns a new record whose slots hold the `n` Floats at `xs` raw, in that order. A GC point.
///
/// `mask` gives the kind of each slot in 2 bits, slot 0 in the lowest. It must be the `kMask` constant for `n` slots.
HPtr makeRecord(const double* xs, u32 n, u64 mask) {
    std::vector<Unboxable> values(n);
    for (u32 i = 0; i < n; i++) values[i].f = xs[i];
    return HPtr::fromHPointer(alloc::record(values, mask));
}

/// The kind mask of a `{ x, y }` record: 2 slots of kind 2, a raw Float.
constexpr u64 kMaskVec2 = 0xA;
/// The kind mask of a `{ x, y, z }` record: 3 slots of kind 2, a raw Float.
constexpr u64 kMaskVec3 = 0x2A;
/// The kind mask of a `{ x, y, z, w }` record: 4 slots of kind 2, a raw Float.
constexpr u64 kMaskVec4 = 0xAA;
/// The kind mask of the record form of a Mat4: 16 slots of kind 2, a raw Float.
constexpr u64 kMaskMat4 = 0xAAAAAAAA;

/// The value of JavaScript's `Math.PI`. The usual `M_PI` is not standard C++.
constexpr double kPi = 3.141592653589793;

// ---- Formulas on plain arrays
//
// Each function up to `m4x4transposeLocal` is the MJS.js function of the same name after its `_MJS_` prefix. `a`, `b`
// and `m` are read and `r` receives the result. None may be null. An array has 2, 3 or 4 elements for a vector, as
// the function's name says, and 16 for a matrix. A matrix is stored column by column, except on the record side of
// the two record conversions, which use `m4x4transposeLocal` to change between that order and row by row. Where
// MJS.js passes one of its module-level scratch arrays, the kernels below pass a local array. Nothing here allocates
// on the Elm heap, so an argument may point into it.

/// Returns the length of the vector `a`.
double v2lengthLocal(const double* a) {
    return std::sqrt(a[0] * a[0] + a[1] * a[1]);
}

/// Writes `a - b` to `r`.
void v3subLocal(const double* a, const double* b, double* r) {
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    r[2] = a[2] - b[2];
}

/// Returns the length of the vector `a`.
double v3lengthLocal(const double* a) {
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

/// Writes `a` multiplied by 1 / |a| to `r`. The elements are NaN if `a` is the zero vector.
///
/// `a` and `r` may be the same array: each element is read before it is written.
void v3normalizeLocal(const double* a, double* r) {
    double im = 1.0 / v3lengthLocal(a);
    r[0] = a[0] * im;
    r[1] = a[1] * im;
    r[2] = a[2] * im;
}

/// Writes `a - b` multiplied by 1 / |a - b| to `r`. The elements are NaN if `a` equals `b`.
void v3directionLocal(const double* a, const double* b, double* r) {
    v3subLocal(a, b, r);
    v3normalizeLocal(r, r);
}

/// Returns the dot product of `a` and `b`.
double v3dotLocal(const double* a, const double* b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/// Writes the cross product of `a` and `b`, in that order, to `r`, which must be neither of them.
void v3crossLocal(const double* a, const double* b, double* r) {
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
}

/// Returns the length of the vector `a`.
double v4lengthLocal(const double* a) {
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
}

/// Writes to `r` the perspective projection that `Elm_Kernel_MJS_m4x4makeFrustum` returns for the same arguments.
void m4x4makeFrustumLocal(double left, double right, double bottom, double top, double znear, double zfar,
                          double* r) {
    r[0] = 2 * znear / (right - left);
    r[1] = 0;
    r[2] = 0;
    r[3] = 0;
    r[4] = 0;
    r[5] = 2 * znear / (top - bottom);
    r[6] = 0;
    r[7] = 0;
    r[8] = (right + left) / (right - left);
    r[9] = (top + bottom) / (top - bottom);
    r[10] = -(zfar + znear) / (zfar - znear);
    r[11] = -1;
    r[12] = 0;
    r[13] = 0;
    r[14] = -2 * zfar * znear / (zfar - znear);
    r[15] = 0;
}

/// Writes to `r` the orthographic projection that `Elm_Kernel_MJS_m4x4makeOrtho` returns for the same arguments.
void m4x4makeOrthoLocal(double left, double right, double bottom, double top, double znear, double zfar,
                        double* r) {
    r[0] = 2 / (right - left);
    r[1] = 0;
    r[2] = 0;
    r[3] = 0;
    r[4] = 0;
    r[5] = 2 / (top - bottom);
    r[6] = 0;
    r[7] = 0;
    r[8] = 0;
    r[9] = 0;
    r[10] = -2 / (zfar - znear);
    r[11] = 0;
    r[12] = -(right + left) / (right - left);
    r[13] = -(top + bottom) / (top - bottom);
    r[14] = -(zfar + znear) / (zfar - znear);
    r[15] = 1;
}

/// Writes the matrix product `a b` to `r`.
void m4x4mulLocal(const double* a, const double* b, double* r) {
    double a11 = a[0];
    double a21 = a[1];
    double a31 = a[2];
    double a41 = a[3];
    double a12 = a[4];
    double a22 = a[5];
    double a32 = a[6];
    double a42 = a[7];
    double a13 = a[8];
    double a23 = a[9];
    double a33 = a[10];
    double a43 = a[11];
    double a14 = a[12];
    double a24 = a[13];
    double a34 = a[14];
    double a44 = a[15];
    double b11 = b[0];
    double b21 = b[1];
    double b31 = b[2];
    double b41 = b[3];
    double b12 = b[4];
    double b22 = b[5];
    double b32 = b[6];
    double b42 = b[7];
    double b13 = b[8];
    double b23 = b[9];
    double b33 = b[10];
    double b43 = b[11];
    double b14 = b[12];
    double b24 = b[13];
    double b34 = b[14];
    double b44 = b[15];

    r[0] = a11 * b11 + a12 * b21 + a13 * b31 + a14 * b41;
    r[1] = a21 * b11 + a22 * b21 + a23 * b31 + a24 * b41;
    r[2] = a31 * b11 + a32 * b21 + a33 * b31 + a34 * b41;
    r[3] = a41 * b11 + a42 * b21 + a43 * b31 + a44 * b41;
    r[4] = a11 * b12 + a12 * b22 + a13 * b32 + a14 * b42;
    r[5] = a21 * b12 + a22 * b22 + a23 * b32 + a24 * b42;
    r[6] = a31 * b12 + a32 * b22 + a33 * b32 + a34 * b42;
    r[7] = a41 * b12 + a42 * b22 + a43 * b32 + a44 * b42;
    r[8] = a11 * b13 + a12 * b23 + a13 * b33 + a14 * b43;
    r[9] = a21 * b13 + a22 * b23 + a23 * b33 + a24 * b43;
    r[10] = a31 * b13 + a32 * b23 + a33 * b33 + a34 * b43;
    r[11] = a41 * b13 + a42 * b23 + a43 * b33 + a44 * b43;
    r[12] = a11 * b14 + a12 * b24 + a13 * b34 + a14 * b44;
    r[13] = a21 * b14 + a22 * b24 + a23 * b34 + a24 * b44;
    r[14] = a31 * b14 + a32 * b24 + a33 * b34 + a34 * b44;
    r[15] = a41 * b14 + a42 * b24 + a43 * b34 + a44 * b44;
}

/// Writes to `r` the matrix that scales by `x`, `y` and `z` along the three axes.
void m4x4makeScale3Local(double x, double y, double z, double* r) {
    r[0] = x;
    r[1] = 0;
    r[2] = 0;
    r[3] = 0;
    r[4] = 0;
    r[5] = y;
    r[6] = 0;
    r[7] = 0;
    r[8] = 0;
    r[9] = 0;
    r[10] = z;
    r[11] = 0;
    r[12] = 0;
    r[13] = 0;
    r[14] = 0;
    r[15] = 1;
}

/// Writes to `r` the matrix that translates by (`x`, `y`, `z`).
void m4x4makeTranslate3Local(double x, double y, double z, double* r) {
    r[0] = 1;
    r[1] = 0;
    r[2] = 0;
    r[3] = 0;
    r[4] = 0;
    r[5] = 1;
    r[6] = 0;
    r[7] = 0;
    r[8] = 0;
    r[9] = 0;
    r[10] = 1;
    r[11] = 0;
    r[12] = x;
    r[13] = y;
    r[14] = z;
    r[15] = 1;
}

/// Writes the transpose of `m` to `r`, which must not be `m`.
void m4x4transposeLocal(const double* m, double* r) {
    r[0] = m[0]; r[1] = m[4]; r[2] = m[8]; r[3] = m[12];
    r[4] = m[1]; r[5] = m[5]; r[6] = m[9]; r[7] = m[13];
    r[8] = m[2]; r[9] = m[6]; r[10] = m[10]; r[11] = m[14];
    r[12] = m[3]; r[13] = m[7]; r[14] = m[11]; r[15] = m[15];
}

/// Writes to `r` the matrix `m` with its first column multiplied by `x`, its second by `y` and its third by `z`.
///
/// MJS.js has no such function: it repeats this body in `m4x4scale3` and `m4x4scale`.
void m4x4scaleLocal(double x, double y, double z, const double* m, double* r) {
    r[0] = m[0] * x;
    r[1] = m[1] * x;
    r[2] = m[2] * x;
    r[3] = m[3] * x;
    r[4] = m[4] * y;
    r[5] = m[5] * y;
    r[6] = m[6] * y;
    r[7] = m[7] * y;
    r[8] = m[8] * z;
    r[9] = m[9] * z;
    r[10] = m[10] * z;
    r[11] = m[11] * z;
    r[12] = m[12];
    r[13] = m[13];
    r[14] = m[14];
    r[15] = m[15];
}

/// Writes to `r` the matrix `m` multiplied on the right by the translation by (`x`, `y`, `z`).
///
/// MJS.js has no such function: it repeats this body in `m4x4translate3` and `m4x4translate`.
void m4x4translateLocal(double x, double y, double z, const double* m, double* r) {
    double m11 = m[0];
    double m21 = m[1];
    double m31 = m[2];
    double m41 = m[3];
    double m12 = m[4];
    double m22 = m[5];
    double m32 = m[6];
    double m42 = m[7];
    double m13 = m[8];
    double m23 = m[9];
    double m33 = m[10];
    double m43 = m[11];

    r[0] = m11;
    r[1] = m21;
    r[2] = m31;
    r[3] = m41;
    r[4] = m12;
    r[5] = m22;
    r[6] = m32;
    r[7] = m42;
    r[8] = m13;
    r[9] = m23;
    r[10] = m33;
    r[11] = m43;
    r[12] = m11 * x + m12 * y + m13 * z + m[12];
    r[13] = m21 * x + m22 * y + m23 * z + m[13];
    r[14] = m31 * x + m32 * y + m33 * z + m[14];
    r[15] = m41 * x + m42 * y + m43 * z + m[15];
}

} // anonymous namespace

extern "C" {

// ===== Vector2

HPtr Elm_Kernel_MJS_v2(double x, double y) {
    double r[2] = {x, y};
    return make2(r);
}

double Elm_Kernel_MJS_v2getX(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 2)[0];
}

double Elm_Kernel_MJS_v2getY(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 2)[1];
}

HPtr Elm_Kernel_MJS_v2setX(double x, HPtr a) {
    double v[2];
    load(a, v, 2);
    double r[2] = {x, v[1]};
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2setY(double y, HPtr a) {
    double v[2];
    load(a, v, 2);
    double r[2] = {v[0], y};
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2toRecord(HPtr a) {
    double v[2];
    load(a, v, 2);
    return makeRecord(v, 2, kMaskVec2);
}

HPtr Elm_Kernel_MJS_v2fromRecord(HPtr rec) {
    double r[2];
    loadRecord(rec, r, 2);
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2add(HPtr pa, HPtr pb) {
    double a[2], b[2], r[2];
    load(pa, a, 2);
    load(pb, b, 2);
    r[0] = a[0] + b[0];
    r[1] = a[1] + b[1];
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2sub(HPtr pa, HPtr pb) {
    double a[2], b[2], r[2];
    load(pa, a, 2);
    load(pb, b, 2);
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2negate(HPtr pa) {
    double a[2], r[2];
    load(pa, a, 2);
    r[0] = -a[0];
    r[1] = -a[1];
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2direction(HPtr pa, HPtr pb) {
    double a[2], b[2], r[2];
    load(pa, a, 2);
    load(pb, b, 2);
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    double im = 1.0 / v2lengthLocal(r);
    r[0] = r[0] * im;
    r[1] = r[1] * im;
    return make2(r);
}

double Elm_Kernel_MJS_v2length(HPtr a) {
    return v2lengthLocal(Eco::TensorOps::f64(a.toBits(), 2));
}

double Elm_Kernel_MJS_v2lengthSquared(HPtr pa) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 2);
    return a[0] * a[0] + a[1] * a[1];
}

double Elm_Kernel_MJS_v2distance(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 2);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 2);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    return std::sqrt(dx * dx + dy * dy);
}

double Elm_Kernel_MJS_v2distanceSquared(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 2);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 2);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    return dx * dx + dy * dy;
}

HPtr Elm_Kernel_MJS_v2normalize(HPtr pa) {
    double a[2], r[2];
    load(pa, a, 2);
    double im = 1.0 / v2lengthLocal(a);
    r[0] = a[0] * im;
    r[1] = a[1] * im;
    return make2(r);
}

HPtr Elm_Kernel_MJS_v2scale(double k, HPtr pa) {
    double a[2], r[2];
    load(pa, a, 2);
    r[0] = a[0] * k;
    r[1] = a[1] * k;
    return make2(r);
}

double Elm_Kernel_MJS_v2dot(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 2);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 2);
    return a[0] * b[0] + a[1] * b[1];
}

// ===== Vector3

HPtr Elm_Kernel_MJS_v3(double x, double y, double z) {
    double r[3] = {x, y, z};
    return make3(r);
}

double Elm_Kernel_MJS_v3getX(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 3)[0];
}

double Elm_Kernel_MJS_v3getY(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 3)[1];
}

double Elm_Kernel_MJS_v3getZ(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 3)[2];
}

HPtr Elm_Kernel_MJS_v3setX(double x, HPtr a) {
    double v[3];
    load(a, v, 3);
    double r[3] = {x, v[1], v[2]};
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3setY(double y, HPtr a) {
    double v[3];
    load(a, v, 3);
    double r[3] = {v[0], y, v[2]};
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3setZ(double z, HPtr a) {
    double v[3];
    load(a, v, 3);
    double r[3] = {v[0], v[1], z};
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3toRecord(HPtr a) {
    double v[3];
    load(a, v, 3);
    return makeRecord(v, 3, kMaskVec3);
}

HPtr Elm_Kernel_MJS_v3fromRecord(HPtr rec) {
    double r[3];
    loadRecord(rec, r, 3);
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3add(HPtr pa, HPtr pb) {
    double a[3], b[3], r[3];
    load(pa, a, 3);
    load(pb, b, 3);
    r[0] = a[0] + b[0];
    r[1] = a[1] + b[1];
    r[2] = a[2] + b[2];
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3sub(HPtr pa, HPtr pb) {
    double a[3], b[3], r[3];
    load(pa, a, 3);
    load(pb, b, 3);
    v3subLocal(a, b, r);
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3negate(HPtr pa) {
    double a[3], r[3];
    load(pa, a, 3);
    r[0] = -a[0];
    r[1] = -a[1];
    r[2] = -a[2];
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3direction(HPtr pa, HPtr pb) {
    double a[3], b[3], r[3];
    load(pa, a, 3);
    load(pb, b, 3);
    v3directionLocal(a, b, r);
    return make3(r);
}

double Elm_Kernel_MJS_v3length(HPtr a) {
    return v3lengthLocal(Eco::TensorOps::f64(a.toBits(), 3));
}

double Elm_Kernel_MJS_v3lengthSquared(HPtr pa) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 3);
    return a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
}

double Elm_Kernel_MJS_v3distance(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 3);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 3);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    double dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

double Elm_Kernel_MJS_v3distanceSquared(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 3);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 3);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    double dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

HPtr Elm_Kernel_MJS_v3normalize(HPtr pa) {
    double a[3], r[3];
    load(pa, a, 3);
    v3normalizeLocal(a, r);
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3scale(double k, HPtr pa) {
    double a[3];
    load(pa, a, 3);
    double r[3] = {a[0] * k, a[1] * k, a[2] * k};
    return make3(r);
}

double Elm_Kernel_MJS_v3dot(HPtr pa, HPtr pb) {
    return v3dotLocal(Eco::TensorOps::f64(pa.toBits(), 3), Eco::TensorOps::f64(pb.toBits(), 3));
}

HPtr Elm_Kernel_MJS_v3cross(HPtr pa, HPtr pb) {
    double a[3], b[3], r[3];
    load(pa, a, 3);
    load(pb, b, 3);
    v3crossLocal(a, b, r);
    return make3(r);
}

HPtr Elm_Kernel_MJS_v3mul4x4(HPtr pm, HPtr pv) {
    double m[16], v[3], tmp[3], r[3];
    load(pm, m, 16);
    load(pv, v, 3);
    double w;

    // `tmp` holds the first three elements of a row of `m`: row 4, then rows 1, 2 and 3.
    tmp[0] = m[3];
    tmp[1] = m[7];
    tmp[2] = m[11];
    w = v3dotLocal(v, tmp) + m[15];
    tmp[0] = m[0];
    tmp[1] = m[4];
    tmp[2] = m[8];
    r[0] = (v3dotLocal(v, tmp) + m[12]) / w;
    tmp[0] = m[1];
    tmp[1] = m[5];
    tmp[2] = m[9];
    r[1] = (v3dotLocal(v, tmp) + m[13]) / w;
    tmp[0] = m[2];
    tmp[1] = m[6];
    tmp[2] = m[10];
    r[2] = (v3dotLocal(v, tmp) + m[14]) / w;
    return make3(r);
}

// ===== Vector4

HPtr Elm_Kernel_MJS_v4(double x, double y, double z, double w) {
    double r[4] = {x, y, z, w};
    return make4(r);
}

double Elm_Kernel_MJS_v4getX(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 4)[0];
}

double Elm_Kernel_MJS_v4getY(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 4)[1];
}

double Elm_Kernel_MJS_v4getZ(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 4)[2];
}

double Elm_Kernel_MJS_v4getW(HPtr a) {
    return Eco::TensorOps::f64(a.toBits(), 4)[3];
}

HPtr Elm_Kernel_MJS_v4setX(double x, HPtr a) {
    double v[4];
    load(a, v, 4);
    double r[4] = {x, v[1], v[2], v[3]};
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4setY(double y, HPtr a) {
    double v[4];
    load(a, v, 4);
    double r[4] = {v[0], y, v[2], v[3]};
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4setZ(double z, HPtr a) {
    double v[4];
    load(a, v, 4);
    double r[4] = {v[0], v[1], z, v[3]};
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4setW(double w, HPtr a) {
    double v[4];
    load(a, v, 4);
    double r[4] = {v[0], v[1], v[2], w};
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4toRecord(HPtr a) {
    double v[4];
    load(a, v, 4);
    double slots[4] = {v[3], v[0], v[1], v[2]};   // The slots are w, x, y, z.
    return makeRecord(slots, 4, kMaskVec4);
}

HPtr Elm_Kernel_MJS_v4fromRecord(HPtr rec) {
    double slots[4];
    loadRecord(rec, slots, 4);   // The slots are w, x, y, z.
    double r[4] = {slots[1], slots[2], slots[3], slots[0]};
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4add(HPtr pa, HPtr pb) {
    double a[4], b[4], r[4];
    load(pa, a, 4);
    load(pb, b, 4);
    r[0] = a[0] + b[0];
    r[1] = a[1] + b[1];
    r[2] = a[2] + b[2];
    r[3] = a[3] + b[3];
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4sub(HPtr pa, HPtr pb) {
    double a[4], b[4], r[4];
    load(pa, a, 4);
    load(pb, b, 4);
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    r[2] = a[2] - b[2];
    r[3] = a[3] - b[3];
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4negate(HPtr pa) {
    double a[4], r[4];
    load(pa, a, 4);
    r[0] = -a[0];
    r[1] = -a[1];
    r[2] = -a[2];
    r[3] = -a[3];
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4direction(HPtr pa, HPtr pb) {
    double a[4], b[4], r[4];
    load(pa, a, 4);
    load(pb, b, 4);
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    r[2] = a[2] - b[2];
    r[3] = a[3] - b[3];
    double im = 1.0 / v4lengthLocal(r);
    r[0] = r[0] * im;
    r[1] = r[1] * im;
    r[2] = r[2] * im;
    r[3] = r[3] * im;
    return make4(r);
}

double Elm_Kernel_MJS_v4length(HPtr a) {
    return v4lengthLocal(Eco::TensorOps::f64(a.toBits(), 4));
}

double Elm_Kernel_MJS_v4lengthSquared(HPtr pa) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 4);
    return a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3];
}

double Elm_Kernel_MJS_v4distance(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 4);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 4);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    double dz = a[2] - b[2];
    double dw = a[3] - b[3];
    return std::sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
}

double Elm_Kernel_MJS_v4distanceSquared(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 4);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 4);
    double dx = a[0] - b[0];
    double dy = a[1] - b[1];
    double dz = a[2] - b[2];
    double dw = a[3] - b[3];
    return dx * dx + dy * dy + dz * dz + dw * dw;
}

HPtr Elm_Kernel_MJS_v4normalize(HPtr pa) {
    double a[4], r[4];
    load(pa, a, 4);
    double im = 1.0 / v4lengthLocal(a);
    r[0] = a[0] * im;
    r[1] = a[1] * im;
    r[2] = a[2] * im;
    r[3] = a[3] * im;
    return make4(r);
}

HPtr Elm_Kernel_MJS_v4scale(double k, HPtr pa) {
    double a[4], r[4];
    load(pa, a, 4);
    r[0] = a[0] * k;
    r[1] = a[1] * k;
    r[2] = a[2] * k;
    r[3] = a[3] * k;
    return make4(r);
}

double Elm_Kernel_MJS_v4dot(HPtr pa, HPtr pb) {
    const double* a = Eco::TensorOps::f64(pa.toBits(), 4);
    const double* b = Eco::TensorOps::f64(pb.toBits(), 4);
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

// ===== Matrix4

HPtr Elm_Kernel_MJS_m4x4identity() {
    static const double kIdentity[16] = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0};
    return make16(kIdentity);
}

HPtr Elm_Kernel_MJS_m4x4fromRecord(HPtr rec) {
    double s[16];
    loadRecord(rec, s, 16);
    double m[16];
    m4x4transposeLocal(s, m);   // The slots hold the matrix row by row, and a Mat4 holds it column by column.
    return make16(m);
}

HPtr Elm_Kernel_MJS_m4x4toRecord(HPtr pm) {
    double m[16];
    load(pm, m, 16);
    double s[16];
    m4x4transposeLocal(m, s);   // From column by column to the row by row order of the slots.
    return makeRecord(s, 16, kMaskMat4);
}

HPtr Elm_Kernel_MJS_m4x4inverse(HPtr pm) {
    double m[16], r[16];
    load(pm, m, 16);

    r[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] +
        m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    r[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] -
        m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    r[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] +
        m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    r[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] -
        m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    r[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] -
        m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    r[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] +
        m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    r[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] -
        m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    r[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] +
        m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    r[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] +
        m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    r[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] -
        m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    r[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] +
        m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    r[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] -
        m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    r[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
        m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    r[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
        m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    r[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
        m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    r[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
        m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];

    double det = m[0] * r[0] + m[1] * r[4] + m[2] * r[8] + m[3] * r[12];

    // True for -0 too, and false for NaN, as `det === 0` is in MJS.js.
    if (det == 0) {
        return HPtr::fromHPointer(alloc::nothing());  // ordinary Maybe: Maybe Mat4, a kernel-owned payload
    }

    det = 1.0 / det;

    for (int i = 0; i < 16; i = i + 1) {
        r[i] = r[i] * det;
    }

    // `make16` returns a complete tensor, and `just` roots it across the allocation of the `Just`.
    HPtr t = make16(r);
    // ordinary Maybe: Maybe Mat4, a kernel-owned payload
    return HPtr::fromHPointer(alloc::just(alloc::boxed(t.toHPointer()), true));
}

HPtr Elm_Kernel_MJS_m4x4inverseOrthonormal(HPtr pm) {
    double m[16], r[16];
    load(pm, m, 16);
    m4x4transposeLocal(m, r);
    double t[3] = {m[12], m[13], m[14]};
    r[3] = r[7] = r[11] = 0;
    // `c0`, `c1` and `c2` are the first three columns of `m`, without their last elements.
    double c0[3] = {r[0], r[4], r[8]};
    r[12] = -v3dotLocal(c0, t);
    double c1[3] = {r[1], r[5], r[9]};
    r[13] = -v3dotLocal(c1, t);
    double c2[3] = {r[2], r[6], r[10]};
    r[14] = -v3dotLocal(c2, t);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeFrustum(double left, double right, double bottom, double top, double znear,
                                    double zfar) {
    double r[16];
    m4x4makeFrustumLocal(left, right, bottom, top, znear, zfar, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makePerspective(double fovy, double aspect, double znear, double zfar) {
    double ymax = znear * std::tan(fovy * kPi / 360.0);
    double ymin = -ymax;
    double xmin = ymin * aspect;
    double xmax = ymax * aspect;

    double r[16];
    m4x4makeFrustumLocal(xmin, xmax, ymin, ymax, znear, zfar, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeOrtho(double left, double right, double bottom, double top, double znear,
                                  double zfar) {
    double r[16];
    m4x4makeOrthoLocal(left, right, bottom, top, znear, zfar, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeOrtho2D(double left, double right, double bottom, double top) {
    double r[16];
    m4x4makeOrthoLocal(left, right, bottom, top, -1, 1, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4mul(HPtr pa, HPtr pb) {
    double a[16], b[16], r[16];
    load(pa, a, 16);
    load(pb, b, 16);
    m4x4mulLocal(a, b, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4mulAffine(HPtr pa, HPtr pb) {
    double a[16], b[16], r[16];
    load(pa, a, 16);
    load(pb, b, 16);
    double a11 = a[0];
    double a21 = a[1];
    double a31 = a[2];
    double a12 = a[4];
    double a22 = a[5];
    double a32 = a[6];
    double a13 = a[8];
    double a23 = a[9];
    double a33 = a[10];
    double a14 = a[12];
    double a24 = a[13];
    double a34 = a[14];

    double b11 = b[0];
    double b21 = b[1];
    double b31 = b[2];
    double b12 = b[4];
    double b22 = b[5];
    double b32 = b[6];
    double b13 = b[8];
    double b23 = b[9];
    double b33 = b[10];
    double b14 = b[12];
    double b24 = b[13];
    double b34 = b[14];

    r[0] = a11 * b11 + a12 * b21 + a13 * b31;
    r[1] = a21 * b11 + a22 * b21 + a23 * b31;
    r[2] = a31 * b11 + a32 * b21 + a33 * b31;
    r[3] = 0;
    r[4] = a11 * b12 + a12 * b22 + a13 * b32;
    r[5] = a21 * b12 + a22 * b22 + a23 * b32;
    r[6] = a31 * b12 + a32 * b22 + a33 * b32;
    r[7] = 0;
    r[8] = a11 * b13 + a12 * b23 + a13 * b33;
    r[9] = a21 * b13 + a22 * b23 + a23 * b33;
    r[10] = a31 * b13 + a32 * b23 + a33 * b33;
    r[11] = 0;
    r[12] = a11 * b14 + a12 * b24 + a13 * b34 + a14;
    r[13] = a21 * b14 + a22 * b24 + a23 * b34 + a24;
    r[14] = a31 * b14 + a32 * b24 + a33 * b34 + a34;
    r[15] = 1;

    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeRotate(double angle, HPtr paxis) {
    double raw[3], axis[3], r[16];
    load(paxis, raw, 3);
    v3normalizeLocal(raw, axis);
    double x = axis[0];
    double y = axis[1];
    double z = axis[2];
    double c = std::cos(angle);
    double c1 = 1 - c;
    double s = std::sin(angle);

    r[0] = x * x * c1 + c;
    r[1] = y * x * c1 + z * s;
    r[2] = z * x * c1 - y * s;
    r[3] = 0;
    r[4] = x * y * c1 - z * s;
    r[5] = y * y * c1 + c;
    r[6] = y * z * c1 + x * s;
    r[7] = 0;
    r[8] = x * z * c1 + y * s;
    r[9] = y * z * c1 - x * s;
    r[10] = z * z * c1 + c;
    r[11] = 0;
    r[12] = 0;
    r[13] = 0;
    r[14] = 0;
    r[15] = 1;

    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4rotate(double angle, HPtr paxis, HPtr pm) {
    double axis[3], m[16], r[16];
    load(paxis, axis, 3);
    load(pm, m, 16);
    double im = 1.0 / v3lengthLocal(axis);
    double x = axis[0] * im;
    double y = axis[1] * im;
    double z = axis[2] * im;
    double c = std::cos(angle);
    double c1 = 1 - c;
    double s = std::sin(angle);
    double xs = x * s;
    double ys = y * s;
    double zs = z * s;
    double xyc1 = x * y * c1;
    double xzc1 = x * z * c1;
    double yzc1 = y * z * c1;
    double t11 = x * x * c1 + c;
    double t21 = xyc1 + zs;
    double t31 = xzc1 - ys;
    double t12 = xyc1 - zs;
    double t22 = y * y * c1 + c;
    double t32 = yzc1 + xs;
    double t13 = xzc1 + ys;
    double t23 = yzc1 - xs;
    double t33 = z * z * c1 + c;
    double m11 = m[0], m21 = m[1], m31 = m[2], m41 = m[3];
    double m12 = m[4], m22 = m[5], m32 = m[6], m42 = m[7];
    double m13 = m[8], m23 = m[9], m33 = m[10], m43 = m[11];
    double m14 = m[12], m24 = m[13], m34 = m[14], m44 = m[15];

    r[0] = m11 * t11 + m12 * t21 + m13 * t31;
    r[1] = m21 * t11 + m22 * t21 + m23 * t31;
    r[2] = m31 * t11 + m32 * t21 + m33 * t31;
    r[3] = m41 * t11 + m42 * t21 + m43 * t31;
    r[4] = m11 * t12 + m12 * t22 + m13 * t32;
    r[5] = m21 * t12 + m22 * t22 + m23 * t32;
    r[6] = m31 * t12 + m32 * t22 + m33 * t32;
    r[7] = m41 * t12 + m42 * t22 + m43 * t32;
    r[8] = m11 * t13 + m12 * t23 + m13 * t33;
    r[9] = m21 * t13 + m22 * t23 + m23 * t33;
    r[10] = m31 * t13 + m32 * t23 + m33 * t33;
    r[11] = m41 * t13 + m42 * t23 + m43 * t33;
    r[12] = m14;
    r[13] = m24;
    r[14] = m34;
    r[15] = m44;

    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeScale3(double x, double y, double z) {
    double r[16];
    m4x4makeScale3Local(x, y, z, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeScale(HPtr pv) {
    double v[3], r[16];
    load(pv, v, 3);
    m4x4makeScale3Local(v[0], v[1], v[2], r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4scale3(double x, double y, double z, HPtr pm) {
    double m[16], r[16];
    load(pm, m, 16);
    m4x4scaleLocal(x, y, z, m, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4scale(HPtr pv, HPtr pm) {
    double v[3], m[16], r[16];
    load(pv, v, 3);
    load(pm, m, 16);
    double x = v[0];
    double y = v[1];
    double z = v[2];
    m4x4scaleLocal(x, y, z, m, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeTranslate3(double x, double y, double z) {
    double r[16];
    m4x4makeTranslate3Local(x, y, z, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeTranslate(HPtr pv) {
    double v[3], r[16];
    load(pv, v, 3);
    m4x4makeTranslate3Local(v[0], v[1], v[2], r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4translate3(double x, double y, double z, HPtr pm) {
    double m[16], r[16];
    load(pm, m, 16);
    m4x4translateLocal(x, y, z, m, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4translate(HPtr pv, HPtr pm) {
    double v[3], m[16], r[16];
    load(pv, v, 3);
    load(pm, m, 16);
    double x = v[0];
    double y = v[1];
    double z = v[2];
    m4x4translateLocal(x, y, z, m, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeLookAt(HPtr peye, HPtr pcenter, HPtr pup) {
    double eye[3], center[3], up[3];
    load(peye, eye, 3);
    load(pcenter, center, 3);
    load(pup, up, 3);
    // `x`, `y` and `z` are the axes of the camera. `tm1` has them as its rows, and `tm2` translates by `-eye`.
    double z[3], x[3], y[3], tm1[16], tm2[16], r[16];
    v3directionLocal(eye, center, z);
    v3crossLocal(up, z, x);
    v3normalizeLocal(x, x);
    v3crossLocal(z, x, y);
    v3normalizeLocal(y, y);

    tm1[0] = x[0];
    tm1[1] = y[0];
    tm1[2] = z[0];
    tm1[3] = 0;
    tm1[4] = x[1];
    tm1[5] = y[1];
    tm1[6] = z[1];
    tm1[7] = 0;
    tm1[8] = x[2];
    tm1[9] = y[2];
    tm1[10] = z[2];
    tm1[11] = 0;
    tm1[12] = 0;
    tm1[13] = 0;
    tm1[14] = 0;
    tm1[15] = 1;

    tm2[0] = 1; tm2[1] = 0; tm2[2] = 0; tm2[3] = 0;
    tm2[4] = 0; tm2[5] = 1; tm2[6] = 0; tm2[7] = 0;
    tm2[8] = 0; tm2[9] = 0; tm2[10] = 1; tm2[11] = 0;
    tm2[12] = -eye[0]; tm2[13] = -eye[1]; tm2[14] = -eye[2]; tm2[15] = 1;

    m4x4mulLocal(tm1, tm2, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4transpose(HPtr pm) {
    double m[16], r[16];
    load(pm, m, 16);
    m4x4transposeLocal(m, r);
    return make16(r);
}

HPtr Elm_Kernel_MJS_m4x4makeBasis(HPtr pvx, HPtr pvy, HPtr pvz) {
    double vx[3], vy[3], vz[3], r[16];
    load(pvx, vx, 3);
    load(pvy, vy, 3);
    load(pvz, vz, 3);

    r[0] = vx[0];
    r[1] = vx[1];
    r[2] = vx[2];
    r[3] = 0;
    r[4] = vy[0];
    r[5] = vy[1];
    r[6] = vy[2];
    r[7] = 0;
    r[8] = vz[0];
    r[9] = vz[1];
    r[10] = vz[2];
    r[11] = 0;
    r[12] = 0;
    r[13] = 0;
    r[14] = 0;
    r[15] = 1;

    return make16(r);
}

} // extern "C"
