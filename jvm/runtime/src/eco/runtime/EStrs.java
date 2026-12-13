package eco.runtime;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Objects;

/**
 * The static operations on Elm Strings (phase-5 decisions H1-H5, H7; research RA, RB). An Elm
 * String is an {@code Object}: {@link Empty#INSTANCE} for {@code ""}, an {@link EStr} (flat), or an
 * {@link ERope} (concatenation). Every operation takes and returns that {@code Object}; none
 * dispatches virtually on form. Each hot entry tests {@code instanceof EStr} first and keeps Empty
 * and ropes in an out-of-line {@code ...Slow} method, so its flat path inlines and stays
 * escape-analysis friendly (RB §B1, candidate (a′)).
 *
 * <p>Semantics are native's (RA; the C++ under runtime/src/allocator is the specification):
 * <ul>
 *   <li>positions and lengths are UTF-16 code units; slicing may cut a surrogate pair;
 *   <li>a Char is a code point: only a high surrogate followed by a low one joins, any other unit
 *       (a lone surrogate included) is a Char of its own value (StringOps.hpp:449-506);
 *   <li>ordering is by unsigned units, a proper prefix first (StringOps.hpp:2179-2230);
 *   <li>the value hash is CRC32C over the units as little-endian byte pairs (ValueHash.cpp:103-157,
 *       Crc32c.hpp), the same for every form;
 *   <li>no operation produces a zero-length {@code EStr}/{@code ERope}: the result is then Empty.
 * </ul>
 *
 * <p>Thresholds (H4): a slice of at most {@link #SLICE_COPY_MAX} units is copied (narrowed to the
 * byte form when all ASCII), a longer one shares its source's array (a slice of a slice points at
 * the root array); the rest of an uncons ({@link #unconsRest}, {@link #restFrom}) always shares;
 * {@code ++} copies when the result has at most {@link #APPEND_COPY_MAX} units and otherwise makes
 * a rope node; {@link #concat}/{@link #join} copy up to {@link #CONCAT_COPY_MAX} units (native
 * {@code string_flatten_limit}) and otherwise build a balanced rope (native
 * {@code buildBalancedRope}, StringOps.cpp:585-626). No operation recurses on rope structure:
 * walks use loops or explicit heap stacks. A rope read by index is flattened once and the copy is
 * cached in the node ({@link #flat(ERope)}).
 */
public final class EStrs {
    private EStrs() {}

    /** A slice of at most this many units is copied; a longer one shares (native string_tiny_slice_limit). */
    public static final int SLICE_COPY_MAX = 128;
    /** {@code ++} copies when the result has at most this many units, else makes an {@link ERope} (RB §B5). */
    public static final int APPEND_COPY_MAX = 1024;
    /** {@link #concat}/{@link #join} copy up to this many units (native string_flatten_limit, 128 Ki). */
    public static final int CONCAT_COPY_MAX = 131072;
    /** The raw CRC32C state of no units: {@code hashRaw("")} (Crc32c.hpp kEmpty). */
    public static final int RAW_EMPTY = 0xFFFFFFFF;

    /** The 128 one-unit ASCII Strings, shared (immutable), over one array. */
    private static final EStr[] ASCII1 = new EStr[128];

    static {
        byte[] all = new byte[128];
        for (int i = 0; i < 128; i++) {
            all[i] = (byte) i;
        }
        for (int i = 0; i < 128; i++) {
            ASCII1[i] = new EStr(all, i, 1);
        }
    }

    // ============================================================================================
    // Construction
    // ============================================================================================

    /** A literal's String value (H6): as {@link #fromJava}; {@code ""} is Empty. */
    public static Object lit(String s) {
        return fromJava(s);
    }

    /**
     * The String value of Java text, unit for unit: Empty for {@code ""}; the byte form when every
     * char is below 0x80, else the char form (lone surrogates kept).
     */
    public static Object fromJava(String s) {
        int n = s.length();
        if (n == 0) {
            return Empty.INSTANCE;
        }
        if (n == 1) {
            return fromUnit(s.charAt(0));
        }
        // The JDK's ASCII encoder is vectorised; '?' stands for both '?' and any non-ASCII input,
        // and a surrogate pair becomes one '?', so the length tells pairs apart (RB §B4).
        byte[] b = s.getBytes(StandardCharsets.US_ASCII);
        if (b.length == n && asciiExact(s, b)) {
            return new EStr(b, 0, n);
        }
        return new EStr(s.toCharArray(), 0, n);
    }

    private static boolean asciiExact(String s, byte[] b) {
        for (int i = 0; i < b.length; i++) {
            if (b[i] == '?' && s.charAt(i) != '?') {
                return false;
            }
        }
        return true;
    }

    /** The one-unit String of the UTF-16 unit {@code u} (low 16 bits; may be a lone surrogate). */
    public static Object fromUnit(int u) {
        u &= 0xFFFF;
        if (u < 0x80) {
            return ASCII1[u];
        }
        return new EStr(new char[] {(char) u}, 0, 1);
    }

    /**
     * {@code String.fromChar} (StringOps.hpp:1878-1886, {@code encodeCodePoint}): one unit, or a
     * surrogate pair above 0xFFFF; a value outside 0..0x10FFFF becomes U+FFFD (KERN_008). A value in
     * 0xD800..0xDFFF is the lone surrogate unit.
     */
    public static Object fromCodePoint(int cp) {
        if (cp >= 0 && cp < 0x80) {
            return ASCII1[cp];
        }
        if (cp < 0 || cp > 0x10FFFF) {
            cp = 0xFFFD;
        }
        if (cp <= 0xFFFF) {
            return new EStr(new char[] {(char) cp}, 0, 1);
        }
        return new EStr(new char[] {Character.highSurrogate(cp), Character.lowSurrogate(cp)}, 0, 2);
    }

    /**
     * A copy of {@code n} ASCII bytes of {@code src} from {@code off} in the byte form; Empty when
     * {@code n == 0}. Throws {@code IllegalArgumentException} on a byte of 0x80 or more.
     */
    public static Object fromAscii(byte[] src, int off, int n) {
        Objects.checkFromIndexSize(off, n, src.length);
        if (n == 0) {
            return Empty.INSTANCE;
        }
        for (int i = off, end = off + n; i < end; i++) {
            if (src[i] < 0) {
                throw new IllegalArgumentException("EStrs.fromAscii: byte 0x"
                        + Integer.toHexString(src[i] & 0xFF) + " at " + (i - off));
            }
        }
        if (n == 1) {
            return ASCII1[src[off]];
        }
        return new EStr(Arrays.copyOfRange(src, off, off + n), 0, n);
    }

    /**
     * The byte-form String over {@code a[off, off+n)} without copying: the caller hands the array
     * over (it must hold only bytes below 0x80 there and never be written again). Empty when
     * {@code n == 0}.
     */
    public static Object ownAscii(byte[] a, int off, int n) {
        Objects.checkFromIndexSize(off, n, a.length);
        return n == 0 ? Empty.INSTANCE : new EStr(a, off, n);
    }

    /**
     * The char-form String over {@code w[off, off+n)} without copying or narrowing: the caller
     * hands the array over (never written again). Empty when {@code n == 0}.
     */
    public static Object ownUnits(char[] w, int off, int n) {
        Objects.checkFromIndexSize(off, n, w.length);
        return n == 0 ? Empty.INSTANCE : new EStr(w, off, n);
    }

