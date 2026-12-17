package eco.kernel.experimental;

import eco.runtime.Custom;
import eco.runtime.ElmTensor;
import eco.runtime.Empty;
import kernel.support.KT;

/**
 * The JVM Tensor kernel {@link Tensor} (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md):
 * the conversion table of Design 3 with the values JavaScript computes (Java's {@code (int)} and
 * {@code (long)} casts of a double saturate, so ToInt32 and ToUint8 are the trap), element arithmetic,
 * broadcasting order, Gauss-Jordan and the FMA canary the native unit test pins
 * (test/kernel/TensorOpsTest.cpp), and the order of sums.
 */
public final class TensorTest {
    private TensorTest() {}

    static final double NAN = Double.NaN, INF = Double.POSITIVE_INFINITY;
    static final double P31 = 2147483648.0, P63 = 9223372036854775808.0;

    static ElmTensor f64(long[] dims, double... xs) {
        return ElmTensor.ofF64(dims, xs);
    }

    static double[] elems(Object t) {
        ElmTensor e = (ElmTensor) t;
        double[] out = new double[e.count()];
        for (int i = 0; i < out.length; i++) {
            out[i] = Tensor.read(e.dtype, e.data, i);
        }
        return out;
    }

    static double via(int dtype, double x) {
        Object cell = Tensor.alloc(dtype, 1);
        Tensor.write(dtype, cell, 0, x);
        return Tensor.read(dtype, cell, 0);
    }

    static double viaLong(int dtype, long x) {
        Object cell = Tensor.alloc(dtype, 1);
        Tensor.writeLong(dtype, cell, 0, x);
        return Tensor.read(dtype, cell, 0);
    }

    public static void main(String[] args) {
        KT t = KT.start("TensorTest");
        conversions(t);
        arithmetic(t);
        broadcasting(t);
        gaussJordan(t);
        reductions(t);
        t.done();
    }

    static void conversions(KT t) {
        t.eq("ToInt32 NaN", 0, Tensor.toInt32(NAN));
        t.eq("ToInt32 Infinity", 0, Tensor.toInt32(INF));
        t.eq("ToInt32 -Infinity", 0, Tensor.toInt32(-INF));
        t.eq("ToInt32 2^31", Integer.MIN_VALUE, Tensor.toInt32(P31));
        t.eq("ToInt32 -2^31-1", Integer.MAX_VALUE, Tensor.toInt32(-P31 - 1));
        t.eq("ToInt32 2^63", 0, Tensor.toInt32(P63));
        t.eq("ToInt32 255.9", 255, Tensor.toInt32(255.9));
        t.eq("ToInt32 -1", -1, Tensor.toInt32(-1));
        t.eq("ToInt32 -0.5", 0, Tensor.toInt32(-0.5));
        t.eq("ToInt32 2^32+1.5", 1, Tensor.toInt32(4294967297.5));
        t.eq("ToInt32 -(2^32+1.5)", -1, Tensor.toInt32(-4294967297.5));
        t.eq("ToInt32 1e300", 0, Tensor.toInt32(1e300));
        t.eq("ToUint8 NaN", 0, Tensor.toUint8(NAN));
        t.eq("ToUint8 255.9", 255, Tensor.toUint8(255.9));
        t.eq("ToUint8 -1", 255, Tensor.toUint8(-1));
        t.eq("ToUint8 256", 0, Tensor.toUint8(256));
        t.eq("ToUint8 257.5", 1, Tensor.toUint8(257.5));
        t.eq("ToUint8 -257.5", 255, Tensor.toUint8(-257.5));
        t.eq("ToUint8 2^31", 0, Tensor.toUint8(P31));
        t.eq("I64 NaN", 0L, Tensor.toInt64Clamped(NAN));
        t.eq("I64 2^63", Long.MAX_VALUE, Tensor.toInt64Clamped(P63));
        t.eq("I64 -2^63", Long.MIN_VALUE, Tensor.toInt64Clamped(-P63));
        t.eq("I64 -2^64", Long.MIN_VALUE, Tensor.toInt64Clamped(-2 * P63));
        t.eq("I64 -1.9", -1L, Tensor.toInt64Clamped(-1.9));
        t.ok("Boolean 0, -0, NaN", Tensor.toBool(0.0) == 0 && Tensor.toBool(-0.0) == 0 && Tensor.toBool(NAN) == 0);
        t.ok("Boolean 0.1, -Infinity", Tensor.toBool(0.1) == 1 && Tensor.toBool(-INF) == 1);

        t.eq("F32 0.1", (double) 0.1f, via(Tensor.F32, 0.1));
        t.eq("F32 1e40", INF, via(Tensor.F32, 1e40));
        t.eq("I32 2^31", -2147483648.0, via(Tensor.I32, P31));
        t.eq("U8 255.9", 255.0, via(Tensor.U8, 255.9));
        t.eq("U8 -1", 255.0, via(Tensor.U8, -1));
        t.eq("Boolean 2", 1.0, via(Tensor.BOOL, 2));
        t.eq("readLong of F64 1e19", Long.MAX_VALUE, Tensor.readLong(Tensor.F64, new double[] {1e19}, 0));

        Object cell = Tensor.alloc(Tensor.I64, 1);
        Tensor.writeLong(Tensor.I64, cell, 0, (1L << 53) + 1);
        t.eq("I64 2^53+1 exact", (1L << 53) + 1, Tensor.readLong(Tensor.I64, cell, 0));
        t.eq("Int into I32 wraps", 5.0, viaLong(Tensor.I32, (1L << 32) + 5));
        t.eq("Int into U8 wraps", 44.0, viaLong(Tensor.U8, 300));
        t.eq("Int -1 into U8", 255.0, viaLong(Tensor.U8, -1));
        t.eq("Int into F32 rounds", 16777216.0, viaLong(Tensor.F32, 16777217));
        t.eq("Int 2 into Boolean", 1.0, viaLong(Tensor.BOOL, 2));
    }

