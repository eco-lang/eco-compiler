package eco.runtime;

import jdk.incubator.vector.ByteVector;
import jdk.incubator.vector.ShortVector;
import jdk.incubator.vector.VectorOperators;
import jdk.incubator.vector.VectorSpecies;

/** The native first+last filter written with the Vector API (incubator). */
public final class R1Vec {
    private R1Vec() {}

    static final VectorSpecies<Byte> B = ByteVector.SPECIES_256;
    static final VectorSpecies<Short> S = ShortVector.SPECIES_256;

    public static int bytes(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        int o = h.off, i = o + from, end = o + n - m;
        ByteVector vf = ByteVector.broadcast(B, (byte) f), vl = ByteVector.broadcast(B, (byte) l);
        int W = B.length();
        // a vector load at i + off + W - 1 <= end + off = o + n - 1 stays in the run
        for (; i + 2 * W - 1 <= end; i += 2 * W) {
            var m0 = ByteVector.fromArray(B, b, i).compare(VectorOperators.EQ, vf)
                    .and(ByteVector.fromArray(B, b, i + off).compare(VectorOperators.EQ, vl));
            var m1 = ByteVector.fromArray(B, b, i + W).compare(VectorOperators.EQ, vf)
                    .and(ByteVector.fromArray(B, b, i + W + off).compare(VectorOperators.EQ, vl));
            if (!m0.or(m1).anyTrue()) continue;
            long bits = m0.toLong() | (m1.toLong() << W);
            while (bits != 0) {
                int p = i + Long.numberOfTrailingZeros(bits);
                if (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2)) return p - o;
                bits &= bits - 1;
            }
        }
        for (; i + W - 1 <= end; i += W) {
            long bits = ByteVector.fromArray(B, b, i).compare(VectorOperators.EQ, vf)
                    .and(ByteVector.fromArray(B, b, i + off).compare(VectorOperators.EQ, vl)).toLong();
            while (bits != 0) {
                int p = i + Long.numberOfTrailingZeros(bits);
                if (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2)) return p - o;
                bits &= bits - 1;
            }
        }
        for (; i <= end; i++) {
            if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }

    public static int chars(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        char[] w = h.w;
        int o = h.off, i = o + from, end = o + n - m;
        ShortVector vf = ShortVector.broadcast(S, (short) f), vl = ShortVector.broadcast(S, (short) l);
        int W = S.length();
        for (; i + 2 * W - 1 <= end; i += 2 * W) {
            var m0 = ShortVector.fromCharArray(S, w, i).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + off).compare(VectorOperators.EQ, vl));
            var m1 = ShortVector.fromCharArray(S, w, i + W).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + W + off).compare(VectorOperators.EQ, vl));
            if (!m0.or(m1).anyTrue()) continue;
            long bits = m0.toLong() | (m1.toLong() << W);
            while (bits != 0) {
                int p = i + Long.numberOfTrailingZeros(bits);
                if (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2)) return p - o;
                bits &= bits - 1;
            }
        }
        for (; i + W - 1 <= end; i += W) {
            long bits = ShortVector.fromCharArray(S, w, i).compare(VectorOperators.EQ, vf)
                    .and(ShortVector.fromCharArray(S, w, i + off).compare(VectorOperators.EQ, vl)).toLong();
            while (bits != 0) {
                int p = i + Long.numberOfTrailingZeros(bits);
                if (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2)) return p - o;
                bits &= bits - 1;
            }
        }
        for (; i <= end; i++) {
            if (w[i] == f && w[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }
}
