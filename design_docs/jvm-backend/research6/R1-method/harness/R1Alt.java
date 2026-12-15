package eco.runtime;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** Prototype search kernels (byte form haystack unless noted); each returns the position or -1. */
public final class R1Alt {
    private R1Alt() {}

    // ---------- 1. first+last filter, branch-free int-lane min reduction (C2 auto-vectorised) ----------
    static final int BLK = 256;

    public static int fl(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        int o = h.off, i = o + from, end = o + n - m;
        while (end - i >= BLK - 1) {
            if (noPair(b, i, off, BLK, f, l)) {
                i += BLK;
                continue;
            }
            for (int e = i + BLK; i < e; i++) {
                if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
            }
        }
        for (; i <= end; i++) {
            if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }

    static boolean noPair(byte[] b, int i, int off, int n, int f, int l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, (b[k] ^ f) | (b[k + off] ^ l));
        }
        return acc != 0;
    }

    // ---------- 2. mask store (byte lanes) + Arrays.mismatch (intrinsic) to find the first candidate ----------
    static final int CH = 1024;
    static final byte[] ZERO = new byte[CH];
    static final ThreadLocal<byte[]> TMP = ThreadLocal.withInitial(() -> new byte[CH]);

    public static int mask(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        byte[] t = TMP.get();
        int o = h.off, i = o + from, end = o + n - m;
        byte bf = (byte) f, bl = (byte) l;
        while (i <= end) {
            int c = Math.min(CH, end + 1 - i);
            for (int k = 0; k < c; k++) {
                t[k] = (byte) ((b[i + k] == bf ? 1 : 0) & (b[i + k + off] == bl ? 1 : 0));
            }
            int s = 0;
            while (s < c) {
                int d = Arrays.mismatch(t, s, c, ZERO, s, c);
                if (d < 0) break;
                int p = i + s + d;
                if (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2)) return p - o;
                s += d + 1;
            }
            i += c;
        }
        return -1;
    }

    // ---------- 3. SWAR, 8 positions per step, first+last, longs read by ByteBuffer or VarHandle ----------
    static final long ONES = 0x0101010101010101L, HIGHS = 0x8080808080808080L;
    static final VarHandle LONGS = MethodHandles.byteArrayViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);

    public static int swarVH(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        int o = h.off, i = o + from, end = o + n - m;
        long F = ONES * f, L = ONES * l;
        for (; i + 7 <= end; i += 8) {
            long z = ((long) LONGS.get(b, i) ^ F) | ((long) LONGS.get(b, i + off) ^ L);
            long hit = (z - ONES) & ~z & HIGHS;
            while (hit != 0) {
                int p = i + (Long.numberOfTrailingZeros(hit) >>> 3);
                if (b[p] == f && b[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) return p - o;
                hit &= hit - 1;
            }
        }
        for (; i <= end; i++) {
            if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }

    public static int swarBB(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return -1;
        byte[] b = h.a;
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        int o = h.off, i = o + from, end = o + n - m;
        long F = ONES * f, L = ONES * l;
        for (; i + 7 <= end; i += 8) {
            long z = (bb.getLong(i) ^ F) | (bb.getLong(i + off) ^ L);
            long hit = (z - ONES) & ~z & HIGHS;
            while (hit != 0) {
                int p = i + (Long.numberOfTrailingZeros(hit) >>> 3);
                if (b[p] == f && b[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) return p - o;
                hit &= hit - 1;
            }
        }
        for (; i <= end; i++) {
            if (b[i] == f && b[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }

    // ---------- 4. the JDK's String.indexOf on a Latin-1 java.lang.String copy ----------
    public static String latin1(EStr h) {
        return h.a != null ? new String(h.a, h.off, h.len, StandardCharsets.ISO_8859_1) : new String(h.w, h.off, h.len);
    }

    public static String needleStr(EStr nd) {
        return latin1(nd);
    }

    // ---------- char form: first+last int-lane min (short reads) ----------
    public static int flChars(EStr h, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        char[] w = h.w;
        int o = h.off, i = o + from, end = o + n - m;
        short sf = (short) f, sl = (short) l;
        while (end - i >= BLK - 1) {
            if (noPairC(w, i, off, BLK, sf, sl)) {
                i += BLK;
                continue;
            }
            for (int e = i + BLK; i < e; i++) {
                if (w[i] == f && w[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
            }
        }
        for (; i <= end; i++) {
            if (w[i] == f && w[i + off] == l && (m <= 2 || EStrs.regionEq(h, i - o + 1, nd, 1, m - 2))) return i - o;
        }
        return -1;
    }

    static boolean noPairC(char[] w, int i, int off, int n, short f, short l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, Math.abs(((short) w[k] ^ f) | ((short) w[k + off] ^ l)));
        }
        return acc != 0;
    }
}