    /**
     * A copy of the {@code n} UTF-16 units of {@code src} from {@code off}, narrowed to the byte
     * form when every unit is below 0x80; Empty when {@code n == 0}.
     */
    public static Object fromUnits(char[] src, int off, int n) {
        Objects.checkFromIndexSize(off, n, src.length);
        if (n == 0) {
            return Empty.INSTANCE;
        }
        int or = 0;
        for (int i = off, end = off + n; i < end; i++) {
            or |= src[i];
        }
        if (or < 0x80) {
            if (n == 1) {
                return ASCII1[src[off]];
            }
            byte[] b = new byte[n];
            for (int i = 0; i < n; i++) {
                b[i] = (byte) src[off + i];
            }
            return new EStr(b, 0, n);
        }
        return new EStr(Arrays.copyOfRange(src, off, off + n), 0, n);
    }

    /**
     * Text from the outside world ({@code alloc::allocStringFromUTF8}, HeapHelpers.hpp:488-556):
     * all-ASCII input is copied to the byte form; anything else is decoded leniently to UTF-16: a
     * byte that cannot start a sequence is dropped, continuation bytes are not checked, a sequence
     * cut off by the end decodes with its missing bytes taken as zero, a decoded value above
     * 0x10FFFF is dropped (a value in 0xD800..0xDFFF becomes that lone unit). Empty when nothing is
     * left.
     */
    public static Object fromUtf8(byte[] src, int off, int n) {
        Objects.checkFromIndexSize(off, n, src.length);
        if (n == 0) {
            return Empty.INSTANCE;
        }
        int end = off + n;
        int i = off;
        while (i < end && src[i] >= 0) {
            i++;
        }
        if (i == end) {
            return n == 1 ? ASCII1[src[off]] : new EStr(Arrays.copyOfRange(src, off, end), 0, n);
        }
        // At most n + 1 units: only a 4-byte lead cut off by the end gives two units for one byte.
        char[] out = new char[n + 1];
        int k = 0;
        for (int j = off; j < i; j++) {
            out[k++] = (char) src[j];
        }
        int or = 0;
        while (i < end) {
            int c = src[i] & 0xFF;
            int cp;
            if (c < 0x80) {
                cp = c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                cp = (c & 0x1F) << 6;
                if (i + 1 < end) {
                    cp |= src[i + 1] & 0x3F;
                }
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                cp = (c & 0x0F) << 12;
                if (i + 1 < end) {
                    cp |= (src[i + 1] & 0x3F) << 6;
                }
                if (i + 2 < end) {
                    cp |= src[i + 2] & 0x3F;
                }
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                cp = (c & 0x07) << 18;
                if (i + 1 < end) {
                    cp |= (src[i + 1] & 0x3F) << 12;
                }
                if (i + 2 < end) {
                    cp |= (src[i + 2] & 0x3F) << 6;
                }
                if (i + 3 < end) {
                    cp |= src[i + 3] & 0x3F;
                }
                i += 4;
            } else {
                i += 1;
                continue;
            }
            if (cp <= 0xFFFF) {
                out[k++] = (char) cp;
                or |= cp;
            } else if (cp <= 0x10FFFF) {
                out[k++] = Character.highSurrogate(cp);
                out[k++] = Character.lowSurrogate(cp);
                or |= 0xD800;
            }
        }
        return finishUnits(out, k, or);
    }

    /**
     * {@code Bytes.Decode.string} ({@code decodeUtf8Bytes}, ElmBytesRuntime.cpp:253-297, with
     * {@code Utf8::scan}, Utf8.hpp:51-95): the String of strictly valid UTF-8, or {@code null} when
     * the input is malformed (a truncated sequence, a stray continuation or 0xF8+ lead byte, an
     * overlong form, a surrogate, or a value above 0x10FFFF), which fails the decoder. All-ASCII
     * input becomes a byte-form copy (native may instead view the Bytes; the form is invisible).
     * Empty for {@code n == 0}.
     */
    public static Object fromUtf8Strict(byte[] src, int off, int n) {
        Objects.checkFromIndexSize(off, n, src.length);
        if (n == 0) {
            return Empty.INSTANCE;
        }
        int end = off + n;
        int i = off;
        while (i < end && src[i] >= 0) {
            i++;
        }
        if (i == end) {
            return n == 1 ? ASCII1[src[off]] : new EStr(Arrays.copyOfRange(src, off, end), 0, n);
        }
        int units = utf8StrictUnits(src, i, end);
        if (units < 0) {
            return null;
        }
        units += i - off;
        char[] out = new char[units];
        int k = 0;
        for (int j = off; j < i; j++) {
            out[k++] = (char) src[j];
        }
        while (i < end) {
            int c = src[i];
            if (c >= 0) {
                out[k++] = (char) c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                out[k++] = (char) (((c & 0x1F) << 6) | (src[i + 1] & 0x3F));
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                out[k++] = (char) (((c & 0x0F) << 12) | ((src[i + 1] & 0x3F) << 6) | (src[i + 2] & 0x3F));
                i += 3;
            } else {
                int cp = ((c & 0x07) << 18) | ((src[i + 1] & 0x3F) << 12) | ((src[i + 2] & 0x3F) << 6)
                        | (src[i + 3] & 0x3F);
                out[k++] = Character.highSurrogate(cp);
                out[k++] = Character.lowSurrogate(cp);
                i += 4;
            }
        }
        return new EStr(out, 0, units);
    }

