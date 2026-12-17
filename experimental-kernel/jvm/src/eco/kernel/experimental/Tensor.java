package eco.kernel.experimental;

import eco.kernel.elm.bytes.ElmBytes;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmTensor;
import eco.runtime.Empty;
import eco.runtime.EStrs;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.Arrays;

/**
 * eco/experimental's {@code Tensor} kernel ({@code Eco.Kernel.Tensor},
 * plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md): a port of
 * experimental-kernel/src/eco-experimental/Tensor/TensorExports.cpp and TensorOps.hpp over
 * {@link ElmTensor}. Every result equals the native kernel's and the JS kernel's bit for bit: the
 * conversion table, each element type's arithmetic, and the row-major, left-to-right order of reductions,
 * {@code matmul} and {@code dot} (Design 3). Java's double arithmetic is IEEE without contraction.
 *
 * <p>The conversions are written out: Java's {@code (int)} and {@code (long)} casts of a double saturate,
 * where ToInt32 and ToUint8 wrap modulo 2^32 and 256.
 *
 * <p>Validation lives in Tensor.elm (Design 2); the API's crashes go through {@link Rt#crash} with the
 * native messages. An Int crosses as {@code long}, a Float as {@code double}, anything else as
 * {@code Object}. The {@code Tensor.Math} conversions return their argument: linear-algebra's values are
 * F64 tensors already (plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md).
 */
public final class Tensor {
    private Tensor() {}

    static final int F64 = ElmTensor.F64, F32 = ElmTensor.F32, I64 = ElmTensor.I64, I32 = ElmTensor.I32,
            U8 = ElmTensor.U8, BOOL = ElmTensor.BOOL;

    private static final String[] NAMES = {"F64", "F32", "I64", "I32", "U8", "Boolean"};

    private static final int ADD = 0, SUB = 1, MUL = 2, DIV = 3;
    private static final String[] OP_NAMES = {"add", "sub", "mul", "div"};

    // ---- Crashes and checks

    private static Error crash(String msg) {
        throw Rt.crash(EStrs.fromJava(msg));
    }

    private static Error internal(String fn, String what) {
        throw crash("Tensor." + fn + ": internal error: " + what);
    }

    static String shapeText(long[] s) {
        StringBuilder b = new StringBuilder("[");
        for (int i = 0; i < s.length; i++) {
            if (i > 0) {
                b.append(',');
            }
            b.append(s[i]);
        }
        return b.append(']').toString();
    }

    private static void checkArith(String op, ElmTensor a, ElmTensor b) {
        if (a.dtype != b.dtype) {
            throw crash("Tensor." + op + ": dtypes " + NAMES[a.dtype] + " and " + NAMES[b.dtype] + " differ");
        }
        if (a.dtype == BOOL) {
            throw crash("Tensor." + op + ": Boolean tensors have no arithmetic");
        }
    }

    /** The element count of {@code s}, or -1 past {@link ElmTensor#MAX_ELEMENTS} (overflow included). */
    private static long checkedCount(long[] s) {
        for (long d : s) {
            if (d == 0) {
                return 0;
            }
        }
        long n = 1;
        for (long d : s) {
            try {
                n = Math.multiplyExact(n, d);
            } catch (ArithmeticException overflow) {
                return -1;
            }
            if (n > ElmTensor.MAX_ELEMENTS) {
                return -1;
            }
        }
        return n;
    }

    private static void checkResultSize(String op, long[] s) {
        if (checkedCount(s) >= 0) {
            return;
        }
        double n = 1;
        for (long d : s) {
            n = n * (double) d;
        }
        throw crash("Tensor." + op + ": the result would have " + String.format("%.0f", n)
                + " elements, more than " + ElmTensor.MAX_ELEMENTS);
    }

    // ---- Arguments

