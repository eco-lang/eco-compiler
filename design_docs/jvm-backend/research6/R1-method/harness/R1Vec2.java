package eco.runtime;

import jdk.incubator.vector.ByteVector;
import jdk.incubator.vector.ShortVector;
import jdk.incubator.vector.VectorOperators;
import jdk.incubator.vector.VectorSpecies;

/**
 * Native's structure (StringOps.cpp scanBody): a scan kernel that only tests 64-position blocks and returns
 * the first block with a first+last candidate; the caller walks that block scalar and calls the kernel again.
 */
public final class R1Vec2 {
    private R1Vec2() {}

    static final VectorSpecies<Byte> B = ByteVector.SPECIES_256;
    static final VectorSpecies<Short> S = ShortVector.SPECIES_256;

    /** The first base k in [i, ..) stepping 64 with k + 63 <= end where a candidate may lie, or the first untested base. */
    static int scanB(byte[] b, int i, int end, int off, byte f, byte l) {
        ByteVector vf = ByteVector.broadcast(B, f), vl = ByteVector.broadcast(B, l);
        for (; i + 63 <= end; i += 64) {
            var m = ByteVector.fromArray(B, b, i).compare(VectorOperators.EQ, vf)
                    .and(ByteVector.fromArray(B, b, i + off).compare(VectorOperators.EQ, vl))
                    .or(ByteVector.fromArray(B, b, i + 32).compare(VectorOperators.EQ, vf)
                            .and(ByteVector.fromArray(B, b, i + 32 + off).compare(VectorOperators.EQ, vl)));
            if (m.anyTrue()) return i;
        }
        return i;
    }

    static int scanB1(byte[] b, int i, int end, byte f) {
        ByteVector vf = ByteVector.broadcast(B, f);
        for (; i + 63 <= end; i += 64) {
            var m = ByteVector.fromArray(B, b, i).compare(VectorOperators.EQ, vf)
                    .or(ByteVector.fromArray(B, b, i + 32).compare(VectorOperators.EQ, vf));
            if (m.anyTrue()) return i;
        }
        return i;
    }

    static int scanW(char[] w, int i, int end, int off, short f, short l) {
        ShortVector vf = ShortVector.broadcast(S, f), vl = ShortVector.broadcast(S, l);
        for (; i + 63 <= end; i += 64) {
            var m0 = ShortVector.fromCharArray(S, w, i).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + off).compare(VectorOperators.EQ, vl));
            var m1 = ShortVector.fromCharArray(S, w, i + 16).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + 16 + off).compare(VectorOperators.EQ, vl));
            var m2 = ShortVector.fromCharArray(S, w, i + 32).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + 32 + off).compare(VectorOperators.EQ, vl));
            var m3 = ShortVector.fromCharArray(S, w, i + 48).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + 48 + off).compare(VectorOperators.EQ, vl));
            if (m0.or(m1).or(m2).or(m3).anyTrue()) return i;
        }
        return i;
    }

    public static int bytes(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        int o = h.off, i = o + from, end = o + n - m;
        while (true) {
            i = m == 1 ? scanB1(b, i, end, (byte) f) : scanB(b, i, end, off, (byte) f, (byte) l);
            int e = Math.min(i + 64, end + 1);
            for (; i < e; i++) {
                if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
            }
            if (i > end) return -1;
        }
    }

    public static int chars(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        char[] w = h.w;
        int o = h.off, i = o + from, end = o + n - m;
        while (true) {
            i = scanW(w, i, end, off, (short) f, (short) l);
            int e = Math.min(i + 64, end + 1);
            for (; i < e; i++) {
                if (w[i] == f && w[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
            }
            if (i > end) return -1;
        }
    }
}