    /** {@code Utf8::scan} from {@code i}: the UTF-16 unit count of {@code src[i, end)}, or -1 if malformed. */
    private static int utf8StrictUnits(byte[] p, int i, int end) {
        int units = 0;
        while (i < end) {
            int c = p[i] & 0xFF;
            if ((c & 0x80) == 0) {
                units += 1;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                if (i + 1 >= end) {
                    return -1;
                }
                int c2 = p[i + 1] & 0xFF;
                if ((c2 & 0xC0) != 0x80) {
                    return -1;
                }
                int cp = ((c & 0x1F) << 6) | (c2 & 0x3F);
                if (cp < 0x80) {
                    return -1;
                }
                units += 1;
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                if (i + 2 >= end) {
                    return -1;
                }
                int c2 = p[i + 1] & 0xFF;
                int c3 = p[i + 2] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) {
                    return -1;
                }
                int cp = ((c & 0x0F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    return -1;
                }
                units += 1;
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                if (i + 3 >= end) {
                    return -1;
                }
                int c2 = p[i + 1] & 0xFF;
                int c3 = p[i + 2] & 0xFF;
                int c4 = p[i + 3] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80 || (c4 & 0xC0) != 0x80) {
                    return -1;
                }
                int cp = ((c & 0x07) << 18) | ((c2 & 0x3F) << 12) | ((c3 & 0x3F) << 6) | (c4 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    return -1;
                }
                units += 2;
                i += 4;
            } else {
                return -1;
            }
        }
        return units;
    }

    /**
     * The String of the first {@code k} units of the fresh array {@code out} (owned), whose units
     * OR together to {@code or}: Empty, the byte form when {@code or < 0x80}, else the char form,
     * trimmed when much of the array is unused.
     */
    static Object finishUnits(char[] out, int k, int or) {
        if (k == 0) {
            return Empty.INSTANCE;
        }
        if (or < 0x80) {
            return narrow(out, 0, k);
        }
        if (out.length - k > 16 + (k >>> 3)) {
            out = Arrays.copyOf(out, k);
        }
        return new EStr(out, 0, k);
    }

    /** The byte form of {@code n >= 1} units of {@code c} from {@code off}, all known to be below 0x80. */
    static EStr narrow(char[] c, int off, int n) {
        if (n == 1) {
            return ASCII1[c[off]];
        }
        byte[] b = new byte[n];
        for (int i = 0; i < n; i++) {
            b[i] = (byte) c[off + i];
        }
        return new EStr(b, 0, n);
    }

    // ============================================================================================
    // Reading
    // ============================================================================================

    /** {@code String.length}: the length in UTF-16 units; 0 for Empty. */
    public static int length(Object s) {
        if (s instanceof EStr e) {
            return e.len;
        }
        return lengthSlow(s);
    }

    private static int lengthSlow(Object s) {
        return s == Empty.INSTANCE ? 0 : ((ERope) s).len;
    }

    /** Whether {@code s} is the empty String. */
    public static boolean isEmpty(Object s) {
        return s == Empty.INSTANCE;
    }

    /** Whether {@code s} is an Elm String value (Empty, {@link EStr} or {@link ERope}). */
    public static boolean isString(Object s) {
        return s instanceof EStr || s instanceof ERope || s == Empty.INSTANCE;
    }

    /** The unit at {@code i} ({@code 0 <= i < length(s)}); a rope is flattened once (cached). */
    public static int unitAt(Object s, int i) {
        if (s instanceof EStr e) {
            return e.unitAt(i);
        }
        return flatOf(s).unitAt(i);
    }

    /** The Char starting at unit {@code i} ({@link EStr#codePointAt}). */
    public static int codePointAt(Object s, int i) {
        if (s instanceof EStr e) {
            return e.codePointAt(i);
        }
        return flatOf(s).codePointAt(i);
    }

    /** The Char ending just before unit {@code i}, decoding backwards ({@link EStr#codePointBefore}). */
    public static int codePointBefore(Object s, int i) {
        if (s instanceof EStr e) {
            return e.codePointBefore(i);
        }
        return flatOf(s).codePointBefore(i);
    }

    /** The number of units of the Char {@code cp}: 2 above 0xFFFF, else 1. */
    public static int unitCount(int cp) {
        return cp > 0xFFFF ? 2 : 1;
    }

    /** Whether {@code s} is in the byte form (an {@link EStr} holding bytes, or a rope of only such leaves). */
    public static boolean isByteForm(Object s) {
        if (s instanceof EStr e) {
            return e.a != null;
        }
        return s instanceof ERope r && (r.meta & ERope.ALL_BYTES) != 0;
    }

    /** Whether every unit of {@code s} is below 0x80 (by content, whatever the form; true for Empty). */
    public static boolean isAscii(Object s) {
        if (s instanceof EStr e && e.a != null) {
            return true;
        }
        if (s == Empty.INSTANCE || isByteForm(s)) {
            return true;
        }
        Segments it = new Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            if (e.a == null) {
                char[] w = e.w;
                for (int i = e.off, end = e.off + e.len; i < end; i++) {
                    if (w[i] >= 0x80) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    /** The flat form of {@code s}: {@code s} itself if flat, a rope's cached copy, or null for Empty. */
    public static EStr flat(Object s) {
        if (s instanceof EStr e) {
            return e;
        }
        return s == Empty.INSTANCE ? null : flat((ERope) s);
    }

    /**
     * The flat copy of a rope, made once (iteratively, no recursion) and cached in the node; the
     * byte form when every unit is below 0x80. Racy-benign: two threads may both flatten.
     */
    public static EStr flat(ERope r) {
        EStr f = r.flat;
        if (f != null) {
            return f;
        }
        return flatten(r);
    }

    /** {@code s} as an {@link EStr}, for a non-empty String. */
    static EStr flatOf(Object s) {
        if (s instanceof EStr e) {
            return e;
        }
        if (s == Empty.INSTANCE) {
            throw new IndexOutOfBoundsException("empty String");
        }
        return flat((ERope) s);
    }

    private static EStr flatten(ERope r) {
        int n = r.len;
        EStr f;
        if ((r.meta & ERope.ALL_BYTES) != 0) {
            byte[] b = new byte[n];
            fill(r, b, null, 0);
            f = new EStr(b, 0, n);
        } else {
            char[] c = new char[n];
            int or = fill(r, null, c, 0);
            f = or < 0x80 ? narrow(c, 0, n) : new EStr(c, 0, n);
        }
        f.hash = r.hash;
        r.flat = f;
        return f;
    }

    /**
     * Writes every unit of the non-empty String {@code s} at {@code pos} of {@code bd} (when
     * non-null: every leaf must be in the byte form) or else of {@code cd}; returns the OR of the
     * units. A rope is walked iteratively by position: a child that is flat (or has a cached flat
     * copy) is copied at once, and only a node whose two children are both unflattened ropes pushes
     * one of them, so append chains of any depth need O(1) stack.
     */
    static int fill(Object s, byte[] bd, char[] cd, int pos) {
        if (s instanceof EStr e) {
            return leaf(e, bd, cd, pos);
        }
        int or = 0;
        Object[] st = null;
        int[] sp0 = null;
        int sp = 0;
        Object node = s;
        int p = pos;
        while (true) {
            if (node != null) {
                EStr lf = leafOf(node);
                if (lf != null) {
                    or |= leaf(lf, bd, cd, p);
                    node = null;
                } else {
                    ERope r = (ERope) node;
                    Object l = r.left;
                    Object rt = r.right;
                    int rp = p + length(l);
                    EStr ll = leafOf(l);
                    EStr rl = leafOf(rt);
                    if (rl != null) {
                        or |= leaf(rl, bd, cd, rp);
                    }
                    if (ll != null) {
                        or |= leaf(ll, bd, cd, p);
                    }
                    if (ll == null && rl == null) {
                        if (st == null) {
                            st = new Object[16];
                            sp0 = new int[16];
                        } else if (sp == st.length) {
                            st = Arrays.copyOf(st, sp * 2);
                            sp0 = Arrays.copyOf(sp0, sp * 2);
                        }
                        st[sp] = rt;
                        sp0[sp++] = rp;
                        node = l;
                    } else if (ll == null) {
                        node = l;
                    } else if (rl == null) {
                        node = rt;
                        p = rp;
                    } else {
                        node = null;
                    }
                }
                continue;
            }
            if (sp == 0) {
                return or;
            }
            node = st[--sp];
            p = sp0[sp];
            st[sp] = null;
        }
    }

    /** {@code x} if flat, a rope's cached flat copy, else null. */
    private static EStr leafOf(Object x) {
        if (x instanceof EStr e) {
            return e;
        }
        return ((ERope) x).flat;
    }

    private static int leaf(EStr e, byte[] bd, char[] cd, int pos) {
        if (bd != null) {
            System.arraycopy(e.a, e.off, bd, pos, e.len);
            return 0;
        }
        if (e.a != null) {
            byte[] a = e.a;
            for (int i = 0, o = e.off; i < e.len; i++) {
                cd[pos + i] = (char) a[o + i];
            }
            return 0;
        }
        System.arraycopy(e.w, e.off, cd, pos, e.len);
        int or = 0;
        char[] w = e.w;
        for (int i = e.off, end = e.off + e.len; i < end; i++) {
            or |= w[i];
        }
        return or;
    }

    /**
     * Copies the units {@code [from, to)} of {@code s} to {@code dst} at {@code dstPos}, as
     * {@code String.getChars}.
     */
    public static void copyUnits(Object s, int from, int to, char[] dst, int dstPos) {
        Objects.checkFromToIndex(from, to, length(s));
        if (from == to) {
            return;
        }
        EStr e = flatOf(s);
        if (e.a != null) {
            byte[] a = e.a;
            for (int i = from; i < to; i++) {
                dst[dstPos++] = (char) a[e.off + i];
            }
        } else {
            System.arraycopy(e.w, e.off + from, dst, dstPos, to - from);
        }
    }

    /**
     * The Java text of {@code s} ({@code ""} for Empty), for kernels that hand text to JDK APIs
     * (H7). One copy for the byte form; a rope is flattened first (cached).
     */
    public static String toJava(Object s) {
        if (s instanceof EStr e) {
            return e.toString();
        }
        return s == Empty.INSTANCE ? "" : flat((ERope) s).toString();
    }

    /**
     * An in-order walk of the flat runs of a String, without recursion (native
     * {@code forEachSegmentEx}, StringOps.hpp:291-361): {@link #next} returns each leaf (or a
     * sub-rope's cached flat copy) in order, then null. Empty has no runs. The explicit stack holds
     * pending right children and grows on the heap as needed.
     */
    public static final class Segments {
        private Object[] stack = new Object[8];
        private int sp;

        /** A walk of {@code s} (any String value). */
        public Segments(Object s) {
            if (s != Empty.INSTANCE) {
                stack[sp++] = s;
            }
        }

        /** The next run, or null at the end. */
        public EStr next() {
            if (sp == 0) {
                return null;
            }
            Object n = stack[--sp];
            stack[sp] = null;
            while (true) {
                if (n instanceof EStr e) {
                    return e;
                }
                ERope r = (ERope) n;
                EStr f = r.flat;
                if (f != null) {
                    return f;
                }
                if (sp == stack.length) {
                    stack = Arrays.copyOf(stack, sp * 2);
                }
                stack[sp++] = r.right;
                n = r.left;
            }
        }
    }

    // ============================================================================================
    // UTF-8 output
    // ============================================================================================

    /**
     * The length of {@code s} in UTF-8 as native {@code toStdString} writes it (StringOps.cpp:1538-1599,
     * {@code getStringWidth} BytesExports.cpp:335): a valid pair 4 bytes, a lone surrogate 3 (WTF-8).
     */
    public static long utf8Length(Object s) {
        if (s == Empty.INSTANCE) {
            return 0;
        }
        EStr e = flatOf(s);
        if (e.a != null) {
            return e.len;
        }
        char[] p = e.w;
        long out = 0;
        for (int i = e.off, end = e.off + e.len; i < end; i++) {
            int c = p[i];
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < end) {
                int c2 = p[i + 1];
                if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                    out += 4;
                    i++;
                    continue;
                }
            }
            out += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        }
        return out;
    }

    /**
     * Writes {@code s} as UTF-8 (WTF-8 for lone surrogates, as {@link #utf8Length}) into
     * {@code dst} at {@code pos}; returns the position after the last byte written.
     */
    public static int writeUtf8(Object s, byte[] dst, int pos) {
        if (s == Empty.INSTANCE) {
            return pos;
        }
        EStr e = flatOf(s);
        if (e.a != null) {
            System.arraycopy(e.a, e.off, dst, pos, e.len);
            return pos + e.len;
        }
        char[] p = e.w;
        int k = pos;
        for (int i = e.off, end = e.off + e.len; i < end; i++) {
            int c = p[i];
            if (c < 0x80) {
                dst[k++] = (byte) c;
                continue;
            }
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < end) {
                int c2 = p[i + 1];
                if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                    int cp = ((c - 0xD800) << 10) + (c2 - 0xDC00) + 0x10000;
                    dst[k++] = (byte) (0xF0 | ((cp >> 18) & 0x07));
                    dst[k++] = (byte) (0x80 | ((cp >> 12) & 0x3F));
                    dst[k++] = (byte) (0x80 | ((cp >> 6) & 0x3F));
                    dst[k++] = (byte) (0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (c < 0x800) {
                dst[k++] = (byte) (0xC0 | ((c >> 6) & 0x1F));
                dst[k++] = (byte) (0x80 | (c & 0x3F));
            } else {
                dst[k++] = (byte) (0xE0 | ((c >> 12) & 0x0F));
                dst[k++] = (byte) (0x80 | ((c >> 6) & 0x3F));
                dst[k++] = (byte) (0x80 | (c & 0x3F));
            }
        }
        return k;
    }

    /** {@code s} as a fresh UTF-8 (WTF-8) byte array; empty for Empty. */
    public static byte[] toUtf8(Object s) {
        long n = utf8Length(s);
        if (n > Integer.MAX_VALUE - 16) {
            throw new OutOfMemoryError("String too long for UTF-8 output: " + n + " bytes");
        }
        byte[] out = new byte[(int) n];
        writeUtf8(s, out, 0);
        return out;
    }

    // ============================================================================================
    // Slicing and uncons
    // ============================================================================================

    /**
     * {@code String.slice start end s} (StringOps.cpp:433-565 {@code sliceMode}): positions in
     * units; a negative index counts from the end and is clamped to 0; both are clamped to the
     * length; {@code start >= end} gives Empty; the whole range gives {@code s} itself.
     */
    public static Object slice(long start, long end, Object s) {
        int len = length(s);
        if (start < 0) {
            start = Math.max(0, len + start);
        }
        if (end < 0) {
            end = Math.max(0, len + end);
        }
        if (start > len) {
            start = len;
        }
        if (end > len) {
            end = len;
        }
        if (start >= end) {
            return Empty.INSTANCE;
        }
        return sub(s, (int) start, (int) end);
    }

    /**
     * The units {@code [from, to)} of {@code s} ({@code 0 <= from <= to <= length(s)}, checked):
     * Empty when empty, {@code s} itself when whole, else a copy of at most
     * {@link #SLICE_COPY_MAX} units (byte form when all ASCII) or a share of the root array.
     */
    public static Object sub(Object s, int from, int to) {
        if (s instanceof EStr e) {
            Objects.checkFromToIndex(from, to, e.len);
            return from == to ? Empty.INSTANCE : subFlat(e, from, to);
        }
        return subSlow(s, from, to);
    }

    static Object subFlat(EStr e, int from, int to) {
        int k = to - from;
        if (k == e.len) {
            return e;
        }
        if (k > SLICE_COPY_MAX) {
            return share(e, from, k);
        }
        return copyRange(e, from, k);
    }

    /** A new run sharing {@code e}'s array: units {@code [from, from + k)} of {@code e}. */
    private static EStr share(EStr e, int from, int k) {
        byte[] b = e.a;
        if (b != null) {
            return new EStr(b, e.off + from, k);
        }
        return new EStr(e.w, e.off + from, k);
    }

    private static Object copyRange(EStr e, int from, int k) {
        byte[] b = e.a;
        if (b != null) {
            int o = e.off + from;
            return k == 1 ? ASCII1[b[o]] : new EStr(Arrays.copyOfRange(b, o, o + k), 0, k);
        }
        return fromUnits(e.w, e.off + from, k);
    }

    private static Object subSlow(Object s, int from, int to) {
        Objects.checkFromToIndex(from, to, length(s));
        if (from == to) {
            return Empty.INSTANCE;
        }
        // Descend while the range lies in one child (a bounded loop; a cached flat copy stops it),
        // so a slice of one part of a rope neither flattens nor copies the rest.
        Object node = s;
        for (int budget = 64; budget > 0; budget--) {
            if (!(node instanceof ERope r)) {
                break;
            }
            if (from == 0 && to == r.len) {
                return r;
            }
            if (r.flat != null) {
                break;
            }
            int ll = length(r.left);
            if (to <= ll) {
                node = r.left;
            } else if (from >= ll) {
                node = r.right;
                from -= ll;
                to -= ll;
            } else {
                break;
            }
        }
        if (node instanceof ERope r && from == 0 && to == r.len) {
            return r;
        }
        return subFlat(flatOf(node), from, to);
    }

    /**
     * The first Char of {@code s}, or -1 for Empty (native {@code unconsChar},
     * StringOps.cpp:1298-1304; the fused form of {@code String.uncons}, H9).
     */
    public static int unconsChar(Object s) {
        if (s instanceof EStr e) {
            int u = e.unitAt(0);
            return u < 0xD800 ? u : e.pairAt(0, u);
        }
        return unconsCharSlow(s);
    }

    private static int unconsCharSlow(Object s) {
        return s == Empty.INSTANCE ? -1 : unconsChar(flat((ERope) s));
    }

    /**
     * The rest of {@code s} after its first Char (native {@code unconsRest}, StringOps.cpp:1306-1333):
     * always shares the source array, whatever its length; Empty when nothing is left or {@code s}
     * is Empty.
     */
    public static Object unconsRest(Object s) {
        return restFrom(0, s);
    }

    /**
     * {@code unconsChar (String.dropLeft n s)} without making the dropped String (H9): the Char at
     * unit {@code max(n, 0)}, or -1 when {@code n >= length(s)}. A lone low surrogate at that
     * unit (a pair cut by the drop) is its own Char.
     */
    public static int charFrom(long n, Object s) {
        if (s instanceof EStr e) {
            if (n >= e.len) {
                return -1;
            }
            int i = n <= 0 ? 0 : (int) n;
            int u = e.unitAt(i);
            return u < 0xD800 ? u : e.pairAt(i, u);
        }
        return charFromSlow(n, s);
    }

    private static int charFromSlow(long n, Object s) {
        if (s == Empty.INSTANCE) {
            return -1;
        }
        ERope r = (ERope) s;
        return n >= r.len ? -1 : charFrom(n, flat(r));
    }

    /**
     * {@code unconsRest (String.dropLeft n s)} (H9): the units after the Char at {@code max(n, 0)},
     * always sharing the source array; Empty when nothing is left ({@code n >= length(s)} included).
     */
    public static Object restFrom(long n, Object s) {
        if (s instanceof EStr e) {
            int len = e.len;
            if (n >= len) {
                return Empty.INSTANCE;
            }
            int k = (n <= 0 ? 0 : (int) n) + 1;
            if (e.a == null) {
                k = wideRestStart(e, k);
            }
            return k < len ? share(e, k, len - k) : Empty.INSTANCE;
        }
        return restFromSlow(n, s);
    }

    /** {@code k} is one past a char-form unit {@code k - 1}: one further when that unit starts a valid pair. */
    private static int wideRestStart(EStr e, int k) {
        char[] w = e.w;
        if (k < e.len) {
            int u = w[e.off + k - 1];
            int v = w[e.off + k];
            if (u >= 0xD800 && u <= 0xDBFF && v >= 0xDC00 && v <= 0xDFFF) {
                return k + 1;
            }
        }
        return k;
    }

    private static Object restFromSlow(long n, Object s) {
        if (s == Empty.INSTANCE) {
            return s;
        }
        ERope r = (ERope) s;
        return n >= r.len ? Empty.INSTANCE : restFrom(n, flat(r));
    }

    // ============================================================================================
    // Append, concat, join
    // ============================================================================================

    /**
     * {@code ++} (H4): Empty on either side gives the other; a result of at most
     * {@link #APPEND_COPY_MAX} units is one flat copy (byte form when all ASCII); a longer one is
     * a new {@link ERope} node, no leaf merging (RB §B5).
     */
    public static Object append(Object x, Object y) {
        if (x instanceof EStr a && y instanceof EStr b) {
            int n = a.len + b.len;
            if (n <= APPEND_COPY_MAX && n > 0) {
                byte[] p = a.a;
                byte[] q = b.a;
                if (p != null && q != null) {
                    byte[] out = new byte[n];
                    System.arraycopy(p, a.off, out, 0, a.len);
                    System.arraycopy(q, b.off, out, a.len, b.len);
                    return new EStr(out, 0, n);
                }
            }
        }
        return appendSlow(x, y);
    }

    private static Object appendSlow(Object x, Object y) {
        if (x == Empty.INSTANCE) {
            return y;
        }
        if (y == Empty.INSTANCE) {
            return x;
        }
        int lx = length(x);
        int n = lengthSum(lx, length(y));
        if (n <= APPEND_COPY_MAX) {
            if (isByteForm(x) && isByteForm(y)) {
                byte[] out = new byte[n];
                fill(x, out, null, 0);
                fill(y, out, null, lx);
                return new EStr(out, 0, n);
            }
            char[] out = new char[n];
            int or = fill(x, null, out, 0) | fill(y, null, out, lx);
            return or < 0x80 ? narrow(out, 0, n) : new EStr(out, 0, n);
        }
        return rope(x, y, n);
    }

    /**
     * {@code String.cons c s} (StringOps.hpp:1893): the units of the Char {@code c}
     * ({@link #fromCodePoint}'s rule) then {@code s}'s, always one new flat copy, as native: the byte
     * form when {@code c < 0x80} and {@code s} is in the byte form.
     */
    public static Object cons(int c, Object s) {
        if (s == Empty.INSTANCE) {
            return fromCodePoint(c);
        }
        int len = length(s);
        if (c >= 0 && c < 0x80 && isByteForm(s)) {
            byte[] out = new byte[lengthSum(len, 1)];
            out[0] = (byte) c;
            fill(s, out, null, 1);
            return new EStr(out, 0, out.length);
        }
        if (c < 0 || c > 0x10FFFF) {
            c = 0xFFFD;
        }
        int k = c > 0xFFFF ? 2 : 1;
        char[] out = new char[lengthSum(len, k)];
        if (k == 2) {
            out[0] = Character.highSurrogate(c);
            out[1] = Character.lowSurrogate(c);
        } else {
            out[0] = (char) c;
        }
        int or = fill(s, null, out, k) | c;
        return or < 0x80 ? narrow(out, 0, out.length) : new EStr(out, 0, out.length);
    }

    private static int lengthSum(int a, int b) {

        int n = a + b;
        if (n < 0) {
            throw new OutOfMemoryError("String too long: " + ((long) a + b) + " units");
        }
        return n;
    }

    /** A rope node over two non-empty Strings of total length {@code n}. */
    static ERope rope(Object x, Object y, int n) {
        int h = Math.min(ERope.HEIGHT_MAX, 1 + Math.max(heightOf(x), heightOf(y)));
        int bytes = isByteForm(x) && isByteForm(y) ? ERope.ALL_BYTES : 0;
        return new ERope(x, y, n, h | bytes);
    }

    private static int heightOf(Object x) {
        return x instanceof ERope r ? r.meta & 0xFF : 0;
    }

    /** {@code String.concat}: the Strings of the Elm List {@code list} joined. */
    public static Object concat(Object list) {
        return join(Empty.INSTANCE, list);
    }

    /**
     * {@code String.join sep list} (StringOps.cpp:651-751): the Strings of the Elm List
     * {@code list} with {@code sep} between them. Up to {@link #CONCAT_COPY_MAX} units the result
     * is one flat copy (byte form when all ASCII, native {@code healAsciiResult}); above, a
     * balanced rope of the parts.
     */
    public static Object join(Object sep, Object list) {
        Object[] parts = new Object[8];
        int n = 0;
        boolean withSep = sep != Empty.INSTANCE;
        boolean first = true;
        for (Object p = list; p instanceof Cons c; p = c.tail) {
            if (withSep && !first) {
                if (n == parts.length) {
                    parts = Arrays.copyOf(parts, n * 2);
                }
                parts[n++] = sep;
            }
            first = false;
            Object h = c.head();
            if (h != Empty.INSTANCE) {
                if (n == parts.length) {
                    parts = Arrays.copyOf(parts, n * 2);
                }
                parts[n++] = h;
            }
        }
        return concatArray(parts, 0, n);
    }

    /** {@link #join} over the array slots {@code parts[from, to)} (each a String; Empty ones skipped). */
    public static Object joinArray(Object sep, Object[] parts, int from, int to) {
        if (sep == Empty.INSTANCE) {
            return concatArray(parts, from, to);
        }
        int count = to - from;
        if (count <= 0) {
            return Empty.INSTANCE;
        }
        Object[] all = new Object[2 * count - 1];
        int n = 0;
        for (int i = from; i < to; i++) {
            if (i > from) {
                all[n++] = sep;
            }
            if (parts[i] != Empty.INSTANCE) {
                all[n++] = parts[i];
            }
        }
        return concatArray(all, 0, n);
    }

    /** {@code concat} of the array slots {@code parts[from, to)} (each a String; Empty ones skipped). */
    public static Object concatArray(Object[] parts, int from, int to) {
        long total = 0;
        boolean bytes = true;
        int count = 0;
        Object only = Empty.INSTANCE;
        for (int i = from; i < to; i++) {
            Object p = parts[i];
            if (p != Empty.INSTANCE) {
                total += length(p);
                bytes &= isByteForm(p);
                count++;
                only = p;
            }
        }
        if (count <= 1) {
            return only;
        }
        if (total > Integer.MAX_VALUE) {
            throw new OutOfMemoryError("String too long: " + total + " units");
        }
        int n = (int) total;
        if (n <= CONCAT_COPY_MAX) {
            if (bytes) {
                byte[] out = new byte[n];
                int pos = 0;
                for (int i = from; i < to; i++) {
                    Object p = parts[i];
                    if (p != Empty.INSTANCE) {
                        fill(p, out, null, pos);
                        pos += length(p);
                    }
                }
                return new EStr(out, 0, n);
            }
            char[] out = new char[n];
            int pos = 0;
            int or = 0;
            for (int i = from; i < to; i++) {
                Object p = parts[i];
                if (p != Empty.INSTANCE) {
                    or |= fill(p, null, out, pos);
                    pos += length(p);
                }
            }
            return or < 0x80 ? narrow(out, 0, n) : new EStr(out, 0, n);
        }
        // A merge stack as native buildBalancedRope (StringOps.cpp:585-626), but merging while the
        // part below is no longer than the top (a binary counter): native's rule (merge while the
        // top is no longer than the part below) folds equal parts into a left-deep chain. Lengths
        // then grow down the stack, so its size and the rope's height stay logarithmic.
        Object[] st = new Object[64];
        int sp = 0;
        for (int i = from; i < to; i++) {
            Object p = parts[i];
            if (p == Empty.INSTANCE) {
                continue;
            }
            if (sp == st.length) {
                st = Arrays.copyOf(st, sp * 2);
            }
            st[sp++] = p;
            while (sp >= 2 && length(st[sp - 2]) <= length(st[sp - 1])) {
                st[sp - 2] = append(st[sp - 2], st[sp - 1]);
                st[--sp] = null;
            }
        }
        while (sp >= 2) {
            st[sp - 2] = append(st[sp - 2], st[sp - 1]);
            st[--sp] = null;
        }
        return st[0];
    }

    // ============================================================================================
    // Equality and ordering
    // ============================================================================================

    /**
     * Equality by units, whatever the forms (StringOps.hpp:2145-2170): Empty equals only Empty.
     * Never computes a hash, but two cached raw hashes that differ settle it (HEAP_088(d)).
     */
    public static boolean equal(Object x, Object y) {
        if (x == y) {
            return true;
        }
        if (x instanceof EStr a && y instanceof EStr b) {
            int n = a.len;
            if (n != b.len) {
                return false;
            }
            byte[] p = a.a;
            byte[] q = b.a;
            if (p != null && q != null) {
                return Arrays.equals(p, a.off, a.off + n, q, b.off, b.off + n);
            }
            return equalUnits(a, b);
        }
        return equalSlow(x, y);
    }

    /** Equal-length runs not both in the byte form. */
    private static boolean equalUnits(EStr a, EStr b) {
        int ha = a.hash;
        int hb = b.hash;
        if (ha != 0 && hb != 0 && ha != hb) {
            return false;
        }
        return regionEq(a, 0, b, 0, a.len);
    }

    private static boolean equalSlow(Object x, Object y) {
        if (x == Empty.INSTANCE || y == Empty.INSTANCE) {
            return false;
        }
        if (length(x) != length(y)) {
            return false;
        }
        int hx = cachedRaw(x);
        int hy = cachedRaw(y);
        if (hx != 0 && hy != 0 && hx != hy) {
            return false;
        }
        EStr a = flatOf(x);
        EStr b = flatOf(y);
        return regionEq(a, 0, b, 0, a.len);
    }

    private static int cachedRaw(Object x) {
        return x instanceof EStr e ? e.hash : ((ERope) x).hash;
    }

    /** Whether units {@code [ai, ai+n)} of {@code a} equal units {@code [bi, bi+n)} of {@code b}. */
    static boolean regionEq(EStr a, int ai, EStr b, int bi, int n) {
        byte[] p = a.a;
        byte[] q = b.a;
        int i = a.off + ai;
        int j = b.off + bi;
        if (p != null && q != null) {
            return Arrays.equals(p, i, i + n, q, j, j + n);
        }
        char[] v = a.w;
        char[] u = b.w;
        if (v != null && u != null) {
            return Arrays.equals(v, i, i + n, u, j, j + n);
        }
        if (p != null) {
            for (int k = 0; k < n; k++) {
                if (p[i + k] != u[j + k]) {
                    return false;
                }
            }
        } else {
            for (int k = 0; k < n; k++) {
                if (v[i + k] != q[j + k]) {
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * Ordering by unsigned UTF-16 units, first difference wins, a proper prefix first, Empty
     * before everything else (StringOps.hpp:2179-2230): an unclamped sign, to be tested against 0.
     */
    public static int compare(Object x, Object y) {
        if (x instanceof EStr a && y instanceof EStr b) {
            byte[] p = a.a;
            byte[] q = b.a;
            if (p != null && q != null) {
                return Arrays.compare(p, a.off, a.off + a.len, q, b.off, b.off + b.len);
            }
            return compareUnits(a, b);
        }
        return compareSlow(x, y);
    }

    private static int compareUnits(EStr a, EStr b) {
        char[] v = a.w;
        char[] u = b.w;
        if (v != null && u != null) {
            return Arrays.compare(v, a.off, a.off + a.len, u, b.off, b.off + b.len);
        }
        int n = Math.min(a.len, b.len);
        for (int k = 0; k < n; k++) {
            int d = a.unitAt(k) - b.unitAt(k);
            if (d != 0) {
                return d;
            }
        }
        return a.len - b.len;
    }

    private static int compareSlow(Object x, Object y) {
        if (x == y) {
            return 0;
        }
        if (x == Empty.INSTANCE) {
            return -1;
        }
        if (y == Empty.INSTANCE) {
            return 1;
        }
        return compare(flatOf(x), flatOf(y));
    }

    /**
     * Whether the String value {@code s} (Empty, {@link EStr} or {@link ERope}) has exactly the units
     * of the Java text {@code j}, compared in place (no conversion of either side); Empty equals
     * {@code ""}. For kernels that test a value against a fixed Java name or keyword.
     */
    public static boolean equalsJava(Object s, String j) {
        int n = j.length();
        if (length(s) != n) {
            return false;
        }
        if (n == 0) {
            return true;
        }
        EStr e = flatOf(s);
        byte[] a = e.a;
        if (a != null) {
            for (int i = 0; i < n; i++) {
                if (a[e.off + i] != j.charAt(i)) {
                    return false;
                }
            }
            return true;
        }
        char[] w = e.w;
        for (int i = 0; i < n; i++) {
            if (w[e.off + i] != j.charAt(i)) {
                return false;
            }
        }
        return true;
    }

    /** Whether {@code s} starts with {@code prefix} (any forms; Empty is a prefix of everything). */

    public static boolean startsWith(Object s, Object prefix) {
        if (prefix == Empty.INSTANCE) {
            return true;
        }
        int m = length(prefix);
        if (m > length(s)) {
            return false;
        }
        return regionEq(flatOf(s), 0, flatOf(prefix), 0, m);
    }

    /** Whether {@code s} ends with {@code suffix} (any forms; Empty is a suffix of everything). */
    public static boolean endsWith(Object s, Object suffix) {
        if (suffix == Empty.INSTANCE) {
            return true;
        }
        int m = length(suffix);
        int n = length(s);
        if (m > n) {
            return false;
        }
        return regionEq(flatOf(s), n - m, flatOf(suffix), 0, m);
    }

    /**
     * Whether units {@code [at, at + length(needle))} of {@code s} equal {@code needle}
     * ({@code false} when out of range; {@code true} for an Empty needle with {@code 0 <= at <= length(s)}).
     */
    public static boolean regionMatches(Object s, int at, Object needle) {
        int m = length(needle);
        if (at < 0 || at > length(s) - m) {
            return false;
        }
        return m == 0 || regionEq(flatOf(s), at, flatOf(needle), 0, m);
    }

    /**
     * The unit index of the first occurrence of {@code needle} in {@code s} at or after
     * {@code from} (clamped to 0), or -1; an Empty needle is found at {@code min(from, length(s))}
     * (as {@code java.lang.String.indexOf}).
     */
    public static int indexOf(Object s, Object needle, int from) {
        if (from < 0) {
            from = 0;
        }
        int n = length(s);
        int m = length(needle);
        if (m == 0) {
            return Math.min(from, n);
        }
        if (from > n - m) {
            return -1;
        }
        EStr h = flatOf(s);
        EStr nd = flatOf(needle);
        int first = nd.unitAt(0);
        int last = n - m;
        if (h.a != null) {
            if (first >= 0x80) {
                return -1;
            }
            byte[] b = h.a;
            byte f = (byte) first;
            for (int i = from; i <= last; i++) {
                if (b[h.off + i] == f && (m == 1 || regionEq(h, i + 1, nd, 1, m - 1))) {
                    return i;
                }
            }
            return -1;
        }
        char[] w = h.w;
        for (int i = from; i <= last; i++) {
            if (w[h.off + i] == first && (m == 1 || regionEq(h, i + 1, nd, 1, m - 1))) {
                return i;
            }
        }
        return -1;
    }

    // ============================================================================================
    // Hashing (H5)
    // ============================================================================================

    /**
     * The raw String hash (value-hash.md v4; ValueHash.cpp {@code rawFill}): the CRC32C register
     * (Castagnoli, reflected polynomial 0x82F63B78) after the units, each fed as two little-endian
     * bytes (a byte-form unit b as (b, 0)), from 0xFFFFFFFF, without the final inversion; cached
     * in the value. {@link #RAW_EMPTY} for Empty. Equal for every form of the same units.
     */
    public static int hashRaw(Object s) {
        if (s instanceof EStr e) {
            int h = e.hash;
            return h != 0 ? h : rawCompute(e);
        }
        return hashRawSlow(s);
    }

    /**
     * The String's own hash, {@code nonZero(fmix32(raw ^ length))} ({@code hashFromRaw}): what the
     * value-hash walker mixes after {@code kString} for a non-empty String. For Empty it is
     * {@code finishRaw(RAW_EMPTY, 0)}, but the walker mixes {@code kEmpty} instead.
     */
    public static int hash(Object s) {
        if (s instanceof EStr e) {
            int h = e.hash;
            if (h == 0) {
                h = rawCompute(e);
            }
            return finishRaw(h, e.len);
        }
        return finishRaw(hashRawSlow(s), length(s));
    }

    /** {@code nonZero(fmix32(raw ^ n))}: a String's hash from its raw state and length. */
    public static int finishRaw(int raw, int n) {
        int h = raw ^ n;
        h ^= h >>> 16;
        h *= 0x85ebca6b;
        h ^= h >>> 13;
        h *= 0xc2b2ae35;
        h ^= h >>> 16;
        return h == 0 ? 1 : h;
    }

    /**
     * Continues the raw state {@code state} over the units of {@code s} ({@code Crc32c.hpp}
     * {@code update16}/{@code update8}); {@code crcUpdate(RAW_EMPTY, s) == hashRaw(s)}. Does not
     * read or fill the cache.
     */
    public static int crcUpdate(int state, Object s) {
        if (s instanceof EStr e) {
            return crcRun(state, e);
        }
        Segments it = new Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            state = crcRun(state, e);
        }
        return state;
    }

    /** Continues the raw state {@code state} over one UTF-16 unit {@code u}. */
    public static int crcUnit(int state, int u) {
        return step2(CRC, state, u & 0xFFFF);
    }

    /**
     * {@code crc32c::combine}: the raw state of {@code x ++ y} from {@code a = raw(x)},
     * {@code b = raw(y)} and {@code y}'s length {@code nb} in units (Crc32c.cpp:267-274).
     */
    public static int combineRaw(int a, int b, long nb) {
        int r = a ^ RAW_EMPTY;
        long bits = 16 * nb;
        for (int k = 0; bits != 0; k++, bits >>>= 1) {
            if ((bits & 1) != 0) {
                r = mulmod(r, X2K[k]);
            }
        }
        return r ^ b;
    }

    private static int rawCompute(EStr e) {
        int h = crcRun(RAW_EMPTY, e);
        e.hash = h;
        return h;
    }

    private static int hashRawSlow(Object s) {
        if (s == Empty.INSTANCE) {
            return RAW_EMPTY;
        }
        ERope r = (ERope) s;
        int h = r.hash;
        if (h != 0) {
            return h;
        }
        EStr f = r.flat;
        if (f != null) {
            h = hashRaw(f);
        } else {
            // Compose from the children when both are cached (native rawFill, without recursion);
            // otherwise stream the runs in order.
            int hl = cachedRaw(r.left);
            int hr = cachedRaw(r.right);
            if (hl != 0 && hr != 0) {
                h = combineRaw(hl, hr, length(r.right));
            } else {
                h = crcUpdate(RAW_EMPTY, r);
            }
        }
        r.hash = h;
        return h;
    }

    private static int crcRun(int c, EStr e) {
        return e.a != null ? crcBytes(c, e.a, e.off, e.off + e.len) : crcChars(c, e.w, e.off, e.off + e.len);
    }

    /**
     * Byte-form units {@code b[i, end)}: slicing-by-16 over 8 units (16 stream bytes) a step. The
     * high byte of each unit is 0 and every table maps 0 to 0, so the 6 lookups of high bytes not
     * touched by the register are skipped (10 lookups per 8 units).
     */
    private static int crcBytes(int c, byte[] b, int i, int end) {
        int[] t = CRC;
        for (; i + 8 <= end; i += 8) {
            int x = c ^ ((b[i] & 0xFF) | (b[i + 1] & 0xFF) << 16);
            c = t[15 * 256 + (x & 0xFF)] ^ t[14 * 256 + ((x >>> 8) & 0xFF)] ^ t[13 * 256 + ((x >>> 16) & 0xFF)]
                    ^ t[12 * 256 + (x >>> 24)] ^ t[11 * 256 + (b[i + 2] & 0xFF)] ^ t[9 * 256 + (b[i + 3] & 0xFF)]
                    ^ t[7 * 256 + (b[i + 4] & 0xFF)] ^ t[5 * 256 + (b[i + 5] & 0xFF)]
                    ^ t[3 * 256 + (b[i + 6] & 0xFF)] ^ t[256 + (b[i + 7] & 0xFF)];
        }
        for (; i < end; i++) {
            c = step2(t, c, b[i]);
        }
        return c;
    }

    /** Char-form units {@code w[i, end)}: slicing-by-16 over 8 units a step (Crc32c.cpp step8, doubled). */
    private static int crcChars(int c, char[] w, int i, int end) {
        int[] t = CRC;
        for (; i + 8 <= end; i += 8) {
            int x = c ^ (w[i] | w[i + 1] << 16);
            int u2 = w[i + 2];
            int u3 = w[i + 3];
            int u4 = w[i + 4];
            int u5 = w[i + 5];
            int u6 = w[i + 6];
            int u7 = w[i + 7];
            c = t[15 * 256 + (x & 0xFF)] ^ t[14 * 256 + ((x >>> 8) & 0xFF)] ^ t[13 * 256 + ((x >>> 16) & 0xFF)]
                    ^ t[12 * 256 + (x >>> 24)] ^ t[11 * 256 + (u2 & 0xFF)] ^ t[10 * 256 + (u2 >>> 8)]
                    ^ t[9 * 256 + (u3 & 0xFF)] ^ t[8 * 256 + (u3 >>> 8)] ^ t[7 * 256 + (u4 & 0xFF)]
                    ^ t[6 * 256 + (u4 >>> 8)] ^ t[5 * 256 + (u5 & 0xFF)] ^ t[4 * 256 + (u5 >>> 8)]
                    ^ t[3 * 256 + (u6 & 0xFF)] ^ t[2 * 256 + (u6 >>> 8)] ^ t[256 + (u7 & 0xFF)] ^ t[u7 >>> 8];
        }
        for (; i < end; i++) {
            c = step2(t, c, w[i]);
        }
        return c;
    }

    /** One unit (two stream bytes, little-endian). */
    private static int step2(int[] t, int c, int u) {
        c ^= u;
        return t[256 + (c & 0xFF)] ^ t[(c >>> 8) & 0xFF] ^ (c >>> 16);
    }

    private static final int POLY = 0x82F63B78;
    /** Slicing-by-16 tables, table k at [256k, 256k + 256): t[k][i] = (t[k-1][i] >>> 8) ^ t[0][t[k-1][i] & 0xFF]. */
    private static final int[] CRC = new int[16 * 256];
    /** x^(2^k) mod P, for {@link #combineRaw}. */
    private static final int[] X2K = new int[64];

    static {
        for (int i = 0; i < 256; i++) {
            int c = i;
            for (int k = 0; k < 8; k++) {
                c = (c >>> 1) ^ (POLY & -(c & 1));
            }
            CRC[i] = c;
        }
        for (int i = 0; i < 256; i++) {
            for (int k = 1; k < 16; k++) {
                int prev = CRC[(k - 1) * 256 + i];
                CRC[k * 256 + i] = (prev >>> 8) ^ CRC[prev & 0xFF];
            }
        }
        X2K[0] = 1 << 30;
        for (int k = 1; k < 64; k++) {
            X2K[k] = mulmod(X2K[k - 1], X2K[k - 1]);
        }
    }

    /** a * b mod P, reflected (zlib's multmodp, Crc32c.cpp mulmod). */
    private static int mulmod(int a, int b) {
        if (a == 0) {
            return 0;
        }
        int m = 1 << 31;
        int r = 0;
        while (true) {
            if ((a & m) != 0) {
                r ^= b;
                if ((a & (m - 1)) == 0) {
                    break;
                }
            }
            m >>>= 1;
            b = (b & 1) != 0 ? (b >>> 1) ^ POLY : b >>> 1;
        }
        return r;
    }

    /**
     * Continues a 64-bit FNV-1a state over the units of {@code s} (prime 1099511628211), as
     * {@code Eco_Kernel_Hash_string64} does from {@code 0xcbf29ce484222325 ^ seed}.
     */
    public static long fnv1a64(long h, Object s) {
        if (s == Empty.INSTANCE) {
            return h;
        }
        Segments it = new Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            int i = e.off;
            int end = i + e.len;
            if (e.a != null) {
                byte[] b = e.a;
                for (; i < end; i++) {
                    h = (h ^ b[i]) * 1099511628211L;
                }
            } else {
                char[] w = e.w;
                for (; i < end; i++) {
                    h = (h ^ w[i]) * 1099511628211L;
                }
            }
        }
        return h;
    }
}
