package eco.kernel.explorations.linearalgebra;

import eco.runtime.Custom;
import eco.runtime.ElmTensor;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Shapes;
import kernel.support.KT;

/**
 * The JVM linear-algebra kernel {@link MJS} (plans/eco-0.3.0-elm-explorations-03-linear-algebra-on-tensor.md
 * step 4): record slot orders (Vec4 w first, Mat4 transposed), reading a record built from Double objects,
 * {@code inverse} of a singular matrix and of one with determinant -0 ({@code Nothing}), and a sample of
 * formulas against the bits MJS.js computes on node, the numbers the native unit test pins
 * (test/kernel/MJSKernelTest.cpp, from test/kernel/mjs-reference.js), the FMA canary among them.
 */
public final class MJSTest {
    private MJSTest() {}

    static ElmTensor vec(double... xs) {
        return ElmTensor.ofF64(new long[] {xs.length}, xs);
    }

    static ElmTensor mat(double... xs) {
        return ElmTensor.ofF64(new long[] {4, 4}, xs);
    }

    static double[] data(Object v) {
        return (double[]) ((ElmTensor) v).data;
    }

    static double[] slots(Object rec) {
        Record r = (Record) rec;
        double[] out = new double[r.arity()];
        for (int i = 0; i < out.length; i++) {
            out[i] = r.getDouble(i);
        }
        return out;
    }

    /** Checks the bits of {@code got} against node's {@code want}. */
    static void bits(KT t, String what, long[] want, double[] got) {
        boolean same = want.length == got.length;
        for (int i = 0; same && i < got.length; i++) {
            same = Double.doubleToRawLongBits(got[i]) == want[i];
        }
        if (!same) {
            StringBuilder sb = new StringBuilder();
            for (double g : got) {
                sb.append(Long.toHexString(Double.doubleToRawLongBits(g))).append(' ');
            }
            System.out.println("  " + what + " got: " + sb);
        }
        t.ok(what + ": the bits of MJS.js on node", same);
    }

    static final ElmTensor A3 = vec(1.5, -2.25, 3.125);
    static final ElmTensor B3 = vec(0.1, 0.7, -0.3);
    static final ElmTensor C3 = vec(0.2, 1, 0.1);
    static final ElmTensor A4 = vec(1.5, -2.25, 3.125, 0.2);
    static final ElmTensor M = mat(2, 0.3, -1.1, 0.05, 0.7, 1.9, 0.4, -0.2, -0.6, 0.25, 2.3, 0.15, 1.2, -3.4, 0.8, 1);
    static final ElmTensor N = mat(0.9, -0.1, 0.33, 0, 0.2, 1.1, -0.7, 0, 0.45, 0.6, 1.3, 0, -2.5, 0.75, 3.1, 1);

    public static void main(String[] args) {
        KT t = KT.start("MJSTest");
        recordOrders(t);
        maybe(t);
        formulas(t);
        t.done();
    }

    static void recordOrders(KT t) {
        double[] v4 = slots(MJS.v4toRecord(vec(1, 2, 3, 4)));
        t.ok("Vec4 record: slots w, x, y, z", v4.length == 4 && v4[0] == 4 && v4[1] == 1 && v4[2] == 2 && v4[3] == 3);
        double[] e = new double[16];
        for (int i = 0; i < 16; i++) {
            e[i] = 100 + i;
        }
        Object rec = MJS.m4x4toRecord(mat(e));
        double[] s = slots(rec);
        boolean ok = s.length == 16;
        for (int r = 1; ok && r <= 4; r++) {
            for (int c = 1; c <= 4; c++) {
                ok &= s[4 * (r - 1) + (c - 1)] == 100 + 4 * (c - 1) + (r - 1);
            }
        }
        t.ok("Mat4 record: slot 4(r-1)+(c-1) is m_rc", ok);
        t.ok("Mat4 record: 16 unboxed Float slots", ((Record) rec).kind(0) == Shapes.KIND_FLOAT
                && ((Record) rec).kind(15) == Shapes.KIND_FLOAT);
        t.ok("Mat4 toRecord then fromRecord", java.util.Arrays.equals(data(MJS.m4x4fromRecord(rec)), e));
        // A record built from Double objects (Shapes.record(Object...)) reads the same, whatever slot kinds it gets.
        Object boxed = Shapes.record(0.25, 0.5, -0.75);
        t.ok("Vec3 fromRecord of a record built from Doubles", java.util.Arrays.equals(data(MJS.v3fromRecord(boxed)),
                new double[] {0.25, 0.5, -0.75}));
        Object boxed4 = Shapes.record(9.0, 1.0, 2.0, 3.0);
        t.ok("Vec4 fromRecord: w is slot 0", java.util.Arrays.equals(data(MJS.v4fromRecord(boxed4)),
                new double[] {1, 2, 3, 9}));
    }

