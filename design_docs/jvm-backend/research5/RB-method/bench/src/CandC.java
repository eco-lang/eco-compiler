import java.util.Arrays;
import java.util.zip.CRC32C;

/**
 * Candidate (c): one final class with a kind tag covering every form: 0 ASCII bytes, 1 UTF-16LE bytes,
 * 2 rope (l, r set, v null until flattened in place). Kernels branch on the tag.
 */
final class SC {
    byte[] v;
    int off;
    final int len;
    byte kind;
    Object l;
    Object r;

    SC(byte[] v, int off, int len, byte kind) {
        this.v = v;
        this.off = off;
        this.len = len;
        this.kind = kind;
    }

    SC(Object l, Object r, int len) {
        this.l = l;
        this.r = r;
        this.len = len;
        this.kind = 2;
    }

    /** Flattens a rope in place (v and off first, then the kind). */
    SC flat() {
        if (kind == 2) {
            KC.flattenInPlace(this);
        }
        return this;
    }

    int unit(int i) {
        int k = kind;
        if (k == 2) {
            KC.flattenInPlace(this);
            k = kind;
        }
        int j = off + i;
        if (k == 0) {
            return v[j] & 0xff;
        }
        j <<= 1;
        return (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
    }
}

final class KC {
    private KC() {}

    static void flattenInPlace(SC r) {
        boolean wide = false;
        java.util.ArrayDeque<Object> st = new java.util.ArrayDeque<>();
        st.push(r);
        while (!st.isEmpty()) {
            SC o = (SC) st.pop();
            if (o.kind == 2) {
                st.push(o.r);
                st.push(o.l);
            } else {
                wide |= o.kind == 1;
            }
        }
        int sh = wide ? 1 : 0;
        byte[] out = new byte[r.len << sh];
        int pos = 0;
        st.push(r);
        while (!st.isEmpty()) {
            SC o = (SC) st.pop();
            if (o.kind == 2) {
                st.push(o.r);
                st.push(o.l);
            } else {
                if (!wide) {
                    System.arraycopy(o.v, o.off, out, pos, o.len);
                } else if (o.kind == 1) {
                    System.arraycopy(o.v, o.off << 1, out, pos << 1, o.len << 1);
                } else {
                    for (int i = 0; i < o.len; i++) {
                        out[(pos + i) << 1] = o.v[o.off + i];
                    }
                }
                pos += o.len;
            }
        }
        r.v = out;
        r.off = 0;
        r.l = null;
        r.r = null;
        r.kind = (byte) sh;
    }

    static long length(Object s) {
        return s == E.I ? 0 : ((SC) s).len;
    }

    static int unitAt(Object s, int i) {
        return ((SC) s).unit(i);
    }

    static Object slice(SC a, int from, int n) {
        if (n <= 0) {
            return E.I;
        }
        int sh = a.kind;
        if (n <= KA.TINY) {
            return new SC(Arrays.copyOfRange(a.v, (a.off + from) << sh, (a.off + from + n) << sh), 0, n, a.kind);
        }
        return new SC(a.v, a.off + from, n, a.kind);
    }

    static Object dropLeft(long n, Object s) {
        if (s == E.I || n <= 0) {
            return s;
        }
        SC a = ((SC) s).flat();
        if (n >= a.len) {
            return E.I;
        }
        return slice(a, (int) n, a.len - (int) n);
    }

    static Object uncons(Object s) {
        if (s == E.I) {
            return E.I;
        }
        SC a = ((SC) s).flat();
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
        SC a = ((SC) x).flat();
        SC b = ((SC) y).flat();
        if (a.len != b.len) {
            return false;
        }
        if (a.kind == b.kind) {
            int sh = a.kind;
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
        SC a = ((SC) x).flat();
        SC b = ((SC) y).flat();
        int n = Math.min(a.len, b.len);
        if (a.kind == 0 && b.kind == 0) {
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

    static long fnv(long seed, Object s) {
        long h = U.FNV_OFF ^ seed;
        if (s == E.I) {
            return h;
        }
        SC a = ((SC) s).flat();
        if (a.kind == 0) {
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

    static int crc(Object s) {
        SC a = ((SC) s).flat();
        CRC32C crc = new CRC32C();
        if (a.kind == 1) {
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
        SC a = ((SC) x).flat();
        SC b = ((SC) y).flat();
        if (a.kind == 0 && b.kind == 0) {
            byte[] out = new byte[a.len + b.len];
            System.arraycopy(a.v, a.off, out, 0, a.len);
            System.arraycopy(b.v, b.off, out, a.len, b.len);
            return new SC(out, 0, a.len + b.len, (byte) 0);
        }
        int n = a.len + b.len;
        byte[] out = new byte[n << 1];
        for (int i = 0; i < a.len; i++) {
            int u = a.unit(i);
            out[i << 1] = (byte) u;
            out[(i << 1) + 1] = (byte) (u >>> 8);
        }
        for (int i = 0; i < b.len; i++) {
            int u = b.unit(i);
            out[(a.len + i) << 1] = (byte) u;
            out[((a.len + i) << 1) + 1] = (byte) (u >>> 8);
        }
        return new SC(out, 0, n, (byte) 1);
    }

    static Object ascii(String s) {
        return new SC(s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 0, s.length(), (byte) 0);
    }

    static Object utf16(String s) {
        return new SC(s.getBytes(java.nio.charset.StandardCharsets.UTF_16LE), 0, s.length(), (byte) 1);
    }

    static Object rope(Object l, Object r) {
        return new SC(l, r, (int) (length(l) + length(r)));
    }
}
