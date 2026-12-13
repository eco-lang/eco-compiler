import java.util.Arrays;

/** B5: building a long ASCII string by many 10-byte appends: copying vs ropes with thresholds. */
final class Rope {
    private Rope() {}

    static final class F {
        final byte[] v;
        final int len;

        F(byte[] v, int len) {
            this.v = v;
            this.len = len;
        }
    }

    static final class N {
        final Object l;
        final Object r;
        final int len;
        F flat;

        N(Object l, Object r, int len) {
            this.l = l;
            this.r = r;
            this.len = len;
        }
    }

    static int len(Object o) {
        return o instanceof F f ? f.len : ((N) o).len;
    }

    static F concatFlat(F a, F b) {
        byte[] v = Arrays.copyOf(a.v, a.len + b.len);
        System.arraycopy(b.v, 0, v, a.len, b.len);
        return new F(v, a.len + b.len);
    }

    /** Copy every time. */
    static Object appendCopy(Object a, F b) {
        return concatFlat((F) a, b);
    }

    /**
     * Rope append: copy when the total is at most {@code t}; else, when {@code a} is a rope whose right
     * child is flat and that child plus {@code b} is at most {@code m}, merge into a new right leaf
     * (StringOps.hpp appendRope, kRopeLeafMergeMax); else a new node.
     */
    static Object appendRope(Object a, F b, int t, int m) {
        int al = len(a);
        if (al + b.len <= t && a instanceof F fa) {
            return concatFlat(fa, b);
        }
        if (a instanceof N n && n.r instanceof F rf && rf.len + b.len <= m) {
            return new N(n.l, concatFlat(rf, b), al + b.len);
        }
        if (a instanceof F fa && fa.len + b.len <= m) {
            return concatFlat(fa, b);
        }
        return new N(a, b, al + b.len);
    }

    static F flatten(Object o) {
        if (o instanceof F f) {
            return f;
        }
        N root = (N) o;
        if (root.flat != null) {
            return root.flat;
        }
        byte[] out = new byte[root.len];
        int pos = 0;
        java.util.ArrayDeque<Object> st = new java.util.ArrayDeque<>();
        st.push(root);
        while (!st.isEmpty()) {
            Object x = st.pop();
            if (x instanceof N n) {
                if (n.flat != null) {
                    System.arraycopy(n.flat.v, 0, out, pos, n.len);
                    pos += n.len;
                } else {
                    st.push(n.r);
                    st.push(n.l);
                }
            } else {
                F f = (F) x;
                System.arraycopy(f.v, 0, out, pos, f.len);
                pos += f.len;
            }
        }
        root.flat = new F(out, root.len);
        return root.flat;
    }

    public static void main(String[] args) {
        F[] pieces = new F[64];
        byte[] src = H.text(64 * 10);
        for (int i = 0; i < 64; i++) {
            pieces[i] = new F(Arrays.copyOfRange(src, i * 10, i * 10 + 10), 10);
        }
        for (int total : new int[] {65_536, 262_144}) {
            int appends = total / 10;
            H.measure("B5\tcopy-every-append build+read\t" + total, appends, 2, 5, () -> {
                Object s = pieces[0];
                for (int i = 1; i < appends; i++) {
                    s = appendCopy(s, pieces[i & 63]);
                }
                return flatten(s).v[total / 2];
            });
        }
        int total = 1 << 20;
        int appends = total / 10;
        H.measure("B5\tStringBuilder-like (mutable, reference)\t" + total, appends, 10, 15, () -> {
            java.io.ByteArrayOutputStream sb = new java.io.ByteArrayOutputStream();
            for (int i = 0; i < appends; i++) {
                sb.write(pieces[i & 63].v, 0, 10);
            }
            return sb.toByteArray()[total / 2];
        });
        int[][] cfgs = args.length > 0 ? new int[][] {{Integer.parseInt(args[0]), Integer.parseInt(args[1])}}
                : new int[][] {{0, 0}, {64, 0}, {256, 0}, {1024, 0}, {4096, 0}, {0, 1024}, {128, 1024}, {0, 4096}, {0, 16384}};
        for (int[] c : cfgs) {
            int t = c[0];
            int m = c[1];
            H.measure("B5\trope T=" + t + " M=" + m + " build only\t" + total, appends, 10, 15, () -> {
                Object s = pieces[0];
                for (int i = 1; i < appends; i++) {
                    s = appendRope(s, pieces[i & 63], t, m);
                }
                return len(s);
            });
            H.measure("B5\trope T=" + t + " M=" + m + " build+flatten\t" + total, appends, 10, 15, () -> {
                Object s = pieces[0];
                for (int i = 1; i < appends; i++) {
                    s = appendRope(s, pieces[i & 63], t, m);
                }
                return flatten(s).v[total / 2];
            });
        }
    }
}
