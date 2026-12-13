package eco.runtime;

import java.util.Arrays;

/**
 * A growable buffer of UTF-16 units that builds an Elm String (H1; replaces {@code StringBuilder}
 * in kernels). It holds bytes until the first unit of 0x80 or more arrives, then widens to chars
 * once, so an all-ASCII result is in the byte form without a narrowing pass (native's builders
 * narrow the same way: {@code fromList}, {@code materializeString}, RA §1.4).
 *
 * <p>{@link #build} hands the buffer to the result and resets the builder to empty, so a builder
 * may be reused but a built String never sees a later write. Not thread-safe.
 */
public final class EStrBuilder {
    private byte[] b;
    private char[] c;
    private int n;

    /** An empty builder with room for 16 units. */
    public EStrBuilder() {
        this(16);
    }

    /** An empty builder with room for {@code capacity} units before it grows. */
    public EStrBuilder(int capacity) {
        b = new byte[Math.max(capacity, 1)];
    }

    /** The number of units appended so far. */
    public int length() {
        return n;
    }

    /** Whether nothing has been appended. */
    public boolean isEmpty() {
        return n == 0;
    }

    /** The unit at {@code i} ({@code 0 <= i < length()}). */
    public int unitAt(int i) {
        java.util.Objects.checkIndex(i, n);
        return b != null ? b[i] : c[i];
    }

    /** Drops the units from {@code len} on ({@code 0 <= len <= length()}); keeps the current form. */
    public void setLength(int len) {
        java.util.Objects.checkFromToIndex(0, len, n);
        n = len;
    }

    /** Appends one UTF-16 unit (the low 16 bits of {@code u}; a lone surrogate is kept). */
    public EStrBuilder appendUnit(int u) {
        u &= 0xFFFF;
        byte[] bb = b;
        if (bb != null && u < 0x80) {
            if (n == bb.length) {
                bb = b = Arrays.copyOf(bb, grow(n + 1));
            }
            bb[n++] = (byte) u;
            return this;
        }
        return appendWide(u);
    }

    private EStrBuilder appendWide(int u) {
        ensureWide(n + 1);
        c[n++] = (char) u;
        return this;
    }

    /**
     * Appends a Char ({@code encodeCodePoint}): one unit, or a surrogate pair above 0xFFFF; a value
     * outside 0..0x10FFFF appends U+FFFD (KERN_008).
     */
    public EStrBuilder appendCodePoint(int cp) {
        if (cp >= 0 && cp <= 0xFFFF) {
            return appendUnit(cp);
        }
        if (cp < 0 || cp > 0x10FFFF) {
            return appendUnit(0xFFFD);
        }
        ensureWide(n + 2);
        c[n++] = Character.highSurrogate(cp);
        c[n++] = Character.lowSurrogate(cp);
        return this;
    }

    /** Appends every unit of the Elm String {@code s} (Empty, {@link EStr} or {@link ERope}). */
    public EStrBuilder append(Object s) {
        if (s instanceof EStr e) {
            return appendRun(e, 0, e.len);
        }
        if (s != Empty.INSTANCE) {
            EStrs.Segments it = new EStrs.Segments(s);
            for (EStr e; (e = it.next()) != null;) {
                appendRun(e, 0, e.len);
            }
        }
        return this;
    }

    /** Appends units {@code [from, to)} of the Elm String {@code s}. */
    public EStrBuilder append(Object s, int from, int to) {
        java.util.Objects.checkFromToIndex(from, to, EStrs.length(s));
        if (from == to) {
            return this;
        }
        return appendRun(EStrs.flatOf(s), from, to);
    }

    /**
     * Appends Java text known to be ASCII (every char below 0x80; checked by an assertion): one
     * byte per char while the builder is in the byte form.
     */
    public EStrBuilder appendAscii(String s) {
        int k = s.length();
        if (b != null) {
            int need = n + k;
            if (need < 0) {
                throw new OutOfMemoryError("String too long");
            }
            if (need > b.length) {
                b = Arrays.copyOf(b, grow(need));
            }
            for (int i = 0; i < k; i++) {
                char ch = s.charAt(i);
                assert ch < 0x80 : "appendAscii: non-ASCII char";
                b[n + i] = (byte) ch;
            }
            n = need;
            return this;
        }
        return appendJava(s);
    }

    /** Appends the decimal digits of {@code v} (as {@code String.fromInt}: a leading '-' when negative). */
    public EStrBuilder appendLong(long v) {
        return appendAscii(Long.toString(v));
    }

    /** Appends the units of Java text {@code s}. */

    public EStrBuilder appendJava(CharSequence s) {
        for (int i = 0, len = s.length(); i < len; i++) {
            appendUnit(s.charAt(i));
        }
        return this;
    }

    private EStrBuilder appendRun(EStr e, int from, int to) {
        int k = to - from;
        int need = n + k;
        if (need < 0) {
            throw new OutOfMemoryError("String too long");
        }
        if (e.a != null) {
            if (b != null) {
                if (need > b.length) {
                    b = Arrays.copyOf(b, grow(need));
                }
                System.arraycopy(e.a, e.off + from, b, n, k);
            } else {
                ensureWide(need);
                byte[] a = e.a;
                for (int i = 0, o = e.off + from; i < k; i++) {
                    c[n + i] = (char) a[o + i];
                }
            }
            n = need;
            return this;
        }
        char[] w = e.w;
        int o = e.off + from;
        if (b != null) {
            int or = 0;
            for (int i = 0; i < k; i++) {
                or |= w[o + i];
            }
            if (or < 0x80) {
                if (need > b.length) {
                    b = Arrays.copyOf(b, grow(need));
                }
                for (int i = 0; i < k; i++) {
                    b[n + i] = (byte) w[o + i];
                }
                n = need;
                return this;
            }
        }
        ensureWide(need);
        System.arraycopy(w, o, c, n, k);
        n = need;
        return this;
    }

    /** Switches to (or keeps) the char buffer, with room for {@code need} units. */
    private void ensureWide(int need) {
        if (b != null) {
            char[] cc = new char[Math.max(grow(need), b.length)];
            for (int i = 0; i < n; i++) {
                cc[i] = (char) b[i];
            }
            c = cc;
            b = null;
        } else if (need > c.length) {
            c = Arrays.copyOf(c, grow(need));
        }
    }

    private int grow(int need) {
        int cap = b != null ? b.length : c.length;
        int next = cap + (cap >> 1) + 8;
        if (next < need || next < 0) {
            next = need;
        }
        return next;
    }

    /**
     * The String of the units appended (Empty when none; the byte form when every unit is below
     * 0x80), and resets this builder to empty. The buffer is handed over (trimmed only when much
     * of it is unused).
     */
    public Object build() {
        int k = n;
        Object out;
        if (k == 0) {
            out = Empty.INSTANCE;
        } else if (b != null) {
            byte[] bb = b;
            if (bb.length - k > 16 + (k >>> 3)) {
                bb = Arrays.copyOf(bb, k);
            }
            out = k == 1 ? EStrs.fromUnit(bb[0]) : new EStr(bb, 0, k);
        } else {
            int or = 0;
            for (int i = 0; i < k; i++) {
                or |= c[i];
            }
            out = EStrs.finishUnits(c, k, or);
        }
        b = new byte[16];
        c = null;
        n = 0;
        return out;
    }
}
