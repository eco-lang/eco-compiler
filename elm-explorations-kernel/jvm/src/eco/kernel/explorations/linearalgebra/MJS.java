package eco.kernel.explorations.linearalgebra;

import eco.runtime.ElmTensor;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;

/**
 * The elm-explorations/linear-algebra kernel ({@code Elm_Kernel_MJS_*}): the 86 functions behind
 * {@code Math.Vector2}, {@code Math.Vector3}, {@code Math.Vector4} and {@code Math.Matrix4}. It ports the
 * native kernel, elm-explorations-kernel/src/linear-algebra/MJSExports.cpp, which ports the package's
 * src/Elm/Kernel/MJS.js line by line (plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md).
 *
 * <p>A {@code Vec2}, {@code Vec3} or {@code Vec4} is an {@link ElmTensor} of dtype F64 and dims [2], [3] or
 * [4], a {@code Mat4} one of dims [4,4] holding MJS's 16 numbers in its column-major order (element
 * {@code 4*(c-1) + (r-1)} is m_rc). Records are laid out by field name, so a Vec4 record's slots are w, x,
 * y, z and a Mat4 record's slot {@code 4*(r-1) + (c-1)} is m_rc. Java's double arithmetic is IEEE without
 * contraction, so every result equals MJS.js's and the native kernel's bit for bit, except that
 * {@code m4x4makePerspective}, {@code m4x4makeRotate} and {@code m4x4rotate} call {@link Math#tan},
 * {@link Math#sin} and {@link Math#cos}, as {@code Basics} does, and can differ in the last bit.
 *
 * <p>The formulas are MJS.js's: Copyright (c) 2010 Mozilla Corporation, (c) 2010 Vladimir Vukicevic,
 * (c) 2013 John Mayer, (c) 2018 Andrey Kuzmin, under the MIT license whose text MJSExports.cpp carries.
 */
public final class MJS {
    private MJS() {}

    // The shapes. ElmTensor takes ownership of its dims array and never writes it, so every tensor of a
    // shape shares one.
    private static final long[] DIMS2 = {2};
    private static final long[] DIMS3 = {3};
    private static final long[] DIMS4 = {4};
    private static final long[] DIMS16 = {4, 4};

    // ---- Reading and building values

    /** The elements of the F64 tensor {@code v} of {@code n} elements (checked). */
    private static double[] d(Object v, int n) {
        ElmTensor t = (ElmTensor) v;
        if (t.dtype != ElmTensor.F64 || t.f64().length != n) {
            throw new IllegalStateException("MJS: not an F64 tensor of " + n + " elements");
        }
        return t.f64();
    }

    private static Object make2(double[] r) {
        return ElmTensor.ofF64(DIMS2, r);
    }

    private static Object make3(double[] r) {
        return ElmTensor.ofF64(DIMS3, r);
    }

    private static Object make4(double[] r) {
        return ElmTensor.ofF64(DIMS4, r);
    }

    private static Object make16(double[] r) {
        return ElmTensor.ofF64(DIMS16, r);
    }

    /** The {@code n} Float fields of the record {@code rec}, in slot order. */
    private static double[] loadRecord(Object rec, int n) {
        Record r = (Record) rec;
        if (r.arity() != n) {
            throw new IllegalStateException("MJS: record of " + r.arity() + " fields, expected " + n);
        }
        double[] out = new double[n];
        for (int i = 0; i < n; i++) {
            out[i] = r.getDouble(i);
        }
        return out;
    }

    /** A record of the unboxed Floats {@code xs}, in slot order. */
    private static Object makeRecord(double[] xs) {
        SlotRow row = new SlotRow(xs.length);
        for (int i = 0; i < xs.length; i++) {
            row.setD(i, xs[i]);
        }
        return Shapes.record(row);
    }

    // ---- The MJS.js "Local" helpers

    private static double v2lengthLocal(double[] a) {
        return Math.sqrt(a[0] * a[0] + a[1] * a[1]);
    }

    private static void v3subLocal(double[] a, double[] b, double[] r) {
        r[0] = a[0] - b[0];
        r[1] = a[1] - b[1];
        r[2] = a[2] - b[2];
    }

    private static double v3lengthLocal(double[] a) {
        return Math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    }

    /** {@code a} and {@code r} may be the same array. */
    private static void v3normalizeLocal(double[] a, double[] r) {
        double im = 1.0 / v3lengthLocal(a);
        r[0] = a[0] * im;
        r[1] = a[1] * im;
        r[2] = a[2] * im;
    }