    static void maybe(KT t) {
        t.same("inverse of a singular matrix: Nothing", Empty.INSTANCE,
                MJS.m4x4inverse(mat(1, 2, 3, 4, 2, 4, 6, 8, 0.5, 0.25, 0.125, 1, 3, 1, 4, 1)));
        t.same("inverse with determinant -0: Nothing", Empty.INSTANCE,
                MJS.m4x4inverse(mat(-1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
        Object just = MJS.m4x4inverse(M);
        t.ok("inverse: Just (tag 0) of a Mat4", just instanceof Custom c && c.tag() == 0 && c.arity() == 1
                && c.get(0) instanceof ElmTensor);
        double nan = Double.NaN;
        Object j2 = MJS.m4x4inverse(mat(nan, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1));
        t.ok("inverse with a NaN determinant: Just of NaNs", j2 instanceof Custom c2 && c2.tag() == 0
                && Double.isNaN(data(c2.get(0))[5]));
    }

    static void formulas(KT t) {
        bits(t, "m4x4inverse (the FMA canary)", new long[] {0x3ffc3a246e0ed6c1L, 0xbff7e4aade6bac2aL, 0x3ff4e60ff88f749bL, 0xbfe2a64cc82463b9L, 0xbfff6944454d3f33L, 0x400519d0fa094258L, 0xbffb444fa70c457eL, 0x3fec33ac4ddf9d0cL, 0x3ff50ce0b9aacee9L, 0xbff742efb9cf0938L, 0x3ff852a5018e815dL, 0xbfe2b4db108ea597L, 0xc023b058f3ba895dL, 0x4027d889a2131ff0L, 0xc02127ce593c2f28L, 0x4014a76440c5f576L},
                data(((Custom) MJS.m4x4inverse(M)).get(0)));
        bits(t, "m4x4mul", new long[] {0x3ff883126e978d50L, 0x3fc4ccccccccccceL, 0xbfd15810624dd2f2L, 0x3fbd4fdf3b645a1dL, 0x3ff970a3d70a3d70L, 0x3fff999999999999L, 0xbff63d70a3d70a3dL, 0xbfd428f5c28f5c29L, 0x3fe147ae147ae148L, 0x3ff9999999999999L, 0x4005e147ae147ae1L, 0x3fb8f5c28f5c28f7L, 0xc0148a3d70a3d709L, 0xbfff333333333334L, 0x4025f5c28f5c28f6L, 0x3ff30a3d70a3d70aL}, data(MJS.m4x4mul(M, N)));
        bits(t, "m4x4makeLookAt", new long[] {0x3febfbdd00c47549L, 0x3fd899550d7f899eL, 0x3fd2ef324b8cd552L, 0x0000000000000000L, 0xbfc0662d8e3691ceL, 0x3fe8aecc94ac24ceL, 0xbfe3f2de21e2179cL, 0x0000000000000000L, 0xbfddf0903c00fc1aL, 0x3fe03b6c5f65a626L, 0x3fe72928f3456982L, 0x0000000000000000L, 0xbfc1ad8f0d8f6028L, 0xbfdb46cc4b73f738L, 0xc0106ecf2fa3e7dbL, 0x3ff0000000000000L}, data(MJS.m4x4makeLookAt(A3, B3, C3)));
        bits(t, "v3mul4x4", new long[] {0x3fd813429bafbfcdL, 0xc009db15aaef25b8L, 0x4005d1745d1745d1L}, data(MJS.v3mul4x4(M, A3)));
        bits(t, "v3cross", new long[] {0xbff8333333333334L, 0x3fe8666666666666L, 0x3ff4666666666666L}, data(MJS.v3cross(A3, B3)));
        bits(t, "v4toRecord", new long[] {0x3fc999999999999aL, 0x3ff8000000000000L, 0xc002000000000000L, 0x4009000000000000L}, slots(MJS.v4toRecord(A4)));
        bits(t, "m4x4toRecord", new long[] {0x4000000000000000L, 0x3fe6666666666666L, 0xbfe3333333333333L, 0x3ff3333333333333L, 0x3fd3333333333333L, 0x3ffe666666666666L, 0x3fd0000000000000L, 0xc00b333333333333L, 0xbff199999999999aL, 0x3fd999999999999aL, 0x4002666666666666L, 0x3fe999999999999aL, 0x3fa999999999999aL, 0xbfc999999999999aL, 0x3fc3333333333333L, 0x3ff0000000000000L}, slots(MJS.m4x4toRecord(M)));
        bits(t, "m4x4inverseOrthonormal", new long[] {0x4000000000000000L, 0x3fe6666666666666L, 0xbfe3333333333333L, 0x0000000000000000L, 0x3fd3333333333333L, 0x3ffe666666666666L, 0x3fd0000000000000L, 0x0000000000000000L, 0xbff199999999999aL, 0x3fd999999999999aL, 0x4002666666666666L, 0x0000000000000000L, 0xbfdffffffffffffcL, 0x4015333333333333L, 0xbfd147ae147ae148L, 0x3ff0000000000000L}, data(MJS.m4x4inverseOrthonormal(M)));
        bits(t, "m4x4makeFrustum", new long[] {0x3fdaaaaaaaaaaaaaL, 0x0000000000000000L, 0x0000000000000000L, 0x0000000000000000L, 0x0000000000000000L, 0x3fe4000000000000L, 0x0000000000000000L, 0x0000000000000000L, 0x3fb5555555555553L, 0x3fc0000000000001L, 0xbff029100a440291L, 0xbff0000000000000L, 0x0000000000000000L, 0x0000000000000000L, 0xbff0148805220149L, 0x0000000000000000L},
                data(MJS.m4x4makeFrustum(-1.1, 1.3, -0.7, 0.9, 0.5, 100.25)));
        bits(t, "v3direction", new long[] {0x3fd2ef324b8cd552L, 0xbfe3f2de21e2179cL, 0x3fe72928f3456982L}, data(MJS.v3direction(A3, B3)));
        bits(t, "v4length", new long[] {0x40108cb40cebcaf3L}, new double[] {MJS.v4length(A4)});
    }
}