    static double arith(String op, int dtype, double a, double b) {
        long[] d = {1};
        Object x = Tensor.alloc(dtype, 1), y = Tensor.alloc(dtype, 1);
        Tensor.write(dtype, x, 0, a);
        Tensor.write(dtype, y, 0, b);
        ElmTensor ta = Tensor.make(dtype, d, x), tb = Tensor.make(dtype, new long[] {1}, y);
        Object r = switch (op) {
            case "add" -> Tensor.add(ta, tb);
            case "sub" -> Tensor.sub(ta, tb);
            case "mul" -> Tensor.mul(ta, tb);
            default -> Tensor.div(ta, tb);
        };
        return elems(r)[0];
    }

    static void arithmetic(KT t) {
        t.eq("I64 MIN / -1", (double) Long.MIN_VALUE, arith("div", Tensor.I64, -P63, -1));
        t.eq("I64 7 / 0", 0.0, arith("div", Tensor.I64, 7, 0));
        t.eq("I64 -7 / 2", -3.0, arith("div", Tensor.I64, -7, 2));
        t.eq("I32 MAX + 1", -2147483648.0, arith("add", Tensor.I32, 2147483647, 1));
        t.eq("I32 65536 * 65536", 0.0, arith("mul", Tensor.I32, 65536, 65536));
        t.eq("I32 MIN / -1", -2147483648.0, arith("div", Tensor.I32, -P31, -1));
        t.eq("U8 250 + 10", 4.0, arith("add", Tensor.U8, 250, 10));
        t.eq("U8 3 - 5", 254.0, arith("sub", Tensor.U8, 3, 5));
        t.eq("U8 16 * 17", 16.0, arith("mul", Tensor.U8, 16, 17));
        t.eq("U8 7 / 0", 0.0, arith("div", Tensor.U8, 7, 0));
        t.eq("F32 0.1 + 0.2", (double) (0.1f + 0.2f), arith("add", Tensor.F32, 0.1f, 0.2f));
        t.eq("F32 1 / 3", (double) (1.0f / 3.0f), arith("div", Tensor.F32, 1, 3));
    }

    static void broadcasting(KT t) {
        Object r = Tensor.add(f64(new long[] {2, 1}, 10, 20), f64(new long[] {1, 3}, 1, 2, 3));
        t.ok("[2,1] + [1,3] row-major", java.util.Arrays.equals(new double[] {11, 12, 13, 21, 22, 23}, elems(r)));
        t.ok("[2,1] + [1,3] shape", java.util.Arrays.equals(new long[] {2, 3}, ((ElmTensor) r).dims));
        Object s = Tensor.sub(f64(new long[] {2, 3}, 1, 2, 3, 4, 5, 6), f64(new long[] {3}, 1, 2, 3));
        t.ok("[2,3] - [3]", java.util.Arrays.equals(new double[] {0, 0, 0, 3, 3, 3}, elems(s)));
        Object z = Tensor.add(f64(new long[] {1}, 5), f64(new long[] {0}));
        t.ok("[1] + [0] is [0]", ((ElmTensor) z).count() == 0 && ((ElmTensor) z).dims[0] == 0);
        Object tr = Tensor.transpose(f64(new long[] {2, 3}, 1, 2, 3, 4, 5, 6));
        t.ok("transpose [2,3]", java.util.Arrays.equals(new double[] {1, 4, 2, 5, 3, 6}, elems(tr)));
    }

    static void gaussJordan(KT t) {
        Object inv = Tensor.inverse(f64(new long[] {2, 2}, 1, 1, -1, 1));
        t.ok("inverse: Just", inv instanceof Custom);
        t.ok("inverse of [[1,1],[-1,1]] (first pivot on ties)",
                java.util.Arrays.equals(new double[] {0.5, -0.5, 0.5, 0.5}, elems(((Custom) inv).get(0))));
        t.same("singular: Nothing", Empty.INSTANCE, Tensor.inverse(f64(new long[] {2, 2}, 1, 2, 2, 4)));
        double e = Math.scalb(1.0, -27);
        t.same("FMA canary: 1 - (1-e)(1+e) is 0, a zero pivot", Empty.INSTANCE,
                Tensor.inverse(f64(new long[] {2, 2}, 1, 1 + e, 1 - e, 1)));
        double[] swapped = Tensor.inverseGaussJordan(new double[] {0, 1, 1, 0}, 2);
        t.ok("row swap", swapped != null && java.util.Arrays.equals(new double[] {0, 1, 1, 0}, swapped));
    }

    static void reductions(KT t) {
        double s = Tensor.sum(f64(new long[] {1}, -0.0));
        t.ok("sum of a lone -0 is -0", s == 0 && 1 / s < 0);
        t.eq("sum left to right", 1e16, Tensor.sum(f64(new long[] {3}, 1e16, 1, 1)));
        t.eq("argmax of the first NaN", 2L, Tensor.argmax(f64(new long[] {4}, 1, 3, NAN, 3)));
        t.eq("argmax of the first maximum", 1L, Tensor.argmax(f64(new long[] {4}, 1, 3, 2, 3)));
    }
}
