import java.util.Arrays;

/** Variants of equality and compare of short flat ASCII strings (candidate a's layout). */
final class EqVar {
    private EqVar() {}

    static boolean eqRange(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (!(x instanceof SA a) || !(y instanceof SA b)) {
            return false;
        }
        int sh = a.coder;
        return a.len == b.len && a.coder == b.coder
                && Arrays.equals(a.v, a.off << sh, (a.off + a.len) << sh, b.v, b.off << sh, (b.off + b.len) << sh);
    }

    /** Whole-array fast path when neither is a slice (Arrays.equals(byte[],byte[]) is an intrinsic). */
    static boolean eqWhole(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (!(x instanceof SA a) || !(y instanceof SA b)) {
            return false;
        }
        if (a.len != b.len || a.coder != b.coder) {
            return false;
        }
        if (a.off == 0 && b.off == 0 && a.v.length == (a.len << a.coder) && b.v.length == (b.len << b.coder)) {
            return Arrays.equals(a.v, b.v);
        }
        int sh = a.coder;
        return Arrays.equals(a.v, a.off << sh, (a.off + a.len) << sh, b.v, b.off << sh, (b.off + b.len) << sh);
    }

    static boolean eqLoop(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (!(x instanceof SA a) || !(y instanceof SA b)) {
            return false;
        }
        if (a.len != b.len || a.coder != b.coder) {
            return false;
        }
        int n = a.len << a.coder;
        byte[] p = a.v;
        byte[] q = b.v;
        int i0 = a.off << a.coder;
        int j0 = b.off << b.coder;
        for (int i = 0; i < n; i++) {
            if (p[i0 + i] != q[j0 + i]) {
                return false;
            }
        }
        return true;
    }

    static boolean eqJava(Object x, Object y) {
        return x.equals(y);
    }

    static long cmpWhole(Object x, Object y) {
        SA a = (SA) x;
        SA b = (SA) y;
        if (a.off == 0 && b.off == 0 && a.coder == 0 && b.coder == 0 && a.v.length == a.len && b.v.length == b.len) {
            return Arrays.compareUnsigned(a.v, b.v);
        }
        return KA.cmp(x, y);
    }

    interface Eq {
        boolean eq(Object a, Object b);
    }

    public static void main(String[] args) {
        String[] k1 = H.keys(1024, 20);
        String[] k2 = H.keys(1024, 20);
        String[] k3 = new String[1024];
        for (int i = 0; i < 1024; i++) {
            k3[i] = k2[i].substring(0, 19) + (char) (k2[i].charAt(19) + 1);
        }
        Object[] a = new Object[1024];
        Object[] b = new Object[1024];
        Object[] c = new Object[1024];
        for (int i = 0; i < 1024; i++) {
            a[i] = KA.ascii(k1[i]);
            b[i] = KA.ascii(k2[i]);
            c[i] = KA.ascii(k3[i]);
        }
        int reps = 200;
        long ops = 1024L * reps;
        String which = args.length > 0 ? args[0] : "range";
        switch (which) {
            case "range" -> H.measure("EQ\teq20 Arrays.equals(range)", ops, 20, 15, () -> loop(a, b, reps, EqVar::eqRange));
            case "whole" -> H.measure("EQ\teq20 whole-array fast path", ops, 20, 15, () -> loop(a, b, reps, EqVar::eqWhole));
            case "loop" -> H.measure("EQ\teq20 byte loop", ops, 20, 15, () -> loop(a, b, reps, EqVar::eqLoop));
            case "java" -> H.measure("EQ\teq20 java.lang.String.equals", ops, 20, 15, () -> loop(k1, k2, reps, EqVar::eqJava));
            case "cmpwhole" -> H.measure("EQ\tcmp20 Arrays.compareUnsigned whole", ops, 20, 15, () -> {
                long r = 0;
                for (int k = 0; k < reps; k++) {
                    for (int i = 0; i < 1024; i++) {
                        r += cmpWhole(b[i], c[i]);
                    }
                }
                return r;
            });
            default -> throw new IllegalArgumentException(which);
        }
    }

    static long loop(Object[] a, Object[] b, int reps, Eq e) {
        long r = 0;
        for (int k = 0; k < reps; k++) {
            for (int i = 0; i < a.length; i++) {
                if (e.eq(a[i], b[i])) {
                    r++;
                }
            }
        }
        return r;
    }
}
