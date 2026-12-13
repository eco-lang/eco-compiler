import java.util.zip.CRC32C;

/** Baseline: today's representation (java.lang.String, Empty for ""), as Rt/String/Hash/ValueHash do it. */
final class KJ {
    private KJ() {}

    static String str(Object v) {
        return v == E.I ? "" : (String) v;
    }

    static Object out(String s) {
        return s.isEmpty() ? E.I : s;
    }

    static long length(Object s) {
        return s == E.I ? 0 : ((String) s).length();
    }

    static int unitAt(Object s, int i) {
        return str(s).charAt(i);
    }

    /** {@code String.slice}-style dropLeft: substring (copies). */
    static Object dropLeft(long n, Object s) {
        String x = str(s);
        if (n <= 0) {
            return s;
        }
        if (n >= x.length()) {
            return E.I;
        }
        return out(x.substring((int) n));
    }

    static Object uncons(Object s) {
        String x = str(s);
        if (x.isEmpty()) {
            return E.I;
        }
        int c = x.codePointAt(0);
        return new Just(new TupCO(c, out(x.substring(Character.charCount(c)))));
    }

    static boolean eq(Object a, Object b) {
        return str(a).equals(str(b));
    }

    static long cmp(Object a, Object b) {
        return str(a).compareTo(str(b));
    }

    static long fnv(long seed, Object str) {
        long h = U.FNV_OFF ^ seed;
        if (str == E.I) {
            return h;
        }
        String s = (String) str;
        for (int i = 0, n = s.length(); i < n; i++) {
            h ^= s.charAt(i);
            h *= U.FNV_PRIME;
        }
        return h;
    }

    /** ValueHash.stringRaw as it is today. */
    static int crc(Object str) {
        String s = (String) str;
        CRC32C crc = new CRC32C();
        int n = s.length();
        byte[] buf = new byte[Math.min(2 * n, 8192)];
        int i = 0;
        while (i < n) {
            int k = 0;
            while (i < n && k < buf.length) {
                char c = s.charAt(i++);
                buf[k++] = (byte) c;
                buf[k++] = (byte) (c >>> 8);
            }
            crc.update(buf, 0, k);
        }
        return ~(int) crc.getValue();
    }

    static Object append(Object a, Object b) {
        if (a == E.I) {
            return b;
        }
        if (b == E.I) {
            return a;
        }
        return ((String) a).concat((String) b);
    }

    static Object ascii(String s) {
        return s;
    }

    static Object utf16(String s) {
        return s;
    }

    static Object rope(Object l, Object r) {
        return append(l, r);
    }
}