    private static void v3directionLocal(double[] a, double[] b, double[] r) {
        v3subLocal(a, b, r);
        v3normalizeLocal(r, r);
    }

    private static double v3dotLocal(double[] a, double[] b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }

    private static void v3crossLocal(double[] a, double[] b, double[] r) {
        r[0] = a[1] * b[2] - a[2] * b[1];
        r[1] = a[2] * b[0] - a[0] * b[2];
        r[2] = a[0] * b[1] - a[1] * b[0];
    }

    private static double v4lengthLocal(double[] a) {
        return Math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
    }

    private static double[] m4x4makeFrustumLocal(double left, double right, double bottom, double top,
            double znear, double zfar) {
        double[] r = new double[16];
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
        return r;
    }

    private static double[] m4x4makeOrthoLocal(double left, double right, double bottom, double top,
            double znear, double zfar) {
        double[] r = new double[16];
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
        return r;
    }

    private static double[] m4x4mulLocal(double[] a, double[] b) {
        double[] r = new double[16];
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
        return r;
    }

    private static double[] m4x4makeScale3Local(double x, double y, double z) {
        double[] r = new double[16];
        r[0] = x;
        r[5] = y;
        r[10] = z;
        r[15] = 1;
        return r;   // the other elements are +0, as MJS.js writes them
    }

    private static double[] m4x4makeTranslate3Local(double x, double y, double z) {
        double[] r = new double[16];
        r[0] = 1;
        r[5] = 1;
        r[10] = 1;
        r[12] = x;
        r[13] = y;
        r[14] = z;
        r[15] = 1;
        return r;   // the other elements are +0, as MJS.js writes them
    }

    private static double[] m4x4transposeLocal(double[] m) {
        double[] r = new double[16];
        r[0] = m[0]; r[1] = m[4]; r[2] = m[8]; r[3] = m[12];
        r[4] = m[1]; r[5] = m[5]; r[6] = m[9]; r[7] = m[13];
        r[8] = m[2]; r[9] = m[6]; r[10] = m[10]; r[11] = m[14];
        r[12] = m[3]; r[13] = m[7]; r[14] = m[11]; r[15] = m[15];
        return r;
    }

    /** m4x4scale3 and m4x4scale. */
    private static double[] m4x4scaleLocal(double x, double y, double z, double[] m) {
        double[] r = new double[16];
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
        return r;
    }

    /** m4x4translate3 and m4x4translate. */
    private static double[] m4x4translateLocal(double x, double y, double z, double[] m) {
        double[] r = new double[16];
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
        return r;
    }

    // ===== Vector2

    public static Object v2(double x, double y) {
        return make2(new double[] {x, y});
    }

    public static double v2getX(Object a) {
        return d(a, 2)[0];
    }

    public static double v2getY(Object a) {
        return d(a, 2)[1];
    }

    public static Object v2setX(double x, Object pa) {
        double[] a = d(pa, 2);
        return make2(new double[] {x, a[1]});
    }

    public static Object v2setY(double y, Object pa) {
        double[] a = d(pa, 2);
        return make2(new double[] {a[0], y});
    }

    public static Object v2toRecord(Object pa) {
        double[] a = d(pa, 2);
        return makeRecord(new double[] {a[0], a[1]});   // slots x, y
    }

    public static Object v2fromRecord(Object rec) {
        return make2(loadRecord(rec, 2));   // slots x, y
    }

