import java.util.Arrays;
import java.util.zip.CRC32C;

/**
 * Candidate (b): sealed abstract class with subclasses BA (ASCII bytes, may be a slice), BU (UTF-16LE
 * bytes, may be a slice), BR (rope, lazily flattened). Kernels call virtual methods.
 */
abstract sealed class SB permits BA, BU, BR {
    abstract int length();

    abstract int unit(int i);

    /** A flat (BA or BU) form. */
    abstract SB flat();

    abstract Object slice(int from, int n);

    abstract long fnv(long h);

    abstract boolean eqFlat(SB o);
}

final class BA extends SB {
    final byte[] v;
    final int off;
    final int len;

    BA(byte[] v, int off, int len) {
        this.v = v;
        this.off = off;
        this.len = len;
    }

    @Override
    int length() {
        return len;
    }

    @Override
    int unit(int i) {
        return v[off + i] & 0xff;
    }

    @Override
    SB flat() {
        return this;
    }

    @Override
    Object slice(int from, int n) {
        if (n <= 0) {
            return E.I;
        }
        if (n <= KA.TINY) {
            return new BA(Arrays.copyOfRange(v, off + from, off + from + n), 0, n);
        }
        return new BA(v, off + from, n);
    }

    @Override
    long fnv(long h) {
        for (int i = off, e = off + len; i < e; i++) {
            h ^= v[i] & 0xff;
            h *= U.FNV_PRIME;
        }
        return h;
    }

    @Override
    boolean eqFlat(SB o) {
        if (o instanceof BA b) {
            return len == b.len && Arrays.equals(v, off, off + len, b.v, b.off, b.off + b.len);
        }
        return KB.eqSlow(this, o);
    }
}

final class BU extends SB {
    final byte[] v;
    final int off;
    final int len;

    BU(byte[] v, int off, int len) {
        this.v = v;
        this.off = off;
        this.len = len;
    }

    @Override
    int length() {
        return len;
    }

    @Override
    int unit(int i) {
        int j = (off + i) << 1;
        return (v[j] & 0xff) | ((v[j + 1] & 0xff) << 8);
    }

    @Override
    SB flat() {
        return this;
    }

    @Override
    Object slice(int from, int n) {
        if (n <= 0) {
            return E.I;
        }
        if (n <= KA.TINY) {
            return new BU(Arrays.copyOfRange(v, (off + from) << 1, (off + from + n) << 1), 0, n);
        }
        return new BU(v, off + from, n);
    }

    @Override
    long fnv(long h) {
        for (int i = 0; i < len; i++) {
            h ^= unit(i);
            h *= U.FNV_PRIME;
        }
        return h;
    }

    @Override
    boolean eqFlat(SB o) {
        if (o instanceof BU b) {
            return len == b.len && Arrays.equals(v, off << 1, (off + len) << 1, b.v, b.off << 1, (b.off + b.len) << 1);
        }
        return KB.eqSlow(this, o);
    }
}

final class BR extends SB {
    final Object l;
    final Object r;
    final int len;
    SB f;

    BR(Object l, Object r, int len) {
        this.l = l;
        this.r = r;
        this.len = len;
    }

    @Override
    int length() {
        return len;
    }

    @Override
    int unit(int i) {
        return flat().unit(i);
    }

    @Override
    SB flat() {
        SB x = f;
        if (x == null) {
            x = KB.flatten(this);
            f = x;
        }
        return x;
    }

    @Override
    Object slice(int from, int n) {
        return flat().slice(from, n);
    }

    @Override
    long fnv(long h) {
        return flat().fnv(h);
    }

    @Override
    boolean eqFlat(SB o) {
        return flat().eqFlat(o);
    }
}

final class KB {
    private KB() {}

    static SB flatten(BR r) {
        boolean wide = false;
        java.util.ArrayDeque<Object> st = new java.util.ArrayDeque<>();
        st.push(r);
        while (!st.isEmpty()) {
            Object o = st.pop();
            if (o instanceof BR x) {
                st.push(x.r);
                st.push(x.l);
            } else {
                wide |= o instanceof BU;
            }
        }
        byte[] out = new byte[wide ? r.len << 1 : r.len];
        int pos = 0;
        st.push(r);
        while (!st.isEmpty()) {
            Object o = st.pop();
            if (o instanceof BR x) {
                st.push(x.r);
                st.push(x.l);
            } else {
                SB s = (SB) o;
                for (int i = 0; i < s.length(); i++) {
                    int u = s.unit(i);
                    if (wide) {
                        out[(pos + i) << 1] = (byte) u;
                        out[((pos + i) << 1) + 1] = (byte) (u >>> 8);
                    } else {
                        out[pos + i] = (byte) u;
                    }
                }
                pos += s.length();
            }
        }
        return wide ? new BU(out, 0, r.len) : new BA(out, 0, r.len);
    }

