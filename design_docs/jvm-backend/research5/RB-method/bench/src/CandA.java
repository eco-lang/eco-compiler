import java.util.Arrays;
import java.util.zip.CRC32C;

/**
 * Candidate (a): one final flat class {@code byte[] v, int off, int len, byte coder} (coder 0: one byte
 * per unit, ASCII; 1: two bytes per unit, little-endian UTF-16). Slices share {@code v}. A rope is a
 * separate final class {@link RA}; kernels take Object and go through {@link KA#flat}.
 */
final class SA {
    final byte[] v;
    final int off; // in units
    final int len; // in units
    final byte coder;

    SA(byte[] v, int off, int len, byte coder) {
        this.v = v;
        this.off = off;
        this.len = len;
        this.coder = coder;
    }

    int unit(int i) {
        int j = off + i;
        if (coder == 0) {
            return v[j] & 0xff;
        }
        j <<= 1;
        return (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
    }
}

/** (a)'s rope: left, right, length; flattened once into {@code flat}. */
final class RA {
    final Object l;
    final Object r;
    final int len;
    SA flat;

    RA(Object l, Object r, int len) {
        this.l = l;
        this.r = r;
        this.len = len;
    }
}

final class KA {
    private KA() {}

    static final int TINY = 128;

    static SA flat(Object s) {
        if (s instanceof SA a) {
            return a;
        }
        return flatten((RA) s);
    }

    /** Iterative flatten (no recursion proportional to the depth). */
    static SA flatten(RA r) {
        SA f = r.flat;
        if (f != null) {
            return f;
        }
        boolean wide = false;
        java.util.ArrayDeque<Object> st = new java.util.ArrayDeque<>();
        st.push(r);
        while (!st.isEmpty()) {
            Object o = st.pop();
            if (o instanceof RA x) {
                if (x.flat != null) {
                    wide |= x.flat.coder != 0;
                } else {
                    st.push(x.r);
                    st.push(x.l);
                }
            } else {
                wide |= ((SA) o).coder != 0;
            }
        }
        int sh = wide ? 1 : 0;
        byte[] out = new byte[r.len << sh];
        int pos = 0;
        st.push(r);
        while (!st.isEmpty()) {
            Object o = st.pop();
            if (o instanceof RA x) {
                if (x.flat != null) {
                    pos = copyInto(x.flat, out, pos, wide);
                } else {
                    st.push(x.r);
                    st.push(x.l);
                }
            } else {
                pos = copyInto((SA) o, out, pos, wide);
            }
        }
        f = new SA(out, 0, r.len, (byte) sh);
        r.flat = f;
        return f;
    }

    static int copyInto(SA a, byte[] out, int pos, boolean wide) {
        if (!wide) {
            System.arraycopy(a.v, a.off, out, pos, a.len);
            return pos + a.len;
        }
        if (a.coder == 1) {
            System.arraycopy(a.v, a.off << 1, out, pos << 1, a.len << 1);
        } else {
            for (int i = 0; i < a.len; i++) {
                out[(pos + i) << 1] = a.v[a.off + i];
            }
        }
        return pos + a.len;
    }

    static long length(Object s) {
        if (s == E.I) {
            return 0;
        }
        return s instanceof SA a ? a.len : ((RA) s).len;
    }

    static int unitAt(Object s, int i) {
        return flat(s).unit(i);
    }

    static Object slice(SA a, int from, int n) {
        if (n <= 0) {
            return E.I;
        }
        if (n <= TINY) {
            int sh = a.coder;
            return new SA(Arrays.copyOfRange(a.v, (a.off + from) << sh, (a.off + from + n) << sh), 0, n, a.coder);
        }
        return new SA(a.v, a.off + from, n, a.coder);
    }

    static Object dropLeft(long n, Object s) {
        if (s == E.I || n <= 0) {
            return s;
        }
        SA a = flat(s);
        if (n >= a.len) {
            return E.I;
        }
        return slice(a, (int) n, a.len - (int) n);
    }