    public static Object v2add(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2), r = new double[2];
        r[0] = a[0] + b[0];
        r[1] = a[1] + b[1];
        return make2(r);
    }

    public static Object v2sub(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2), r = new double[2];
        r[0] = a[0] - b[0];
        r[1] = a[1] - b[1];
        return make2(r);
    }

    public static Object v2negate(Object pa) {
        double[] a = d(pa, 2), r = new double[2];
        r[0] = -a[0];
        r[1] = -a[1];
        return make2(r);
    }

    public static Object v2direction(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2), r = new double[2];
        r[0] = a[0] - b[0];
        r[1] = a[1] - b[1];
        double im = 1.0 / v2lengthLocal(r);
        r[0] = r[0] * im;
        r[1] = r[1] * im;
        return make2(r);
    }

    public static double v2length(Object a) {
        return v2lengthLocal(d(a, 2));
    }

    public static double v2lengthSquared(Object pa) {
        double[] a = d(pa, 2);
        return a[0] * a[0] + a[1] * a[1];
    }

    public static double v2distance(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        return Math.sqrt(dx * dx + dy * dy);
    }

    public static double v2distanceSquared(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        return dx * dx + dy * dy;
    }

    public static Object v2normalize(Object pa) {
        double[] a = d(pa, 2), r = new double[2];
        double im = 1.0 / v2lengthLocal(a);
        r[0] = a[0] * im;
        r[1] = a[1] * im;
        return make2(r);
    }

    public static Object v2scale(double k, Object pa) {
        double[] a = d(pa, 2), r = new double[2];
        r[0] = a[0] * k;
        r[1] = a[1] * k;
        return make2(r);
    }

    public static double v2dot(Object pa, Object pb) {
        double[] a = d(pa, 2), b = d(pb, 2);
        return a[0] * b[0] + a[1] * b[1];
    }

    // ===== Vector3

    public static Object v3(double x, double y, double z) {
        return make3(new double[] {x, y, z});
    }

    public static double v3getX(Object a) {
        return d(a, 3)[0];
    }

    public static double v3getY(Object a) {
        return d(a, 3)[1];
    }

    public static double v3getZ(Object a) {
        return d(a, 3)[2];
    }

    public static Object v3setX(double x, Object pa) {
        double[] a = d(pa, 3);
        return make3(new double[] {x, a[1], a[2]});
    }

    public static Object v3setY(double y, Object pa) {
        double[] a = d(pa, 3);
        return make3(new double[] {a[0], y, a[2]});
    }

    public static Object v3setZ(double z, Object pa) {
        double[] a = d(pa, 3);
        return make3(new double[] {a[0], a[1], z});
    }

    public static Object v3toRecord(Object pa) {
        double[] a = d(pa, 3);
        return makeRecord(new double[] {a[0], a[1], a[2]});   // slots x, y, z
    }

    public static Object v3fromRecord(Object rec) {
        return make3(loadRecord(rec, 3));   // slots x, y, z
    }

    public static Object v3add(Object pa, Object pb) {
        double[] a = d(pa, 3), b = d(pb, 3), r = new double[3];
        r[0] = a[0] + b[0];
        r[1] = a[1] + b[1];
        r[2] = a[2] + b[2];
        return make3(r);
    }

    public static Object v3sub(Object pa, Object pb) {
        double[] r = new double[3];
        v3subLocal(d(pa, 3), d(pb, 3), r);
        return make3(r);
    }

    public static Object v3negate(Object pa) {
        double[] a = d(pa, 3), r = new double[3];
        r[0] = -a[0];
        r[1] = -a[1];
        r[2] = -a[2];
        return make3(r);
    }

    public static Object v3direction(Object pa, Object pb) {
        double[] r = new double[3];
        v3directionLocal(d(pa, 3), d(pb, 3), r);
        return make3(r);
    }

    public static double v3length(Object a) {
        return v3lengthLocal(d(a, 3));
    }

    public static double v3lengthSquared(Object pa) {
        double[] a = d(pa, 3);
        return a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
    }

    public static double v3distance(Object pa, Object pb) {
        double[] a = d(pa, 3), b = d(pb, 3);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        double dz = a[2] - b[2];
        return Math.sqrt(dx * dx + dy * dy + dz * dz);
    }

    public static double v3distanceSquared(Object pa, Object pb) {
        double[] a = d(pa, 3), b = d(pb, 3);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        double dz = a[2] - b[2];
        return dx * dx + dy * dy + dz * dz;
    }

    public static Object v3normalize(Object pa) {
        double[] r = new double[3];
        v3normalizeLocal(d(pa, 3), r);
        return make3(r);
    }

    public static Object v3scale(double k, Object pa) {
        double[] a = d(pa, 3);
        return make3(new double[] {a[0] * k, a[1] * k, a[2] * k});
    }

    public static double v3dot(Object pa, Object pb) {
        return v3dotLocal(d(pa, 3), d(pb, 3));
    }

    public static Object v3cross(Object pa, Object pb) {
        double[] r = new double[3];
        v3crossLocal(d(pa, 3), d(pb, 3), r);
        return make3(r);
    }

    public static Object v3mul4x4(Object pm, Object pv) {
        double[] m = d(pm, 16), v = d(pv, 3), tmp = new double[3], r = new double[3];
        double w;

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

    public static Object v4(double x, double y, double z, double w) {
        return make4(new double[] {x, y, z, w});
    }

    public static double v4getX(Object a) {
        return d(a, 4)[0];
    }

    public static double v4getY(Object a) {
        return d(a, 4)[1];
    }

    public static double v4getZ(Object a) {
        return d(a, 4)[2];
    }

    public static double v4getW(Object a) {
        return d(a, 4)[3];
    }

    public static Object v4setX(double x, Object pa) {
        double[] a = d(pa, 4);
        return make4(new double[] {x, a[1], a[2], a[3]});
    }

    public static Object v4setY(double y, Object pa) {
        double[] a = d(pa, 4);
        return make4(new double[] {a[0], y, a[2], a[3]});
    }

    public static Object v4setZ(double z, Object pa) {
        double[] a = d(pa, 4);
        return make4(new double[] {a[0], a[1], z, a[3]});
    }

    public static Object v4setW(double w, Object pa) {
        double[] a = d(pa, 4);
        return make4(new double[] {a[0], a[1], a[2], w});
    }

    public static Object v4toRecord(Object pa) {
        double[] a = d(pa, 4);
        return makeRecord(new double[] {a[3], a[0], a[1], a[2]});   // slots w, x, y, z
    }

    public static Object v4fromRecord(Object rec) {
        double[] s = loadRecord(rec, 4);   // slots w, x, y, z
        return make4(new double[] {s[1], s[2], s[3], s[0]});
    }

    public static Object v4add(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4), r = new double[4];
        r[0] = a[0] + b[0];
        r[1] = a[1] + b[1];
        r[2] = a[2] + b[2];
        r[3] = a[3] + b[3];
        return make4(r);
    }

    public static Object v4sub(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4), r = new double[4];
        r[0] = a[0] - b[0];
        r[1] = a[1] - b[1];
        r[2] = a[2] - b[2];
        r[3] = a[3] - b[3];
        return make4(r);
    }

    public static Object v4negate(Object pa) {
        double[] a = d(pa, 4), r = new double[4];
        r[0] = -a[0];
        r[1] = -a[1];
        r[2] = -a[2];
        r[3] = -a[3];
        return make4(r);
    }

    public static Object v4direction(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4), r = new double[4];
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

    public static double v4length(Object a) {
        return v4lengthLocal(d(a, 4));
    }

    public static double v4lengthSquared(Object pa) {
        double[] a = d(pa, 4);
        return a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3];
    }

    public static double v4distance(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        double dz = a[2] - b[2];
        double dw = a[3] - b[3];
        return Math.sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
    }

    public static double v4distanceSquared(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4);
        double dx = a[0] - b[0];
        double dy = a[1] - b[1];
        double dz = a[2] - b[2];
        double dw = a[3] - b[3];
        return dx * dx + dy * dy + dz * dz + dw * dw;
    }

    public static Object v4normalize(Object pa) {
        double[] a = d(pa, 4), r = new double[4];
        double im = 1.0 / v4lengthLocal(a);
        r[0] = a[0] * im;
        r[1] = a[1] * im;
        r[2] = a[2] * im;
        r[3] = a[3] * im;
        return make4(r);
    }

    public static Object v4scale(double k, Object pa) {
        double[] a = d(pa, 4), r = new double[4];
        r[0] = a[0] * k;
        r[1] = a[1] * k;
        r[2] = a[2] * k;
        r[3] = a[3] * k;
        return make4(r);
    }

    public static double v4dot(Object pa, Object pb) {
        double[] a = d(pa, 4), b = d(pb, 4);
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    }

    // ===== Matrix4

    /** A new identity matrix each call, as natively. */
    public static Object m4x4identity() {
        return make16(new double[] {
            1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0});
    }

    public static Object m4x4fromRecord(Object rec) {
        // Slot 4*(r-1) + (c-1) holds m_rc; element 4*(c-1) + (r-1) is m_rc.
        return make16(m4x4transposeLocal(loadRecord(rec, 16)));
    }

    public static Object m4x4toRecord(Object pm) {
        return makeRecord(m4x4transposeLocal(d(pm, 16)));
    }

    public static Object m4x4inverse(Object pm) {
        double[] m = d(pm, 16), r = new double[16];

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

        // `det === 0`: true for -0 too; a NaN det gives Just of NaNs.
        if (det == 0) {
            return Empty.INSTANCE;
        }

        det = 1.0 / det;

        for (int i = 0; i < 16; i = i + 1) {
            r[i] = r[i] * det;
        }

        return Shapes.customO(0, make16(r));
    }

    public static Object m4x4inverseOrthonormal(Object pm) {
        double[] m = d(pm, 16);
        double[] r = m4x4transposeLocal(m);
        double[] t = {m[12], m[13], m[14]};
        r[3] = r[7] = r[11] = 0;
        r[12] = -v3dotLocal(new double[] {r[0], r[4], r[8]}, t);
        r[13] = -v3dotLocal(new double[] {r[1], r[5], r[9]}, t);
        r[14] = -v3dotLocal(new double[] {r[2], r[6], r[10]}, t);
        return make16(r);
    }

    public static Object m4x4makeFrustum(double left, double right, double bottom, double top, double znear,
            double zfar) {
        return make16(m4x4makeFrustumLocal(left, right, bottom, top, znear, zfar));
    }

    public static Object m4x4makePerspective(double fovy, double aspect, double znear, double zfar) {
        double ymax = znear * Math.tan(fovy * Math.PI / 360.0);
        double ymin = -ymax;
        double xmin = ymin * aspect;
        double xmax = ymax * aspect;

        return make16(m4x4makeFrustumLocal(xmin, xmax, ymin, ymax, znear, zfar));
    }

    public static Object m4x4makeOrtho(double left, double right, double bottom, double top, double znear,
            double zfar) {
        return make16(m4x4makeOrthoLocal(left, right, bottom, top, znear, zfar));
    }

    public static Object m4x4makeOrtho2D(double left, double right, double bottom, double top) {
        return make16(m4x4makeOrthoLocal(left, right, bottom, top, -1, 1));
    }

    public static Object m4x4mul(Object pa, Object pb) {
        return make16(m4x4mulLocal(d(pa, 16), d(pb, 16)));
    }

    public static Object m4x4mulAffine(Object pa, Object pb) {
        double[] a = d(pa, 16), b = d(pb, 16), r = new double[16];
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

    public static Object m4x4makeRotate(double angle, Object paxis) {
        double[] axis = new double[3], r = new double[16];
        v3normalizeLocal(d(paxis, 3), axis);
        double x = axis[0];
        double y = axis[1];
        double z = axis[2];
        double c = Math.cos(angle);
        double c1 = 1 - c;
        double s = Math.sin(angle);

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

    public static Object m4x4rotate(double angle, Object paxis, Object pm) {
        double[] axis = d(paxis, 3), m = d(pm, 16), r = new double[16];
        double im = 1.0 / v3lengthLocal(axis);
        double x = axis[0] * im;
        double y = axis[1] * im;
        double z = axis[2] * im;
        double c = Math.cos(angle);
        double c1 = 1 - c;
        double s = Math.sin(angle);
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

    public static Object m4x4makeScale3(double x, double y, double z) {
        return make16(m4x4makeScale3Local(x, y, z));
    }

    public static Object m4x4makeScale(Object pv) {
        double[] v = d(pv, 3);
        return make16(m4x4makeScale3Local(v[0], v[1], v[2]));
    }

    public static Object m4x4scale3(double x, double y, double z, Object pm) {
        return make16(m4x4scaleLocal(x, y, z, d(pm, 16)));
    }

    public static Object m4x4scale(Object pv, Object pm) {
        double[] v = d(pv, 3);
        return make16(m4x4scaleLocal(v[0], v[1], v[2], d(pm, 16)));
    }

    public static Object m4x4makeTranslate3(double x, double y, double z) {
        return make16(m4x4makeTranslate3Local(x, y, z));
    }

    public static Object m4x4makeTranslate(Object pv) {
        double[] v = d(pv, 3);
        return make16(m4x4makeTranslate3Local(v[0], v[1], v[2]));
    }

    public static Object m4x4translate3(double x, double y, double z, Object pm) {
        return make16(m4x4translateLocal(x, y, z, d(pm, 16)));
    }

    public static Object m4x4translate(Object pv, Object pm) {
        double[] v = d(pv, 3);
        return make16(m4x4translateLocal(v[0], v[1], v[2], d(pm, 16)));
    }

    public static Object m4x4makeLookAt(Object peye, Object pcenter, Object pup) {
        double[] eye = d(peye, 3), center = d(pcenter, 3), up = d(pup, 3);
        double[] z = new double[3], x = new double[3], y = new double[3];
        v3directionLocal(eye, center, z);
        v3crossLocal(up, z, x);
        v3normalizeLocal(x, x);
        v3crossLocal(z, x, y);
        v3normalizeLocal(y, y);
        double[] tm1 = new double[16], tm2 = new double[16];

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

        return make16(m4x4mulLocal(tm1, tm2));
    }

    public static Object m4x4transpose(Object pm) {
        return make16(m4x4transposeLocal(d(pm, 16)));
    }

    public static Object m4x4makeBasis(Object pvx, Object pvy, Object pvz) {
        double[] vx = d(pvx, 3), vy = d(pvy, 3), vz = d(pvz, 3), r = new double[16];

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
}
