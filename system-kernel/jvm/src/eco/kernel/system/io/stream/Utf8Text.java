package eco.kernel.system.io.stream;

import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Text at the byte edges of the platform kernels (phase-5 decision H7): Elm Strings ({@code Empty},
 * {@link EStr}, {@code ERope}) to UTF-8 bytes and back without a {@code java.lang.String} in between.
 *
 * <p>Encoding is native {@code StringOps::toStdString} (runtime/src/allocator/StringOps.cpp:1538-1599):
 * a valid high-low surrogate pair is one 4-byte sequence and every other unit, a lone surrogate
 * included, its own 1-3 byte sequence (generalized UTF-8). Native flattens a rope first; here a rope is
 * walked leaf by leaf ({@link EStrs.Segments}) without flattening, a high surrogate ending one leaf
 * pairing with a low surrogate starting the next, so the bytes are the flat string's.
 *
 * <p>Decoding is native {@code alloc::allocStringFromUTF8} (runtime/src/allocator/HeapHelpers.hpp:488-556,
 * {@link EStrs#fromUtf8}): lenient, never failing. All-ASCII input becomes the byte form; with
 * {@link #decodeOwned} a freshly read array the caller gives up is used as the String's own storage.
 *
 * <p>A {@code java.lang.String} argument (a literal of generated code, phase-5 step A) is converted once
 * at entry ({@link Rt#estr}).
 */
public final class Utf8Text {
    private Utf8Text() {}

    /** An owned array is kept as the String's storage only when at most this share of it is unused. */
    private static final int OWN_SLACK_SHIFT = 3;

    // ============================================================================================
    // Elm String -> UTF-8
    // ============================================================================================

    /** The UTF-8 width of the Elm String {@code s} as {@link #encode} writes it. */
    public static long width(Object s) {
        s = Rt.estr(s);
        if (s instanceof EStr e) {
            if (e.isByteForm()) {
                return e.length();
            }
            long r = wideWidth(e, -1);
            return (r & WIDTH_MASK) + (r > WIDTH_MASK ? 3 : 0);
        }
        if (s == Empty.INSTANCE) {
            return 0;
        }
        if (EStrs.isByteForm(s)) {
            return EStrs.length(s); // a rope of byte-form leaves only: one byte a unit, no walk
        }
        long w = 0;
        int hi = -1;
        EStrs.Segments it = new EStrs.Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            if (e.isByteForm()) {
                if (hi >= 0) {
                    w += 3;
                    hi = -1;
                }
                w += e.length();
            } else {
                long r = wideWidth(e, hi);
                w += r & WIDTH_MASK;
                hi = (int) (r >>> 40) - 1;
            }
        }
        return hi >= 0 ? w + 3 : w;
    }

    private static final long WIDTH_MASK = (1L << 40) - 1;

    /**
     * The width of a char-form run after a pending high surrogate {@code hi} (or -1). Returns the width in
     * the low 40 bits and, above them, 1 + a high surrogate ending the run and left pending (0 for none),
     * which the caller counts as a pair or a lone unit once it sees what follows.
     */
    private static long wideWidth(EStr e, int hi) {
        char[] p = e.wideArray();
        int i = e.offset();
        int end = i + e.length();
        long w = 0;
        if (hi >= 0) {
            int c = p[i];
            if (c >= 0xDC00 && c <= 0xDFFF) {
                w += 4;
                i++;
            } else {
                w += 3;
            }
            hi = -1;
        }
        for (; i < end; i++) {
            int c = p[i];
            if (c < 0x80) {
                w += 1;
            } else if (c < 0x800) {
                w += 2;
            } else if (c >= 0xD800 && c <= 0xDBFF) {
                if (i + 1 < end) {
                    int c2 = p[i + 1];
                    if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                        w += 4;
                        i++;
                        continue;
                    }
                    w += 3;
                } else {
                    hi = c;
                }
            } else {
                w += 3;
            }
        }
        return w | ((long) (hi + 1) << 40);
    }

    /** The UTF-8 bytes of the Elm String {@code s} in a fresh array of exactly their length. */
    public static byte[] encode(Object s) {
        s = Rt.estr(s);
        if (s instanceof EStr e && e.isByteForm()) {
            int o = e.offset();
            return Arrays.copyOfRange(e.asciiArray(), o, o + e.length());
        }
        long n = width(s);
        if (n > Integer.MAX_VALUE - 16) {
            throw new OutOfMemoryError("String too long for UTF-8 output: " + n + " bytes");
        }
        byte[] out = new byte[(int) n];
        encodeInto(s, out, 0);
        return out;
    }

    /**
     * Writes the UTF-8 bytes of the Elm String {@code s} into {@code dst} at {@code pos} (room for
     * {@link #width} bytes) and returns the position after them.
     */
    public static int encodeInto(Object s, byte[] dst, int pos) {
        s = Rt.estr(s);
        if (s instanceof EStr e) {
            return encodeRun(e, dst, pos, -1, true);
        }
        if (s == Empty.INSTANCE) {
            return pos;
        }
        int k = pos;
        int hi = -1;
        EStrs.Segments it = new EStrs.Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            if (e.isByteForm()) {
                if (hi >= 0) {
                    k = put3(dst, k, hi);
                    hi = -1;
                }
                int len = e.length();
                System.arraycopy(e.asciiArray(), e.offset(), dst, k, len);
                k += len;
            } else {
                long r = encodeWide(e, dst, k, hi);
                k = (int) r;
                hi = (int) (r >>> 32) - 1;
            }
        }
        return hi >= 0 ? put3(dst, k, hi) : k;
    }

    /** One flat run, the last of the string when {@code last} (a final high surrogate is then written). */
    private static int encodeRun(EStr e, byte[] dst, int pos, int hi, boolean last) {
        if (e.isByteForm()) {
            int len = e.length();
            System.arraycopy(e.asciiArray(), e.offset(), dst, pos, len);
            return pos + len;
        }
        long r = encodeWide(e, dst, pos, hi);
        int k = (int) r;
        int h = (int) (r >>> 32) - 1;
        return h >= 0 && last ? put3(dst, k, h) : k;
    }

    /**
     * Encodes a char-form run after a pending high surrogate {@code hi} (or -1). Returns the position after
     * the bytes written in the low 32 bits and, above them, 1 + a high surrogate ending the run and left
     * pending (0 for none).
     */
    private static long encodeWide(EStr e, byte[] dst, int pos, int hi) {
        char[] p = e.wideArray();
        int i = e.offset();
        int end = i + e.length();
        int k = pos;
        if (hi >= 0) {
            int c2 = p[i];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                k = put4(dst, k, hi, c2);
                i++;
            } else {
                k = put3(dst, k, hi);
            }
        }
        int pending = -1;
        for (; i < end; i++) {
            int c = p[i];
            if (c < 0x80) {
                dst[k++] = (byte) c;
            } else if (c < 0x800) {
                dst[k++] = (byte) (0xC0 | (c >> 6));
                dst[k++] = (byte) (0x80 | (c & 0x3F));
            } else if (c >= 0xD800 && c <= 0xDBFF) {
                if (i + 1 < end) {
                    int c2 = p[i + 1];
                    if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                        k = put4(dst, k, c, c2);
                        i++;
                    } else {
                        k = put3(dst, k, c);
                    }
                } else {
                    pending = c;
                }
            } else {
                k = put3(dst, k, c);
            }
        }
        return (k & 0xFFFFFFFFL) | ((long) (pending + 1) << 32);
    }

    private static int put3(byte[] dst, int k, int c) {
        dst[k] = (byte) (0xE0 | (c >> 12));
        dst[k + 1] = (byte) (0x80 | ((c >> 6) & 0x3F));
        dst[k + 2] = (byte) (0x80 | (c & 0x3F));
        return k + 3;
    }

    private static int put4(byte[] dst, int k, int hi, int lo) {
        int cp = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
        dst[k] = (byte) (0xF0 | (cp >> 18));
        dst[k + 1] = (byte) (0x80 | ((cp >> 12) & 0x3F));
        dst[k + 2] = (byte) (0x80 | ((cp >> 6) & 0x3F));
        dst[k + 3] = (byte) (0x80 | (cp & 0x3F));
        return k + 4;
    }

    /**
     * The byte string (one ISO-8859-1 char per byte) of the UTF-8 of {@code s}, for kernels whose Java-side
     * text model is bytes (HTTP heads): an ASCII run converts with one copy.
     */
    public static String byteString(Object s) {
        s = Rt.estr(s);
        if (s instanceof EStr e && e.isByteForm()) {
            return new String(e.asciiArray(), e.offset(), e.length(), StandardCharsets.ISO_8859_1);
        }
        return new String(encode(s), StandardCharsets.ISO_8859_1);
    }

    // ============================================================================================
    // UTF-8 -> Elm String
    // ============================================================================================

    /** {@code allocStringFromUTF8} of {@code b[off, off+n)}, copying ({@link EStrs#fromUtf8}). */
    public static Object decode(byte[] b, int off, int n) {
        return EStrs.fromUtf8(b, off, n);
    }

    /** {@code allocStringFromUTF8} of all of {@code b}, copying. */
    public static Object decode(byte[] b) {
        return EStrs.fromUtf8(b, 0, b.length);
    }

    /**
     * {@code allocStringFromUTF8} of {@code b[0, n)}, where {@code b} is a fresh array the caller gives up
     * (it is never read or written again by anyone else): all-ASCII input becomes a byte-form String over
     * {@code b} itself, without a copy, unless most of the array would be unused; anything else is decoded
     * as {@link #decode}.
     */
    public static Object decodeOwned(byte[] b, int n) {
        if (n == 0) {
            return Empty.INSTANCE;
        }
        if (n < 2 || b.length - n > (b.length >>> OWN_SLACK_SHIFT) || !ascii(b, n)) {
            return EStrs.fromUtf8(b, 0, n);
        }
        return EStrs.ownAscii(b, 0, n);
    }

    /** {@link #decodeOwned(byte[], int)} of the whole array. */
    public static Object decodeOwned(byte[] b) {
        return decodeOwned(b, b.length);
    }

    /**
     * {@code allocStringFromUTF8} of the bytes of the byte string {@code s} (one char per byte, all below
     * 0x100), without a Java String in between: one copy for ASCII text.
     */
    public static Object fromByteString(String s) {
        return s.isEmpty() ? Empty.INSTANCE : decodeOwned(s.getBytes(StandardCharsets.ISO_8859_1));
    }

    private static boolean ascii(byte[] b, int n) {
        for (int i = 0; i < n; i++) {
            if (b[i] < 0) {
                return false;
            }
        }
        return true;
    }
}
