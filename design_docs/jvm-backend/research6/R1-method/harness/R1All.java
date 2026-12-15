package eco.runtime;

import java.util.Arrays;

/**
 * String.indexes as one pass (native forEachUnitMatch with a collecting callback, StringOps.cpp:1082),
 * with the current block filter of EStrs.searchBytes/searchChars, instead of one EStrs.indexOf call
 * (with its scalar head and its block size back at the minimum) per match.
 */
public final class R1All {
    private R1All() {}

    static final int MIN = 128, MAX = 1024, SUB = 64, SWITCH = 4;

    /** Positions of the non-overlapping matches, in out[0 .. return). */
    static int[] buf = new int[64];
    static int count;

    private static void add(int p) {
        if (count == buf.length) buf = Arrays.copyOf(buf, count * 2);
        buf[count++] = p;
    }

    public static Object indexes(EStr h, EStr nd) {
        count = 0;
        int m = nd.len;
        if (m <= h.len) {
            if (h.a != null) bytes(h, nd); else chars(h, nd);
        }
        Object list = Empty.INSTANCE;
        for (int k = count - 1; k >= 0; k--) list = Shapes.cons((long) buf[k], list);
        return list;
    }

    private static void bytes(EStr h, EStr nd) {
        int m = nd.len, f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) return;
        byte[] b = h.a;
        int o = h.off, i = o, end = o + h.len - m, next = o;
        int j = 0, u = f, miss = 0, blk = MIN;
        while (end - i >= MIN - 1) {
            if (end - i < blk - 1) blk = MIN;
            if (noUnit(b, i + j, blk, u)) {
                i += blk;
                blk = Math.min(blk << 1, MAX);
                continue;
            }
            boolean hit = false;
            for (int q = i, e = i + blk; q < e; q += SUB) {
                if (!noUnit(b, q + j, SUB, u)) {
                    for (int p = Math.max(q, next), pe = q + SUB; p < pe; p++) {
                        if (b[p] == f && b[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) {
                            add(p - o);
                            next = p + m;
                            p = next - 1;
                            hit = true;
                        }
                    }
                }
            }
            if (!hit && ++miss == SWITCH && j == 0) {
                j = off;
                u = l;
            }
            i += blk;
            blk = MIN;
        }
        for (int p = Math.max(i, next); p <= end; p++) {
            if (b[p] == f && b[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) {
                add(p - o);
                p += m - 1;
            }
        }
    }

    private static void chars(EStr h, EStr nd) {
        int m = nd.len, f = nd.unitAt(0), off = m - 1, l = nd.unitAt(off);
        char[] w = h.w;
        int o = h.off, i = o, end = o + h.len - m, next = o;
        int j = 0, u = f, miss = 0, blk = MIN;
        while (end - i >= MIN - 1) {
            if (end - i < blk - 1) blk = MIN;
            if (noUnit(w, i + j, blk, (short) u)) {
                i += blk;
                blk = Math.min(blk << 1, MAX);
                continue;
            }
            boolean hit = false;
            for (int q = i, e = i + blk; q < e; q += SUB) {
                if (!noUnit(w, q + j, SUB, (short) u)) {
                    for (int p = Math.max(q, next), pe = q + SUB; p < pe; p++) {
                        if (w[p] == f && w[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) {
                            add(p - o);
                            next = p + m;
                            p = next - 1;
                            hit = true;
                        }
                    }
                }
            }
            if (!hit && ++miss == SWITCH && j == 0) {
                j = off;
                u = l;
            }
            i += blk;
            blk = MIN;
        }
        for (int p = Math.max(i, next); p <= end; p++) {
            if (w[p] == f && w[p + off] == l && (m <= 2 || EStrs.regionEq(h, p - o + 1, nd, 1, m - 2))) {
                add(p - o);
                p += m - 1;
            }
        }
    }

    private static boolean noUnit(byte[] b, int i, int n, int u) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) acc = Math.min(acc, b[k] ^ u);
        return acc != 0;
    }

    private static boolean noUnit(char[] w, int i, int n, short u) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) acc = Math.min(acc, Math.abs((short) w[k] ^ u));
        return acc != 0;
    }
}
