/**
 * Candidate (a) again, with the kernels written so that the fast path never merges a flattened rope into
 * the flat value: {@code if (s instanceof SA a) { fast } else return same(flatten(s))} (an EA-friendly
 * shape). Everything else delegates to KA.
 */
final class KD {
    private KD() {}

    static long length(Object s) {
        return KA.length(s);
    }

    static int unitAt(Object s, int i) {
        if (s instanceof SA a) {
            return a.unit(i);
        }
        return unitAtSlow(s, i);
    }

    private static int unitAtSlow(Object s, int i) {
        return KA.flatten((RA) s).unit(i);
    }

    static Object dropLeft(long n, Object s) {
        if (s instanceof SA a) {
            if (n <= 0) {
                return s;
            }
            if (n >= a.len) {
                return E.I;
            }
            return KA.slice(a, (int) n, a.len - (int) n);
        }
        return dropLeftSlow(n, s);
    }

    private static Object dropLeftSlow(long n, Object s) {
        return s == E.I ? s : dropLeft(n, KA.flatten((RA) s));
    }

    static Object uncons(Object s) {
        if (s instanceof SA a) {
            int c = a.unit(0);
            int k = 1;
            if (U.hi(c) && a.len > 1) {
                int d = a.unit(1);
                if (U.lo(d)) {
                    c = Character.toCodePoint((char) c, (char) d);
                    k = 2;
                }
            }
            return new Just(new TupCO(c, KA.slice(a, k, a.len - k)));
        }
        return unconsSlow(s);
    }

    private static Object unconsSlow(Object s) {
        return s == E.I ? E.I : uncons(KA.flatten((RA) s));
    }

    static boolean eq(Object x, Object y) {
        return KA.eq(x, y);
    }

    static long cmp(Object x, Object y) {
        return KA.cmp(x, y);
    }

    static long fnv(long seed, Object s) {
        return KA.fnv(seed, s);
    }

    static int crc(Object s) {
        return KA.crc(s);
    }

    static Object append(Object x, Object y) {
        return KA.append(x, y);
    }

    static Object ascii(String s) {
        return KA.ascii(s);
    }

    static Object utf16(String s) {
        return KA.utf16(s);
    }

    static Object rope(Object l, Object r) {
        return KA.rope(l, r);
    }
}
