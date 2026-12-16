package eco.runtime;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.CharBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Objects;
import java.util.zip.CRC32C;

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
    /**
     * Native {@code kStringHashSlotMinUnits} (Heap.hpp:1186): {@link #equal} consults cached hashes
     * of Strings at least this long, and a String built from parts gets a composed hash when it is
     * at least this long; the unhashed short parts of one build may hold at most this many units
     * (native {@code BuildHashConfig::shortBudget}, StringOps.hpp:522).
     */
    static final int HASH_MIN = 32;
    /**
     * Native {@code string_append_rope_min} and {@code string_flatten_limit} (AllocatorCommon.hpp:130-134):
     * native {@code ++} copies (and composes the hash of every part, hashing unknown ones,
     * StringOps.hpp:582-596) when both parts are below the first and the result at most the second,
     * and otherwise makes a rope whose hash is composed only from known parts (StringOps.cpp:186-200).
     * The JVM's {@code ++} makes ropes from 1,025 units (H4), but gives them native's hash.
     */
    static final int NATIVE_ROPE_MIN = 16 * 1024;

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
                    EStr r = new EStr(out, 0, n);
                    if (n >= HASH_MIN) {
                        r.hash = composeTwo(a, b, a.len, b.len, true);
                    }
                    return r;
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
        int ly = length(y);
        int n = lengthSum(lx, ly);
        // Native's policy for the hash of the result (StringOps.hpp:582-596, StringOps.cpp:186-200).
        boolean unknown = Math.max(lx, ly) < NATIVE_ROPE_MIN && n <= CONCAT_COPY_MAX;
        return join2(x, y, lx, n, n >= HASH_MIN ? composeTwo(x, y, lx, ly, unknown) : 0);
    }

    /**
     * {@code x ++ y} (both non-empty, {@code lx} = length(x), {@code n} the total) given the raw
     * hash state {@code raw} (0: none): one flat copy up to {@link #APPEND_COPY_MAX} units (byte
     * form when all ASCII), else a rope node.
     */
    private static Object join2(Object x, Object y, int lx, int n, int raw) {
        if (n <= APPEND_COPY_MAX) {
            EStr r;
            if (isByteForm(x) && isByteForm(y)) {
                byte[] out = new byte[n];
                fill(x, out, null, 0);
                fill(y, out, null, lx);
                r = new EStr(out, 0, n);
            } else {
                char[] out = new char[n];
                int or = fill(x, null, out, 0) | fill(y, null, out, lx);
                r = or < 0x80 ? narrow(out, 0, n) : new EStr(out, 0, n);
            }
            r.hash = raw;
            return r;
        }
        ERope r = rope(x, y, n);
        r.hash = raw;
        return r;
    }

    /**
     * The raw hash state of {@code x ++ y} given at build (native policy 4: {@code ComposeCheck},
     * {@code partRaw}, {@code composeRaw}, StringOps.cpp:37-83), or 0 (not given). It composes when
     * a part is long ({@link #HASH_MIN} units or more) or already hashed, and the unhashed short
     * parts hold at most {@link #HASH_MIN} units; a long unhashed part is hashed (its cache filled)
     * only with {@code unknown}, else nothing composes. Never flattens.
     */
    static int composeTwo(Object x, Object y, int lx, int ly, boolean unknown) {
        int hx = cachedRaw(x);
        int hy = cachedRaw(y);
        boolean anchor = false;
        int shortUnits = 0;
        if (hx != 0 || lx >= HASH_MIN) {
            anchor = true;
            if (hx == 0 && !unknown) {
                return 0;
            }
        } else {
            shortUnits = lx;
        }
        if (hy != 0 || ly >= HASH_MIN) {
            anchor = true;
            if (hy == 0 && !unknown) {
                return 0;
            }
        } else {
            shortUnits += ly;
        }
        if (!anchor || shortUnits > HASH_MIN) {
            return 0;
        }
        if (hx == 0) {
            hx = hashRaw(x);
        }
        return composeRaw(hx, y, hy, ly);
    }

    /**
     * raw(x ++ y) from raw(x) = {@code hx}, {@code y}, its cached raw state {@code hy} (0 when not
     * known) and its length: native {@code composeRaw}/{@code crc32c::combine}. A flat {@code y} of
     * up to {@link #CRC_ON_MAX} units, or any flat one whose state is not known, is read on from
     * {@code hx} instead: the same number (CRC algebra), and cheaper than the combine's
     * multiplications or hashing {@code y} first. 0 when {@code hx} is 0 (not known).
     */
    static int composeRaw(int hx, Object y, int hy, int ly) {
        if (hx == 0) {
            return 0;
        }
        if (y instanceof EStr e && (hy == 0 || ly <= CRC_ON_MAX)) {
            return crcRun(hx, e);
        }
        if (hy == 0) {
            hy = hashRaw(y);
        }
        return combineRaw(hx, hy, ly);
    }

    /** {@link #composeRaw}: a known part up to this long is read rather than combined (measured). */
    static final int CRC_ON_MAX = 128;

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
            EStr r = new EStr(out, 0, out.length);
            if (out.length >= HASH_MIN) {
                r.hash = consRaw(r, s, len);
            }
            return r;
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
        EStr r = or < 0x80 ? narrow(out, 0, out.length) : new EStr(out, 0, out.length);
        if (out.length >= HASH_MIN) {
            r.hash = consRaw(r, s, len);
        }
        return r;
    }

    /**
     * The raw hash state given to {@code cons c s} = {@code r} (native {@code cons},
     * StringOps.hpp:1902-1913): composed when {@code s} is long or hashed, the Char's units read
     * from the start of {@code r}; else 0.
     */
    private static int consRaw(EStr r, Object s, int len) {
        int hs = cachedRaw(s);
        if (hs == 0 && len < HASH_MIN) {
            return 0;
        }
        int k = r.len - len;
        int h = RAW_EMPTY;
        for (int i = 0; i < k; i++) {
            h = crcUnit(h, r.unitAt(i));
        }
        if (hs == 0) {
            hs = hashRaw(s);
        }
        return composeRaw(h, s, hs, len);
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
        for (Object p = list; p instanceof Cons c; ) {
            // A chunk run (JVM phase 6 K7, ListChunk) is read by index: no view per element.
            ListChunk ch = c.chunk();
            int r = ch == null ? 1 : ch.run();
            for (int k = 0; k < r; k++) {
                if (withSep && !first) {
                    if (n == parts.length) {
                        parts = Arrays.copyOf(parts, n * 2);
                    }
                    parts[n++] = sep;
                }
                first = false;
                Object h = ch == null ? c.head() : ch.headAt(k);
                if (h != Empty.INSTANCE) {
                    if (n == parts.length) {
                        parts = Arrays.copyOf(parts, n * 2);
                    }
                    parts[n++] = h;
                }
            }
            p = ch == null ? c.tail() : ch.next();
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
            int raw = n >= HASH_MIN ? composeParts(parts, from, to) : 0;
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
                EStr r = new EStr(out, 0, n);
                r.hash = raw;
                return r;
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
            EStr r = or < 0x80 ? narrow(out, 0, n) : new EStr(out, 0, n);
            r.hash = raw;
            return r;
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
                st[sp - 2] = merge(st[sp - 2], st[sp - 1]);
                st[--sp] = null;
            }
        }
        while (sp >= 2) {
            st[sp - 2] = merge(st[sp - 2], st[sp - 1]);
            st[--sp] = null;
        }
        return st[0];
    }

    /**
     * Two parts of {@link #concatArray}'s balanced rope: copied as {@link #append} does, or a rope
     * node, whose hash composes only from known parts, as native {@code buildBalancedRope} makes its
     * nodes with {@code makeRope} (StringOps.cpp:186-200, 585-626): no part is hashed here.
     */
    private static Object merge(Object x, Object y) {
        int lx = length(x);
        int ly = length(y);
        int n = lengthSum(lx, ly);
        return join2(x, y, lx, n, n >= HASH_MIN ? composeTwo(x, y, lx, ly, false) : 0);
    }

    /**
     * The raw hash state given to {@link #concatArray}'s copy of the parts {@code parts[from, to)}
     * of total length {@code n} (native {@code concat}, StringOps.cpp:673-689: compose when a part
     * is long or hashed and the unhashed short parts hold at most {@link #HASH_MIN} units, hashing
     * unknown long parts), or 0.
     */
    private static int composeParts(Object[] parts, int from, int to) {
        boolean anchor = false;
        int shortUnits = 0;
        for (int i = from; i < to; i++) {
            Object p = parts[i];
            if (p == Empty.INSTANCE) {
                continue;
            }
            int lp = length(p);
            if (lp >= HASH_MIN || cachedRaw(p) != 0) {
                anchor = true;
            } else {
                shortUnits += lp;
                if (shortUnits > HASH_MIN) {
                    return 0;
                }
            }
        }
        if (!anchor) {
            return 0;
        }
        int r = RAW_EMPTY;
        for (int i = from; i < to && r != 0; i++) {
            Object p = parts[i];
            if (p != Empty.INSTANCE) {
                int lp = length(p);
                int hp = cachedRaw(p);
                if (hp == 0 && lp >= HASH_MIN) {
                    hp = hashRaw(p);
                }
                r = composeRaw(r, p, hp, lp);
            }
        }
        return r;
    }

    // ============================================================================================
    // Equality and ordering
    // ============================================================================================

    /**
     * {@link #compare}: byte-form runs shorter than this go on in a scalar loop, longer ones through
     * {@code Arrays.compare}. It is the JDK's own limit: {@code ArraysSupport.mismatch} compares fewer than
     * 8 bytes one at a time too, but behind two range checks, and from 8 on reads 8 bytes at once, which a
     * per-unit loop cannot match on keys that differ at a varying position.
     */
    static final int SHORT_BYTES = 8;
    /** {@link #compare}: as {@link #SHORT_BYTES} for char-form runs (the JDK's limit is 4 chars). */
    static final int SHORT_CHARS = 4;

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
                // Byte-form runs. Under 8 units a scalar loop (Arrays.equals loops byte by byte there
                // too, after its range checks and a call); otherwise the vectorised compare. A first- and
                // last-unit check before it was measured: faster on unequal keys of equal length, but
                // 1-1.5 ns slower on equal keys, the common case (hash-bucket hits, Dict lookups that hit).
                int i = a.off;
                int j = b.off;
                if (n < 8) {
                    for (int k = 0; k < n; k++) {
                        if (p[i + k] != q[j + k]) {
                            return false;
                        }
                    }
                    return true;
                }
                if (n >= HASH_MIN && differ(a.hash, b.hash)) {
                    return false;
                }
                return Arrays.equals(p, i, i + n, q, j, j + n);
            }
            return equalUnits(a, b);
        }
        return equalSlow(x, y);
    }

    /** Equal-length runs not both in the byte form. */
    private static boolean equalUnits(EStr a, EStr b) {
        if (differ(a.hash, b.hash)) {
            return false;
        }
        return regionEq(a, 0, b, 0, a.len);
    }

    /** Whether two cached raw hash states are both known and differ (HEAP_088(d)). */
    private static boolean differ(int ha, int hb) {
        return ha != 0 && hb != 0 && ha != hb;
    }

    private static boolean equalSlow(Object x, Object y) {
        if (x == Empty.INSTANCE || y == Empty.INSTANCE) {
            return false;
        }
        if (length(x) != length(y)) {
            return false;
        }
        if (differ(cachedRaw(x), cachedRaw(y))) {
            return false;
        }
        EStr a = flatOf(x);
        EStr b = flatOf(y);
        return regionEq(a, 0, b, 0, a.len);
    }

    /** The cached raw hash state of a non-empty String (a rope's, else its flat copy's), or 0. */
    static int cachedRaw(Object x) {
        if (x instanceof EStr e) {
            return e.hash;
        }
        ERope r = (ERope) x;
        int h = r.hash;
        if (h == 0) {
            EStr f = r.flat;
            if (f != null) {
                h = f.hash;
            }
        }
        return h;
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
        return p != null ? mismatchMixed(p, i, u, j, n) < 0 : mismatchMixed(q, j, v, i, n) < 0;
    }

    /** {@link #mismatchMixed}: runs up to this long are compared by a scalar loop, longer ones in chunks of this size. */
    static final int MIXED_CHUNK = 256;

    /**
     * The index of the first unit in {@code [0, n)} at which the byte-form units {@code p[i, i+n)}
     * and the char-form units {@code u[j, j+n)} differ, or -1. Long runs are widened a chunk at a
     * time into a scratch {@code char[]} (a loop C2 vectorises) and compared with the vectorised
     * {@code Arrays.mismatch}, instead of one unit at a time (string-eq-mixed: a rope or UTF-8
     * String against a UTF-16 one).
     */
    static int mismatchMixed(byte[] p, int i, char[] u, int j, int n) {
        if (n <= MIXED_CHUNK) {
            for (int k = 0; k < n; k++) {
                if (p[i + k] != u[j + k]) {
                    return k;
                }
            }
            return -1;
        }
        char[] tmp = new char[MIXED_CHUNK];
        for (int k = 0; k < n; k += MIXED_CHUNK) {
            int c = Math.min(MIXED_CHUNK, n - k);
            int src = i + k;
            for (int q = 0; q < c; q++) {
                tmp[q] = (char) p[src + q];
            }
            int d = Arrays.mismatch(tmp, 0, c, u, j + k, j + k + c);
            if (d >= 0) {
                return k + d;
            }
        }
        return -1;
    }

    /**
     * Ordering by unsigned UTF-16 units, first difference wins, a proper prefix first, Empty
     * before everything else (StringOps.hpp:2179-2230): an unclamped sign, to be tested against 0.
     */
    public static int compare(Object x, Object y) {
        if (x == y) {
            return 0;
        }
        if (x instanceof EStr a && y instanceof EStr b) {
            byte[] p = a.a;
            byte[] q = b.a;
            if (p != null && q != null) {
                // Byte-form runs. Every byte is below 0x80, so the difference of the first unequal pair,
                // else of the lengths, is exactly what Arrays.compare returns (Byte.compare subtracts):
                // the raw result does not depend on the path. The first unit settles most keys; runs
                // shorter than SHORT_BYTES then go on in a scalar loop, longer ones through Arrays.compare.
                int i = a.off;
                int dj = b.off - i;
                int d = p[i] - q[i + dj];
                if (d != 0) {
                    return d;
                }
                int al = a.len;
                int bl = b.len;
                int n = Math.min(al, bl);
                if (n < SHORT_BYTES) {
                    for (int k = i + 1, e = i + n; k < e; k++) {
                        d = p[k] - q[k + dj];
                        if (d != 0) {
                            return d;
                        }
                    }
                    return al - bl;
                }
                return Arrays.compare(p, i, i + al, q, b.off, b.off + bl);
            }
            return compareUnits(a, b);
        }
        return compareSlow(x, y);
    }

    private static int compareUnits(EStr a, EStr b) {
        char[] v = a.w;
        char[] u = b.w;
        int n = Math.min(a.len, b.len);
        if (v != null && u != null) {
            if (n >= SHORT_CHARS) {
                return Arrays.compare(v, a.off, a.off + a.len, u, b.off, b.off + b.len);
            }
            // Short char-form runs: scalar, the same raw result as Arrays.compare (Character.compare).
            int i = a.off;
            int j = b.off;
            for (int k = 0; k < n; k++) {
                int d = v[i + k] - u[j + k];
                if (d != 0) {
                    return d;
                }
            }
            return a.len - b.len;
        }
        int k = a.a != null ? mismatchMixed(a.a, a.off, u, b.off, n) : mismatchMixed(b.a, b.off, v, a.off, n);
        return k >= 0 ? a.unitAt(k) - b.unitAt(k) : a.len - b.len;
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
        if (n >= EStrView.VIEW_MIN) {
            return EStrView.indexOf(h, nd, m, from);
        }
        return h.a != null ? searchBytes(h, nd, m, from, n - m) : searchChars(h, nd, m, from, n - m);
    }

    /**
     * {@link #indexOf} by the block filter ({@link #searchBytes}/{@link #searchChars}) without a
     * view, for {@code 0 <= from <= length(h) - m}.
     */
    static int search(EStr h, EStr nd, int m, int from) {
        int last = h.len - m;
        return h.a != null ? searchBytes(h, nd, m, from, last) : searchChars(h, nd, m, from, last);
    }

    /**
     * The haystack positions a block filter of {@link #searchBytes}/{@link #searchChars} tests at
     * once: from {@link #SEARCH_BLOCK_MIN}, doubled after each block where the filtered unit does
     * not occur up to {@link #SEARCH_BLOCK_MAX}, and back to the minimum after one where it does
     * (so dense matches cost short block walks and sparse ones long vector runs).
     */
    static final int SEARCH_BLOCK_MIN = 128;
    static final int SEARCH_BLOCK_MAX = 1024;
    /**
     * A block whose filter fired is walked in sub-blocks of this many positions, each filtered
     * again, so a long block with one candidate costs one short walk (measured with fixed blocks
     * of 128, 256 and 512, growing blocks with and without the sub-block filter: this is best
     * over the ten string-search contains/indexes/split workloads, /tmp/jvm5/srch).
     */
    static final int SEARCH_SUB = 64;
    /** Positions walked one by one before the block filter starts (measured: string-html-scan, indexes). */
    static final int SEARCH_HEAD = 32;
    /**
     * Blocks whose filter fired without a match before the filter moves to the needle's last unit;
     * then consecutive such blocks on the last unit before the rest of the search goes to the
     * first+last pair filter ({@link #pairBytes}/{@link #pairChars}).
     */
    static final int SEARCH_SWITCH = 4;
    /**
     * The positions the first+last pair filter tests at once: from this, doubled after each block
     * without a pair up to {@link #PAIR_BLOCK_MAX}, back to this after one with a pair, whose
     * sub-blocks of this size are filtered again (measured with fixed blocks of 256 to 2,048:
     * 116-130, 91-106, 82-97 and 79-95 us/MiB on dense first and last units, so longer is better
     * while the filter stays clean; plans/jvm-phase6-02-string-search.md "As built").
     */
    static final int PAIR_BLOCK = 256;
    /** The longest block of the pair filter ({@link #PAIR_BLOCK}). */
    static final int PAIR_BLOCK_MAX = 2048;

    /**
     * {@link #indexOf} in a byte-form haystack {@code h} for the needle {@code nd} of {@code m >= 1}
     * units, from position {@code from} to {@code last = length(h) - m}, as native
     * {@code forEachUnitMatch} (StringOps.hpp:906-954): a candidate is a position where the
     * needle's first and last units both match, and only there are the units between compared; a
     * needle whose first or last unit is not ASCII cannot occur. Native filters 64 positions a step
     * with SIMD compares; plain Java has no such intrinsic, so a block of positions (sized as
     * {@link #SEARCH_BLOCK_MIN} says) is first tested for one unit of the needle by a branch-free
     * minimum that C2 vectorises ({@link #noUnit(byte[], int, int, int)}), and only a block where
     * it occurs is walked, by sub-blocks of {@link #SEARCH_SUB} filtered the same way.
     * The unit tested is the first, and becomes the last after {@link #SEARCH_SWITCH} blocks where
     * it occurred without a match (a needle starting with a frequent unit).
     */
    private static int searchBytes(EStr h, EStr nd, int m, int from, int last) {
        int f = nd.unitAt(0);
        int off = m - 1;
        int l = nd.unitAt(off);
        if (f >= 0x80 || l >= 0x80) {
            return -1;
        }
        byte[] b = h.a;
        int o = h.off;
        int i = o + from;
        int end = o + last;
        // A match close to the start (dense matches, String.indexes resuming after the last) is
        // found by the scalar walk before any block is filtered.
        int head = i + Math.min(end + 1 - i, SEARCH_HEAD);
        int r = scanBytes(h, nd, i, head, f, l);
        if (r >= 0 || head > end) {
            return r;
        }
        i = head;
        int j = 0;
        int u = f;
        int miss = 0;
        int blk = SEARCH_BLOCK_MIN;
        while (end - i >= SEARCH_BLOCK_MIN - 1) {
            if (end - i < blk - 1) {
                blk = SEARCH_BLOCK_MIN;
            }
            if (noUnit(b, i + j, blk, u)) {
                i += blk;
                blk = Math.min(blk << 1, SEARCH_BLOCK_MAX);
                if (j != 0) {
                    miss = 0;
                }
            } else {
                int p = firedBytes(h, nd, i, blk, j, u, f, l);
                if (p >= 0) {
                    return p;
                }
                i += blk;
                blk = SEARCH_BLOCK_MIN;
                if (++miss == SEARCH_SWITCH && off != 0) {
                    if (j != 0 || f == l) {
                        return pairBytes(h, nd, i, end);
                    }
                    j = off;
                    u = l;
                    miss = 0;
                }
            }
        }
        return scanBytes(h, nd, i, end + 1, f, l);
    }

    /**
     * The first match in a block of {@code blk} positions from array index {@code i} whose filter
     * (unit {@code u} at offset {@code j}) fired, or -1: each sub-block of {@link #SEARCH_SUB}
     * where {@code u} occurs is walked by {@link #scanBytes} (out of line so the search loop
     * stays under HotSpot's 325-byte inlining limit).
     */
    private static int firedBytes(EStr h, EStr nd, int i, int blk, int j, int u, int f, int l) {
        byte[] b = h.a;
        for (int q = i, e = i + blk; q < e; q += SEARCH_SUB) {
            if (!noUnit(b, q + j, SEARCH_SUB, u)) {
                int p = scanBytes(h, nd, q, q + SEARCH_SUB, f, l);
                if (p >= 0) {
                    return p;
                }
            }
        }
        return -1;
    }

    /**
     * The first match of {@code nd} (first unit {@code f}, last {@code l}) in {@code h} at an
     * array index in {@code [i, e)}, as a position in {@code h}, or -1: a scalar walk testing the
     * first and last units, then the units between.
     */
    private static int scanBytes(EStr h, EStr nd, int i, int e, int f, int l) {
        byte[] b = h.a;
        int m = nd.len;
        int off = m - 1;
        int o = h.off;
        for (; i < e; i++) {
            if (b[i] == f && b[i + off] == l && (m <= 2 || regionEq(h, i - o + 1, nd, 1, m - 2))) {
                return i - o;
            }
        }
        return -1;
    }

    /** {@link #searchBytes} for a char-form haystack. */
    private static int searchChars(EStr h, EStr nd, int m, int from, int last) {
        int f = nd.unitAt(0);
        int off = m - 1;
        int l = nd.unitAt(off);
        char[] w = h.w;
        int o = h.off;
        int i = o + from;
        int end = o + last;
        // A match close to the start (dense matches, String.indexes resuming after the last) is
        // found by the scalar walk before any block is filtered.
        int head = i + Math.min(end + 1 - i, SEARCH_HEAD);
        int r = scanChars(h, nd, i, head, f, l);
        if (r >= 0 || head > end) {
            return r;
        }
        i = head;
        int j = 0;
        int u = f;
        int miss = 0;
        int blk = SEARCH_BLOCK_MIN;
        while (end - i >= SEARCH_BLOCK_MIN - 1) {
            if (end - i < blk - 1) {
                blk = SEARCH_BLOCK_MIN;
            }
            if (noUnit(w, i + j, blk, (short) u)) {
                i += blk;
                blk = Math.min(blk << 1, SEARCH_BLOCK_MAX);
                if (j != 0) {
                    miss = 0;
                }
            } else {
                int p = firedChars(h, nd, i, blk, j, u, f, l);
                if (p >= 0) {
                    return p;
                }
                i += blk;
                blk = SEARCH_BLOCK_MIN;
                if (++miss == SEARCH_SWITCH && off != 0) {
                    if (j != 0 || f == l) {
                        return pairChars(h, nd, i, end);
                    }
                    j = off;
                    u = l;
                    miss = 0;
                }
            }
        }
        return scanChars(h, nd, i, end + 1, f, l);
    }

    /**
     * The first match in a block of {@code blk} positions from array index {@code i} whose filter
     * (unit {@code u} at offset {@code j}) fired, or -1: each sub-block of {@link #SEARCH_SUB}
     * where {@code u} occurs is walked by {@link #scanChars} (out of line so the search loop
     * stays under HotSpot's 325-byte inlining limit).
     */
    private static int firedChars(EStr h, EStr nd, int i, int blk, int j, int u, int f, int l) {
        char[] w = h.w;
        for (int q = i, e = i + blk; q < e; q += SEARCH_SUB) {
            if (!noUnit(w, q + j, SEARCH_SUB, (short) u)) {
                int p = scanChars(h, nd, q, q + SEARCH_SUB, f, l);
                if (p >= 0) {
                    return p;
                }
            }
        }
        return -1;
    }

    /**
     * The first match of {@code nd} (first unit {@code f}, last {@code l}) in {@code h} at an
     * array index in {@code [i, e)}, as a position in {@code h}, or -1: a scalar walk testing the
     * first and last units, then the units between.
     */
    private static int scanChars(EStr h, EStr nd, int i, int e, int f, int l) {
        char[] w = h.w;
        int m = nd.len;
        int off = m - 1;
        int o = h.off;
        for (; i < e; i++) {
            if (w[i] == f && w[i + off] == l && (m <= 2 || regionEq(h, i - o + 1, nd, 1, m - 2))) {
                return i - o;
            }
        }
        return -1;
    }

    /**
     * Whether none of the {@code n} bytes from {@code b[i]} is {@code u} (both below
     * 0x80, so every xor is non-negative). A minimum over the block, without a branch, which C2
     * vectorises (an early-exit loop it does not).
     */
    private static boolean noUnit(byte[] b, int i, int n, int u) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, b[k] ^ u);
        }
        return acc != 0;
    }

    /**
     * Whether none of the {@code n} units from {@code w[i]} is {@code u}. The units are
     * read as signed shorts (C2 vectorises this form, not the unsigned char's), so each xor lies in
     * [-0x8000, 0x7FFF] and is 0 exactly for an equal unit; the minimum of its absolute value finds one.
     */
    private static boolean noUnit(char[] w, int i, int n, short u) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, Math.abs((short) w[k] ^ u));
        }
        return acc != 0;
    }

    /**
     * The rest of a {@link #searchBytes} from array index {@code i} to {@code end} (inclusive), by
     * the first+last pair filter: a block of positions (sized as {@link #PAIR_BLOCK} says) is walked only when some
     * position in it has both the needle's first unit and, {@code m - 1} units on, its last. Used
     * once both single-unit filters keep firing without a match (a needle whose first and last
     * units are both dense, such as {@code |zzz|} in text with {@code |} every 32 units).
     */
    private static int pairBytes(EStr h, EStr nd, int i, int end) {
        byte[] b = h.a;
        int off = nd.len - 1;
        int f = nd.unitAt(0);
        int l = nd.unitAt(off);
        int blk = PAIR_BLOCK;
        while (end - i >= PAIR_BLOCK - 1) {
            if (end - i < blk - 1) {
                blk = PAIR_BLOCK;
            }
            if (noPair(b, i, blk, off, f, l)) {
                i += blk;
                blk = Math.min(blk << 1, PAIR_BLOCK_MAX);
                continue;
            }
            for (int q = i, e = i + blk; q < e; q += PAIR_BLOCK) {
                if (!noPair(b, q, PAIR_BLOCK, off, f, l)) {
                    int p = scanBytes(h, nd, q, q + PAIR_BLOCK, f, l);
                    if (p >= 0) {
                        return p;
                    }
                }
            }
            i += blk;
            blk = PAIR_BLOCK;
        }
        return scanBytes(h, nd, i, end + 1, f, l);
    }

    /** {@link #pairBytes} for a char-form haystack. */
    private static int pairChars(EStr h, EStr nd, int i, int end) {
        char[] w = h.w;
        int off = nd.len - 1;
        int f = nd.unitAt(0);
        int l = nd.unitAt(off);
        int blk = PAIR_BLOCK;
        while (end - i >= PAIR_BLOCK - 1) {
            if (end - i < blk - 1) {
                blk = PAIR_BLOCK;
            }
            if (noPair(w, i, blk, off, (short) f, (short) l)) {
                i += blk;
                blk = Math.min(blk << 1, PAIR_BLOCK_MAX);
                continue;
            }
            for (int q = i, e = i + blk; q < e; q += PAIR_BLOCK) {
                if (!noPair(w, q, PAIR_BLOCK, off, (short) f, (short) l)) {
                    int p = scanChars(h, nd, q, q + PAIR_BLOCK, f, l);
                    if (p >= 0) {
                        return p;
                    }
                }
            }
            i += blk;
            blk = PAIR_BLOCK;
        }
        return scanChars(h, nd, i, end + 1, f, l);
    }

    /**
     * Whether no position {@code k} of the {@code n} from {@code b[i]} has
     * {@code b[k] == f} and {@code b[k + off] == l} (both below 0x80, so each xor is non-negative
     * and their OR is 0 exactly at a pair): a branch-free minimum C2 vectorises.
     */
    private static boolean noPair(byte[] b, int i, int n, int off, int f, int l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, (b[k] ^ f) | (b[k + off] ^ l));
        }
        return acc != 0;
    }

    /**
     * {@link #noPair(byte[], int, int, int, int, int)} for units read as signed shorts (as
     * {@link #noUnit(char[], int, int, short)}): each xor lies in [-0x8000, 0x7FFF], their OR is 0
     * exactly at a pair, and its absolute value is never negative.
     */
    private static boolean noPair(char[] w, int i, int n, int off, short f, short l) {
        int acc = 1;
        for (int k = i, e = i + n; k < e; k++) {
            acc = Math.min(acc, Math.abs(((short) w[k] ^ f) | ((short) w[k + off] ^ l)));
        }
        return acc != 0;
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
        return rawFill((ERope) s);
    }

    /**
     * A rope's raw state, cached in the node (ValueHash.cpp:140-156 {@code rawFill}): from its flat
     * copy if it has one; else, below the saturated height, composed from its children's, which are
     * filled too (recursion bounded by the height, at most {@link ERope#HEIGHT_MAX} levels, as
     * native); a saturated rope (no bound on its depth) is read leaf by leaf without recursion.
     */
    private static int rawFill(ERope r) {
        int h = r.hash;
        if (h != 0) {
            return h;
        }
        EStr f = r.flat;
        if (f != null) {
            h = hashRaw(f);
        } else if ((r.meta & 0xFF) < ERope.HEIGHT_MAX) {
            Object x = r.left;
            Object y = r.right;
            int hx = x instanceof EStr e ? hashRaw(e) : rawFill((ERope) x);
            int hy = y instanceof EStr e ? e.hash : rawFill((ERope) y);
            h = composeRaw(hx, y, hy, length(y));
            if (h == 0) {
                h = crcUpdate(RAW_EMPTY, r);
            }
        } else {
            h = crcUpdate(RAW_EMPTY, r);
        }
        r.hash = h;
        return h;
    }

    private static int crcRun(int c, EStr e) {
        int n = e.len;
        byte[] a = e.a;
        if (n >= (a != null ? CRC_WIDE_BYTES_MIN : CRC_WIDE_CHARS_MIN) && (c == RAW_EMPTY || n >= CRC_WIDE_COMBINE_MIN)) {
            int r = crcWide(e);
            return c == RAW_EMPTY ? r : combineRaw(c, r, n);
        }
        return a != null ? crcBytes(c, a, e.off, e.off + n) : crcChars(c, e.w, e.off, e.off + n);
    }

    /**
     * Runs from this many units are hashed through the JDK's {@code CRC32C} intrinsic over the
     * units widened to little-endian byte pairs ({@link #crcWide}); shorter ones with the tables.
     * Measured (/tmp/jvm5/srch/crc): the char form 0.18-0.25 ns a unit from 200 units against the
     * tables' 0.7; the byte form, which must widen each byte, wins only on long runs (0.18 against
     * 0.52 at 8,000 units, no gain at 1,024).
     */
    static final int CRC_WIDE_CHARS_MIN = 256;
    static final int CRC_WIDE_BYTES_MIN = 4096;
    /** A run continuing a state other than {@link #RAW_EMPTY} is hashed wide, then combined, from this length. */
    static final int CRC_WIDE_COMBINE_MIN = 4096;
    /** Units widened at a time by {@link #crcWide}. */
    private static final int CRC_WIDE_CHUNK = 2048;

    /** The raw state of the units of {@code e} from {@link #RAW_EMPTY}, by the {@code CRC32C} intrinsic. */
    private static int crcWide(EStr e) {
        int n = e.len;
        int ch = Math.min(n, CRC_WIDE_CHUNK);
        byte[] out = new byte[2 * ch];
        CharBuffer view = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).asCharBuffer();
        char[] w = e.w;
        int off = e.off;
        char[] tmp = null;
        if (w == null) {
            tmp = new char[ch];
        }
        CRC32C crc = new CRC32C();
        for (int k = 0; k < n; k += ch) {
            int m = Math.min(ch, n - k);
            if (tmp != null) {
                byte[] a = e.a;
                for (int q = 0; q < m; q++) {
                    tmp[q] = (char) a[off + k + q];
                }
                view.put(0, tmp, 0, m);
            } else {
                view.put(0, w, off + k, m);
            }
            crc.update(out, 0, 2 * m);
        }
        return ~(int) crc.getValue();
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