    private static long[] ints(Object list) {
        int n = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            n++;
        }
        long[] out = new long[n];
        int i = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            out[i++] = c.headLong();
        }
        return out;
    }

    private static double[] floats(Object list) {
        int n = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            n++;
        }
        double[] out = new double[n];
        int i = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            out[i++] = c.headDouble();
        }
        return out;
    }

    private static long[] readShape(String fn, Object list) {
        long[] s = ints(list);
        if (s.length > ElmTensor.MAX_RANK) {
            throw internal(fn, "rank " + s.length);
        }
        for (long d : s) {
            if (d < 0) {
                throw internal(fn, "negative dimension");
            }
        }
        if (checkedCount(s) < 0) {
            throw internal(fn, "too many elements");
        }
        return s;
    }

    private static int dtypeCode(String fn, long code) {
        if (code < 0 || code > BOOL) {
            throw internal(fn, "dtype code " + code);
        }
        return (int) code;
    }

    private static Object listOfLongs(long[] xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    private static Object listOfDoubles(double[] xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    // ---- Storage
    //
    // A tensor's element array (ElmTensor.data, or a fresh buffer from alloc that becomes one) is internal
    // storage, never an Elm value. The dtype-dispatched primitives below (make, read, readLong, write,
    // writeLong, loadBits, storeBits, arithAt) are the only methods of this kernel that cast it;
    // test/scripts/check-jvm-array-access.sh allow-lists exactly them, so the rest of the kernel goes
    // through them or ElmTensor's typed views (f64(), i64(), ...).

    static Object alloc(int dtype, int n) {
        return switch (dtype) {
            case F64 -> new double[n];
            case F32 -> new float[n];
            case I64 -> new long[n];
            case I32 -> new int[n];
            default -> new byte[n];
        };
    }

    static ElmTensor make(int dtype, long[] dims, Object data) {
        return switch (dtype) {
            case F64 -> ElmTensor.ofF64(dims, (double[]) data);
            case F32 -> ElmTensor.ofF32(dims, (float[]) data);
            case I64 -> ElmTensor.ofI64(dims, (long[]) data);
            case I32 -> ElmTensor.ofI32(dims, (int[]) data);
            case U8 -> ElmTensor.ofU8(dims, (byte[]) data);
            default -> ElmTensor.ofBool(dims, (byte[]) data);
        };
    }

    // ---- The conversion table (Design 3)

    /** JavaScript's ToInt32: NaN and ±Infinity give 0; otherwise truncate and wrap modulo 2^32. */
    static int toInt32(double x) {
        if (Double.isNaN(x) || Double.isInfinite(x)) {
            return 0;
        }
        double m = (x < 0 ? Math.ceil(x) : Math.floor(x)) % 4294967296.0;
        if (m < 0) {
            m += 4294967296.0;
        }
        return (int) (long) m;
    }

    /** JavaScript's ToUint8: NaN and ±Infinity give 0; otherwise truncate and wrap modulo 256. */
    static int toUint8(double x) {
        if (Double.isNaN(x) || Double.isInfinite(x)) {
            return 0;
        }
        double m = (x < 0 ? Math.ceil(x) : Math.floor(x)) % 256.0;
        if (m < 0) {
            m += 256.0;
        }
        return (int) m;
    }

    /** The I64 rule: NaN 0; truncate; clamp below -2^63 and at or above 2^63. */
    static long toInt64Clamped(double x) {
        if (Double.isNaN(x)) {
            return 0;
        }
        if (x >= 9223372036854775808.0) {
            return Long.MAX_VALUE;
        }
        if (x < -9223372036854775808.0) {
            return Long.MIN_VALUE;
        }
        return (long) x;
    }

    /** The Boolean rule: 0 for 0, -0 and NaN; 1 otherwise. */
    static byte toBool(double x) {
        return (x == 0 || Double.isNaN(x)) ? (byte) 0 : (byte) 1;
    }

    static double read(int dtype, Object data, int i) {
        return switch (dtype) {
            case F64 -> ((double[]) data)[i];
            case F32 -> (double) ((float[]) data)[i];
            case I64 -> (double) ((long[]) data)[i];
            case I32 -> (double) ((int[]) data)[i];
            default -> (double) (((byte[]) data)[i] & 0xFF);
        };
    }

    static long readLong(int dtype, Object data, int i) {
        return dtype == I64 ? ((long[]) data)[i] : toInt64Clamped(read(dtype, data, i));
    }

    static void write(int dtype, Object data, int i, double x) {
        switch (dtype) {
            case F64 -> ((double[]) data)[i] = x;
            case F32 -> ((float[]) data)[i] = (float) x;
            case I64 -> ((long[]) data)[i] = toInt64Clamped(x);
            case I32 -> ((int[]) data)[i] = toInt32(x);
            case U8 -> ((byte[]) data)[i] = (byte) toUint8(x);
            default -> ((byte[]) data)[i] = toBool(x);
        }
    }

    static void writeLong(int dtype, Object data, int i, long x) {
        switch (dtype) {
            case F64 -> ((double[]) data)[i] = (double) x;
            case F32 -> ((float[]) data)[i] = (float) x;
            case I64 -> ((long[]) data)[i] = x;
            case I32 -> ((int[]) data)[i] = (int) x;
            case U8 -> ((byte[]) data)[i] = (byte) x;
            default -> ((byte[]) data)[i] = x != 0 ? (byte) 1 : (byte) 0;
        }
    }

    /**
     * The raw bits of element {@code i} (sign-extended; only the low {@code elemWidth} bytes count), as
     * {@code toBytes} writes them: no conversion, -0 kept.
     */
    static long loadBits(int dtype, Object data, int i) {
        return switch (dtype) {
            case F64 -> Double.doubleToRawLongBits(((double[]) data)[i]);
            case F32 -> Float.floatToRawIntBits(((float[]) data)[i]);
            case I64 -> ((long[]) data)[i];
            case I32 -> ((int[]) data)[i];
            default -> ((byte[]) data)[i];
        };
    }

    /** Stores the low {@code elemWidth} bytes of {@code bits} as element {@code i}, as {@code fromBytes} reads them. */
    static void storeBits(int dtype, Object data, int i, long bits) {
        switch (dtype) {
            case F64 -> ((double[]) data)[i] = Double.longBitsToDouble(bits);
            case F32 -> ((float[]) data)[i] = Float.intBitsToFloat((int) bits);
            case I64 -> ((long[]) data)[i] = bits;
            case I32 -> ((int[]) data)[i] = (int) bits;
            case U8 -> ((byte[]) data)[i] = (byte) bits;
            default -> ((byte[]) data)[i] = bits != 0 ? (byte) 1 : (byte) 0;
        }
    }

    // ---- Element arithmetic

    private static double arithD(int op, double a, double b) {
        return switch (op) {
            case ADD -> a + b;
            case SUB -> a - b;
            case MUL -> a * b;
            default -> a / b;
        };
    }

    private static long arithJ(int op, long a, long b) {
        return switch (op) {
            case ADD -> a + b;
            case SUB -> a - b;
            case MUL -> a * b;
            default -> b == 0 ? 0 : a / b; // Long.MIN_VALUE / -1 is Long.MIN_VALUE in Java
        };
    }

    /** {@code a[ia] op b[ib]} into {@code out[io]}, in the arithmetic of {@code dtype} (not Boolean). */
    static void arithAt(int op, int dtype, Object a, int ia, Object b, int ib, Object out, int io) {
        switch (dtype) {
            case F64 -> ((double[]) out)[io] = arithD(op, ((double[]) a)[ia], ((double[]) b)[ib]);
            case F32 -> ((float[]) out)[io] =
                    (float) arithD(op, (double) ((float[]) a)[ia], (double) ((float[]) b)[ib]);
            case I64 -> ((long[]) out)[io] = arithJ(op, ((long[]) a)[ia], ((long[]) b)[ib]);
            case I32 -> ((int[]) out)[io] = (int) arithJ(op, ((int[]) a)[ia], ((int[]) b)[ib]);
            default -> ((byte[]) out)[io] = (byte) arithJ(op, ((byte[]) a)[ia] & 0xFF, ((byte[]) b)[ib] & 0xFF);
        }
    }

    private static Object binary(int op, Object pa, Object pb) {
        String name = OP_NAMES[op];
        ElmTensor a = (ElmTensor) pa, b = (ElmTensor) pb;
        checkArith(name, a, b);
        long[] sa = a.dims, sb = b.dims;
        int r = Math.max(sa.length, sb.length);
        long[] so = new long[r];
        for (int k = 0; k < r; k++) {
            long da = k < sa.length ? sa[sa.length - 1 - k] : 1;
            long db = k < sb.length ? sb[sb.length - 1 - k] : 1;
            long d;
            if (da == db) {
                d = da;
            } else if (da == 1) {
                d = db;
            } else if (db == 1) {
                d = da;
            } else {
                throw crash("Tensor." + name + ": shapes " + shapeText(sa) + " and " + shapeText(sb)
                        + " do not broadcast");
            }
            so[r - 1 - k] = d;
        }
        checkResultSize(name, so);
        int n = (int) checkedCount(so);
        int dt = a.dtype;
        Object out = alloc(dt, n);
        long[] stA = strides(sa, so), stB = strides(sb, so);
        long[] idx = new long[r];
        long ia = 0, ib = 0;
        for (int i = 0; i < n; i++) {
            arithAt(op, dt, a.data, (int) ia, b.data, (int) ib, out, i);
            for (int k = r - 1; k >= 0; k--) {
                if (++idx[k] < so[k]) {
                    ia += stA[k];
                    ib += stB[k];
                    break;
                }
                ia -= stA[k] * (so[k] - 1);
                ib -= stB[k] * (so[k] - 1);
                idx[k] = 0;
            }
        }
        return make(dt, so, out);
    }

    private static long[] strides(long[] s, long[] so) {
        long[] st = new long[so.length];
        long stride = 1;
        for (int k = 0; k < so.length; k++) {
            int o = so.length - 1 - k;
            if (k < s.length) {
                long d = s[s.length - 1 - k];
                st[o] = (d == 1 && so[o] != 1) ? 0 : stride;
                stride *= d;
            }
        }
        return st;
    }

    // ---- Construction

    public static Object fromList(long code, Object shapeList, Object xs) {
        int dt = dtypeCode("fromList", code);
        long[] s = readShape("fromList", shapeList);
        double[] v = floats(xs);
        if (v.length != checkedCount(s)) {
            throw internal("fromList", "element count");
        }
        Object data = alloc(dt, v.length);
        for (int i = 0; i < v.length; i++) {
            write(dt, data, i, v[i]);
        }
        return make(dt, s, data);
    }

    public static Object fromIntList(long code, Object shapeList, Object xs) {
        int dt = dtypeCode("fromIntList", code);
        long[] s = readShape("fromIntList", shapeList);
        long[] v = ints(xs);
        if (v.length != checkedCount(s)) {
            throw internal("fromIntList", "element count");
        }
        Object data = alloc(dt, v.length);
        for (int i = 0; i < v.length; i++) {
            writeLong(dt, data, i, v[i]);
        }
        return make(dt, s, data);
    }

    public static Object fill(long code, Object shapeList, double x) {
        int dt = dtypeCode("fill", code);
        long[] s = readShape("fill", shapeList);
        int n = (int) checkedCount(s);
        Object data = alloc(dt, n);
        for (int i = 0; i < n; i++) {
            write(dt, data, i, x);
        }
        return make(dt, s, data);
    }

    public static Object range(double start, double step, long count) {
        if (count < 0 || count > ElmTensor.MAX_ELEMENTS) {
            throw internal("range", "count " + count);
        }
        double[] d = new double[(int) count];
        for (int i = 0; i < d.length; i++) {
            d[i] = start + (double) i * step;
        }
        return ElmTensor.ofF64(new long[] {count}, d);
    }

    // ---- Inspection

    public static Object shape(Object t) {
        return listOfLongs(((ElmTensor) t).dims);
    }

    public static long dtype(Object t) {
        return ((ElmTensor) t).dtype;
    }

    public static long size(Object t) {
        return ((ElmTensor) t).count();
    }

    public static double getFlat(long i, Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (i < 0 || i >= t.count()) {
            throw internal("getFlat", "index " + i);
        }
        return read(t.dtype, t.data, (int) i);
    }

    public static Object toList(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        double[] xs = new double[t.count()];
        for (int i = 0; i < xs.length; i++) {
            xs[i] = read(t.dtype, t.data, i);
        }
        return listOfDoubles(xs);
    }

    public static Object toIntList(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        long[] xs = new long[t.count()];
        for (int i = 0; i < xs.length; i++) {
            xs[i] = readLong(t.dtype, t.data, i);
        }
        return listOfLongs(xs);
    }

    // ---- Element-wise

    public static Object add(Object a, Object b) {
        return binary(ADD, a, b);
    }

    public static Object sub(Object a, Object b) {
        return binary(SUB, a, b);
    }

    public static Object mul(Object a, Object b) {
        return binary(MUL, a, b);
    }

    public static Object div(Object a, Object b) {
        return binary(DIV, a, b);
    }

    public static Object map(Object f, Object pt) {
        ElmTensor t = (ElmTensor) pt;
        Closure c = (Closure) f;
        int n = t.count();
        Object data = alloc(t.dtype, n);
        for (int i = 0; i < n; i++) {
            write(t.dtype, data, i, c.call_D_D(read(t.dtype, t.data, i)));
        }
        return make(t.dtype, Arrays.copyOf(t.dims, t.dims.length), data);
    }

    public static Object cast(long code, Object pt) {
        int to = dtypeCode("cast", code);
        ElmTensor t = (ElmTensor) pt;
        int n = t.count();
        Object data = alloc(to, n);
        if (t.dtype == to) {
            System.arraycopy(t.data, 0, data, 0, n);
        } else if (t.dtype == I64) {
            long[] src = t.i64();
            for (int i = 0; i < n; i++) {
                writeLong(to, data, i, src[i]);
            }
        } else {
            for (int i = 0; i < n; i++) {
                write(to, data, i, read(t.dtype, t.data, i));
            }
        }
        return make(to, Arrays.copyOf(t.dims, t.dims.length), data);
    }

    // ---- Shapes

    private static Object copyData(ElmTensor t) {
        int n = t.count();
        Object data = alloc(t.dtype, n);
        System.arraycopy(t.data, 0, data, 0, n);
        return data;
    }

    public static Object reshape(Object shapeList, Object pt) {
        ElmTensor t = (ElmTensor) pt;
        long[] s = readShape("reshape", shapeList);
        if (checkedCount(s) != t.count()) {
            throw internal("reshape", "element count");
        }
        return make(t.dtype, s, copyData(t));
    }

    public static Object transpose(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        long[] s = t.dims;
        int r = s.length, n = t.count();
        long[] rs = new long[r];
        for (int i = 0; i < r; i++) {
            rs[i] = s[r - 1 - i];
        }
        if (r <= 1) {
            return make(t.dtype, rs, copyData(t));
        }
        Object data = alloc(t.dtype, n);
        long[] dstStride = new long[r];
        long st = 1;
        for (int k = 0; k < r; k++) {
            dstStride[r - 1 - k] = st;
            st *= s[k];
        }
        long[] idx = new long[r];
        long off = 0;
        for (int i = 0; i < n; i++) {
            System.arraycopy(t.data, i, data, (int) off, 1);
            for (int d = r - 1; d >= 0; d--) {
                long sd = dstStride[r - 1 - d];
                if (++idx[d] < s[d]) {
                    off += sd;
                    break;
                }
                off -= sd * (s[d] - 1);
                idx[d] = 0;
            }
        }
        return make(t.dtype, rs, data);
    }

    public static Object slice(Object startsList, Object endsList, Object pt) {
        ElmTensor t = (ElmTensor) pt;
        long[] st = ints(startsList), en = ints(endsList);
        long[] s = t.dims;
        int r = s.length;
        if (st.length != en.length || st.length > r) {
            throw internal("slice", "bounds");
        }
        long[] start = new long[r], end = new long[r], rs = new long[r];
        for (int d = 0; d < r; d++) {
            start[d] = d < st.length ? st[d] : 0;
            end[d] = d < en.length ? en[d] : s[d];
            if (start[d] < 0 || start[d] > end[d] || end[d] > s[d]) {
                throw internal("slice", "bounds");
            }
            rs[d] = end[d] - start[d];
        }
        int n = (int) checkedCount(rs);
        Object data = alloc(t.dtype, n);
        if (n > 0) {
            if (r == 0) {
                System.arraycopy(t.data, 0, data, 0, 1);
            } else {
                long[] srcStride = new long[r];
                long sst = 1;
                for (int d = r - 1; d >= 0; d--) {
                    srcStride[d] = sst;
                    sst *= s[d];
                }
                int run = (int) rs[r - 1];
                int rows = n / run;
                long[] idx = new long[r];
                int o = 0;
                for (int row = 0; row < rows; row++) {
                    long off = 0;
                    for (int d = 0; d < r; d++) {
                        off += (start[d] + idx[d]) * srcStride[d];
                    }
                    System.arraycopy(t.data, (int) off, data, o, run);
                    o += run;
                    for (int d = r - 2; d >= 0; d--) {
                        if (++idx[d] < rs[d]) {
                            break;
                        }
                        idx[d] = 0;
                    }
                }
            }
        }
        return make(t.dtype, rs, data);
    }

    public static Object concat(long axis, Object list) {
        int count = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            count++;
        }
        if (count == 0) {
            throw internal("concat", "empty list");
        }
        ElmTensor[] ts = new ElmTensor[count];
        int k = 0;
        for (Object o = list; o instanceof Cons c; o = c.tail()) {
            ts[k++] = (ElmTensor) c.head();
        }
        ElmTensor first = ts[0];
        int r = first.dims.length;
        if (axis < 0 || axis >= r) {
            throw internal("concat", "axis");
        }
        int ax = (int) axis;
        long total = 0;
        for (ElmTensor t : ts) {
            if (t.dtype != first.dtype || t.dims.length != r) {
                throw internal("concat", "dtype or rank");
            }
            for (int d = 0; d < r; d++) {
                if (d != ax && t.dims[d] != first.dims[d]) {
                    throw internal("concat", "dimensions");
                }
            }
            total += t.dims[ax];
        }
        long[] rs = Arrays.copyOf(first.dims, first.dims.length);
        rs[ax] = total;
        long n = checkedCount(rs);
        if (n < 0) {
            throw internal("concat", "too many elements");
        }
        long outer = 1, inner = 1;
        for (int d = 0; d < ax; d++) {
            outer *= rs[d];
        }
        for (int d = ax + 1; d < r; d++) {
            inner *= rs[d];
        }
        Object data = alloc(first.dtype, (int) n);
        if (n > 0) {
            long row = total * inner;
            long offset = 0;
            for (ElmTensor t : ts) {
                long block = t.dims[ax] * inner;
                for (long o = 0; o < outer; o++) {
                    System.arraycopy(t.data, (int) (o * block), data, (int) (o * row + offset), (int) block);
                }
                offset += block;
            }
        }
        return make(first.dtype, rs, data);
    }

    // ---- Reductions

    private static double sumOf(ElmTensor t) {
        int n = t.count();
        if (n == 0) {
            return 0.0;
        }
        double acc = read(t.dtype, t.data, 0);
        for (int i = 1; i < n; i++) {
            acc = acc + read(t.dtype, t.data, i);
        }
        return acc;
    }

    public static double sum(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (t.dtype == BOOL) {
            throw crash("Tensor.sum: Boolean tensors have no arithmetic");
        }
        return sumOf(t);
    }

    public static double mean(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (t.dtype == BOOL) {
            throw crash("Tensor.mean: Boolean tensors have no arithmetic");
        }
        return sumOf(t) / (double) t.count();
    }

    private static int argmaxFirst(ElmTensor t) {
        int n = t.count();
        int best = 0;
        double bv = read(t.dtype, t.data, 0);
        if (Double.isNaN(bv)) {
            return 0;
        }
        for (int i = 1; i < n; i++) {
            double v = read(t.dtype, t.data, i);
            if (Double.isNaN(v)) {
                return i;
            }
            if (v > bv) {
                bv = v;
                best = i;
            }
        }
        return best;
    }

    public static double max(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (t.count() == 0) {
            throw internal("max", "empty tensor");
        }
        return read(t.dtype, t.data, argmaxFirst(t));
    }

    public static long argmax(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (t.count() == 0) {
            throw internal("argmax", "empty tensor");
        }
        return argmaxFirst(t);
    }

    // ---- Linear algebra

    public static Object matmul(Object pa, Object pb) {
        ElmTensor a = (ElmTensor) pa, b = (ElmTensor) pb;
        checkArith("matmul", a, b);
        long[] sa = a.dims, sb = b.dims;
        if (sa.length != 2 || sb.length != 2 || sa[1] != sb[0]) {
            throw crash("Tensor.matmul: shapes " + shapeText(sa) + " and " + shapeText(sb) + " do not match");
        }
        int dt = a.dtype;
        long[] rs = {sa[0], sb[1]};
        checkResultSize("matmul", rs);
        int m = (int) sa[0], k = (int) sa[1], n = (int) sb[1];
        Object out = alloc(dt, m * n);
        Object prod = alloc(dt, 1);
        for (int i = 0; i < m; i++) {
            for (int j = 0; j < n; j++) {
                int o = i * n + j;
                if (k == 0) {
                    writeLong(dt, out, o, 0);
                    continue;
                }
                arithAt(MUL, dt, a.data, i * k, b.data, j, out, o);
                for (int p = 1; p < k; p++) {
                    arithAt(MUL, dt, a.data, i * k + p, b.data, p * n + j, prod, 0);
                    arithAt(ADD, dt, out, o, prod, 0, out, o);
                }
            }
        }
        return make(dt, rs, out);
    }

    public static double dot(Object pa, Object pb) {
        ElmTensor a = (ElmTensor) pa, b = (ElmTensor) pb;
        checkArith("dot", a, b);
        long[] sa = a.dims, sb = b.dims;
        if (sa.length != 1 || sb.length != 1 || sa[0] != sb[0]) {
            throw crash("Tensor.dot: shapes " + shapeText(sa) + " and " + shapeText(sb) + " do not match");
        }
        int n = (int) sa[0], dt = a.dtype;
        if (n == 0) {
            return 0.0;
        }
        Object acc = alloc(dt, 1), prod = alloc(dt, 1);
        arithAt(MUL, dt, a.data, 0, b.data, 0, acc, 0);
        for (int p = 1; p < n; p++) {
            arithAt(MUL, dt, a.data, p, b.data, p, prod, 0);
            arithAt(ADD, dt, acc, 0, prod, 0, acc, 0);
        }
        return read(dt, acc, 0);
    }

    public static Object outer(Object pa, Object pb) {
        ElmTensor a = (ElmTensor) pa, b = (ElmTensor) pb;
        checkArith("outer", a, b);
        long[] sa = a.dims, sb = b.dims;
        if (sa.length != 1 || sb.length != 1) {
            throw crash("Tensor.outer: shapes " + shapeText(sa) + " and " + shapeText(sb) + " are not both rank 1");
        }
        long[] rs = {sa[0], sb[0]};
        checkResultSize("outer", rs);
        int m = (int) sa[0], n = (int) sb[0], dt = a.dtype;
        Object out = alloc(dt, m * n);
        for (int i = 0; i < m; i++) {
            for (int j = 0; j < n; j++) {
                arithAt(MUL, dt, a.data, i, b.data, j, out, i * n + j);
            }
        }
        return make(dt, rs, out);
    }

    /** Gauss-Jordan with partial pivoting in double (TensorOps.hpp {@code inverseGaussJordan}); null if singular. */
    static double[] inverseGaussJordan(double[] a, int n) {
        int w = 2 * n;
        double[] work = new double[n * w];
        for (int r = 0; r < n; r++) {
            for (int j = 0; j < w; j++) {
                work[r * w + j] = j < n ? a[r * n + j] : (j - n == r ? 1.0 : 0.0);
            }
        }
        for (int c = 0; c < n; c++) {
            int p = c;
            double best = Math.abs(work[c * w + c]);
            for (int r = c + 1; r < n; r++) {
                double v = Math.abs(work[r * w + c]);
                if (v > best) {
                    best = v;
                    p = r;
                }
            }
            if (work[p * w + c] == 0) {
                return null;
            }
            if (p != c) {
                for (int j = 0; j < w; j++) {
                    double tmp = work[c * w + j];
                    work[c * w + j] = work[p * w + j];
                    work[p * w + j] = tmp;
                }
            }
            double pv = work[c * w + c];
            for (int j = 0; j < w; j++) {
                work[c * w + j] = work[c * w + j] / pv;
            }
            for (int r = 0; r < n; r++) {
                if (r == c) {
                    continue;
                }
                double f = work[r * w + c];
                for (int j = 0; j < w; j++) {
                    work[r * w + j] = work[r * w + j] - f * work[c * w + j];
                }
            }
        }
        double[] inv = new double[n * n];
        for (int r = 0; r < n; r++) {
            for (int j = 0; j < n; j++) {
                inv[r * n + j] = work[r * w + n + j];
            }
        }
        return inv;
    }

    public static Object inverse(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        if (t.dims.length != 2 || t.dims[0] != t.dims[1] || (t.dtype != F64 && t.dtype != F32)) {
            throw internal("inverse", "not a square F64 or F32 matrix");
        }
        int n = (int) t.dims[0];
        double[] a = new double[n * n];
        for (int i = 0; i < a.length; i++) {
            a[i] = read(t.dtype, t.data, i);
        }
        double[] inv = inverseGaussJordan(a, n);
        if (inv == null) {
            return Empty.INSTANCE;
        }
        Object data = alloc(t.dtype, n * n);
        for (int i = 0; i < inv.length; i++) {
            write(t.dtype, data, i, inv[i]);
        }
        return Shapes.customO(0, make(t.dtype, Arrays.copyOf(t.dims, t.dims.length), data));
    }

    // ---- Bytes (little-endian)

    public static Object toBytes(Object pt) {
        ElmTensor t = (ElmTensor) pt;
        int n = t.count(), w = ElmTensor.elemWidth(t.dtype);
        long len = (long) n * w;
        if (len > ElmTensor.MAX_ELEMENTS) {
            // A JVM byte[] holds at most Integer.MAX_VALUE - 8 bytes (natively the limit is 4 GiB).
            throw crash("Tensor.toBytes: the result would have " + len + " bytes, more than "
                    + ElmTensor.MAX_ELEMENTS + " (the largest Bytes on the JVM)");
        }
        byte[] out = new byte[(int) len];
        for (int i = 0; i < n; i++) {
            long bits = loadBits(t.dtype, t.data, i);
            for (int b = 0; b < w; b++) {
                out[i * w + b] = (byte) (bits >>> (8 * b));   // i * w < len: no overflow
            }
        }
        return ElmBytes.wrap(out);
    }

    public static Object fromBytes(long code, Object shapeList, Object bytes) {
        int dt = dtypeCode("fromBytes", code);
        long[] s = readShape("fromBytes", shapeList);
        int n = (int) checkedCount(s), w = ElmTensor.elemWidth(dt);
        byte[] in = ElmBytes.toByteArray(bytes);
        if (in.length != n * w) {
            throw internal("fromBytes", "width");
        }
        Object data = alloc(dt, n);
        for (int i = 0; i < n; i++) {
            long bits = 0;
            for (int b = 0; b < w; b++) {
                bits |= (in[i * w + b] & 0xFFL) << (8 * b);
            }
            storeBits(dt, data, i, bits);
        }
        return make(dt, s, data);
    }

    // ---- Tensor.Math: linear-algebra's values are F64 tensors already (zero copy)

    public static Object fromVec2(Object v) {
        return v;
    }

    public static Object fromVec3(Object v) {
        return v;
    }

    public static Object fromVec4(Object v) {
        return v;
    }

    public static Object fromMat4(Object m) {
        return m;
    }

    public static Object toVec2(Object t) {
        return t;
    }

    public static Object toVec3(Object t) {
        return t;
    }

    public static Object toVec4(Object t) {
        return t;
    }

    public static Object toMat4(Object t) {
        return t;
    }
}