    static boolean eqSlow(SB a, SB b) {
        if (a.length() != b.length()) {
            return false;
        }
        for (int i = 0; i < a.length(); i++) {
            if (a.unit(i) != b.unit(i)) {
                return false;
            }
        }
        return true;
    }

    static long length(Object s) {
        return s == E.I ? 0 : ((SB) s).length();
    }

    static int unitAt(Object s, int i) {
        return ((SB) s).unit(i);
    }

    static Object dropLeft(long n, Object s) {
        if (s == E.I || n <= 0) {
            return s;
        }
        SB a = (SB) s;
        int len = a.length();
        if (n >= len) {
            return E.I;
        }
        return a.slice((int) n, len - (int) n);
    }

    static Object uncons(Object s) {
        if (s == E.I) {
            return E.I;
        }
        SB a = (SB) s;
        int c = a.unit(0);
        int k = 1;
        int len = a.length();
        if (U.hi(c) && len > 1) {
            int d = a.unit(1);
            if (U.lo(d)) {
                c = Character.toCodePoint((char) c, (char) d);
                k = 2;
            }
        }
        return new Just(new TupCO(c, a.slice(k, len - k)));
    }

    static boolean eq(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (x == E.I || y == E.I) {
            return false;
        }
        return ((SB) x).eqFlat(((SB) y).flat());
    }

    static long cmp(Object x, Object y) {
        if (x == E.I) {
            return y == E.I ? 0 : -1;
        }
        if (y == E.I) {
            return 1;
        }
        SB a = ((SB) x).flat();
        SB b = ((SB) y).flat();
        int n = Math.min(a.length(), b.length());
        if (a instanceof BA p && b instanceof BA q) {
            int m = Arrays.mismatch(p.v, p.off, p.off + n, q.v, q.off, q.off + n);
            if (m >= 0) {
                return (p.v[p.off + m] & 0xff) - (q.v[q.off + m] & 0xff);
            }
            return p.len - q.len;
        }
        for (int i = 0; i < n; i++) {
            int d = a.unit(i) - b.unit(i);
            if (d != 0) {
                return d;
            }
        }
        return a.length() - b.length();
    }

    static long fnv(long seed, Object s) {
        long h = U.FNV_OFF ^ seed;
        if (s == E.I) {
            return h;
        }
        return ((SB) s).fnv(h);
    }

    private static final ThreadLocal<byte[]> WIDE = ThreadLocal.withInitial(() -> new byte[8192]);

    static int crc(Object s) {
        SB a = ((SB) s).flat();
        CRC32C crc = new CRC32C();
        if (a instanceof BU u) {
            crc.update(u.v, u.off << 1, u.len << 1);
        } else {
            BA b = (BA) a;
            byte[] buf = WIDE.get();
            int i = 0;
            while (i < b.len) {
                int k = 0;
                while (i < b.len && k < buf.length) {
                    buf[k] = b.v[b.off + i++];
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
        SB a = ((SB) x).flat();
        SB b = ((SB) y).flat();
        if (a instanceof BA p && b instanceof BA q) {
            byte[] out = new byte[p.len + q.len];
            System.arraycopy(p.v, p.off, out, 0, p.len);
            System.arraycopy(q.v, q.off, out, p.len, q.len);
            return new BA(out, 0, p.len + q.len);
        }
        int n = a.length() + b.length();
        byte[] out = new byte[n << 1];
        for (int i = 0; i < a.length(); i++) {
            int u = a.unit(i);
            out[i << 1] = (byte) u;
            out[(i << 1) + 1] = (byte) (u >>> 8);
        }
        for (int i = 0; i < b.length(); i++) {
            int u = b.unit(i);
            out[(a.length() + i) << 1] = (byte) u;
            out[((a.length() + i) << 1) + 1] = (byte) (u >>> 8);
        }
        return new BU(out, 0, n);
    }

    static Object ascii(String s) {
        return new BA(s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 0, s.length());
    }

    static Object utf16(String s) {
        return new BU(s.getBytes(java.nio.charset.StandardCharsets.UTF_16LE), 0, s.length());
    }

    static Object rope(Object l, Object r) {
        return new BR(l, r, (int) (length(l) + length(r)));
    }
}