    static Object uncons(Object s) {
        if (s == E.I) {
            return E.I;
        }
        SA a = flat(s);
        int c = a.unit(0);
        int k = 1;
        if (U.hi(c) && a.len > 1) {
            int d = a.unit(1);
            if (U.lo(d)) {
                c = Character.toCodePoint((char) c, (char) d);
                k = 2;
            }
        }
        return new Just(new TupCO(c, slice(a, k, a.len - k)));
    }

    static boolean eq(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (x == E.I || y == E.I) {
            return false;
        }
        SA a = flat(x);
        SA b = flat(y);
        if (a.len != b.len) {
            return false;
        }
        if (a.coder == b.coder) {
            int sh = a.coder;
            return Arrays.equals(a.v, a.off << sh, (a.off + a.len) << sh, b.v, b.off << sh, (b.off + b.len) << sh);
        }
        for (int i = 0; i < a.len; i++) {
            if (a.unit(i) != b.unit(i)) {
                return false;
            }
        }
        return true;
    }

    static long cmp(Object x, Object y) {
        if (x == E.I) {
            return y == E.I ? 0 : -1;
        }
        if (y == E.I) {
            return 1;
        }
        SA a = flat(x);
        SA b = flat(y);
        int n = Math.min(a.len, b.len);
        if (a.coder == 0 && b.coder == 0) {
            int m = Arrays.mismatch(a.v, a.off, a.off + n, b.v, b.off, b.off + n);
            if (m >= 0) {
                return (a.v[a.off + m] & 0xff) - (b.v[b.off + m] & 0xff);
            }
            return a.len - b.len;
        }
        for (int i = 0; i < n; i++) {
            int d = a.unit(i) - b.unit(i);
            if (d != 0) {
                return d;
            }
        }
        return a.len - b.len;
    }

    /** {@code Hash.string64}: FNV-1a 64 over the UTF-16 units. */
    static long fnv(long seed, Object s) {
        long h = U.FNV_OFF ^ seed;
        if (s == E.I) {
            return h;
        }
        SA a = flat(s);
        if (a.coder == 0) {
            byte[] v = a.v;
            for (int i = a.off, e = a.off + a.len; i < e; i++) {
                h ^= v[i] & 0xff;
                h *= U.FNV_PRIME;
            }
            return h;
        }
        for (int i = 0; i < a.len; i++) {
            h ^= a.unit(i);
            h *= U.FNV_PRIME;
        }
        return h;
    }

    private static final ThreadLocal<byte[]> WIDE = ThreadLocal.withInitial(() -> new byte[8192]);

    /** {@code ValueHash.stringRaw}: CRC32C over the units as UTF-16LE bytes. */
    static int crc(Object s) {
        SA a = flat(s);
        CRC32C crc = new CRC32C();
        if (a.coder == 1) {
            crc.update(a.v, a.off << 1, a.len << 1);
        } else {
            byte[] buf = WIDE.get();
            int i = 0;
            while (i < a.len) {
                int k = 0;
                while (i < a.len && k < buf.length) {
                    buf[k] = a.v[a.off + i++];
                    buf[k + 1] = 0;
                    k += 2;
                }
                crc.update(buf, 0, k);
            }
        }
        return ~(int) crc.getValue();
    }

    static Object append(Object x, Object y) {
        if (x == E.I) {
            return y;
        }
        if (y == E.I) {
            return x;
        }
        SA a = flat(x);
        SA b = flat(y);
        if (a.coder == 0 && b.coder == 0) {
            byte[] out = new byte[a.len + b.len];
            System.arraycopy(a.v, a.off, out, 0, a.len);
            System.arraycopy(b.v, b.off, out, a.len, b.len);
            return new SA(out, 0, a.len + b.len, (byte) 0);
        }
        byte[] out = new byte[(a.len + b.len) << 1];
        copyInto(a, out, 0, true);
        copyInto(b, out, a.len, true);
        return new SA(out, 0, a.len + b.len, (byte) 1);
    }

    static Object ascii(String s) {
        return new SA(s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 0, s.length(), (byte) 0);
    }

    static Object utf16(String s) {
        return new SA(s.getBytes(java.nio.charset.StandardCharsets.UTF_16LE), 0, s.length(), (byte) 1);
    }

    static Object rope(Object l, Object r) {
        return new RA(l, r, (int) (length(l) + length(r)));
    }
}
