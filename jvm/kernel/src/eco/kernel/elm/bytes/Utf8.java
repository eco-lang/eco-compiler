package eco.kernel.elm.bytes;

import eco.runtime.Empty;

/**
 * The UTF-8 codec of the Bytes kernel, written by hand because the JDK's differs in both directions:
 * {@code String.getBytes(UTF_8)} writes {@code ?} (one byte) for a lone surrogate where native writes
 * three bytes, and {@code new String(bytes, UTF_8)} substitutes U+FFFD where native decoding fails.
 *
 * <p>Encoding is generalized UTF-8: a valid high-low surrogate pair is one four-byte sequence, and
 * every other UTF-16 unit, a lone surrogate included, is written as its own one- to three-byte
 * sequence ({@code Elm_Kernel_Bytes_getStringWidth} and the {@code ENC_UTF8} case of
 * {@code writeEncoder}, elm-kernel-cpp/src/bytes/BytesExports.cpp:335-390 and :235-292).
 *
 * <p>Decoding is strict ({@code Utf8::scan}, runtime/src/allocator/Utf8.hpp:51-98, which
 * {@code decodeUtf8Bytes}, ElmBytesRuntime.cpp:253, runs first): a truncated sequence, a stray
 * continuation byte or a 0xF8+ lead, an overlong form, a surrogate code point or one above 0x10FFFF
 * fails the whole read. This is eco's deliberate divergence from elm/bytes' lenient JavaScript
 * (test/eco-divergence DecodeStringStrictKernelTest).
 */
public final class Utf8 {
    private Utf8() {}

    /** The UTF-8 width of the String value {@code s} ({@code getStringWidth}, BytesExports.cpp:335-390). */
    public static long width(Object s) {
        if (s == Empty.INSTANCE) {
            return 0;
        }
        String str = (String) s;
        int n = str.length();
        long w = 0;
        for (int i = 0; i < n; i++) {
            char u = str.charAt(i);
            if (u >= 0xD800 && u <= 0xDBFF) {
                if (i + 1 < n) {
                    char lo = str.charAt(i + 1);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        w += 4;
                        i++;
                        continue;
                    }
                }
                w += 3;
            } else if (u >= 0xDC00 && u <= 0xDFFF) {
                w += 3;
            } else if (u < 0x80) {
                w += 1;
            } else if (u < 0x800) {
                w += 2;
            } else {
                w += 3;
            }
        }
        return w;
    }

    /**
     * Writes the String value {@code s} as generalized UTF-8 into {@code buf} at {@code at} and returns
     * the offset after it ({@code writeEncoder}'s {@code ENC_UTF8} case, BytesExports.cpp:235-292).
     */
    public static int encodeInto(Object s, byte[] buf, int at) {
        if (s == Empty.INSTANCE) {
            return at;
        }
        String str = (String) s;
        int n = str.length();
        int o = at;
        for (int i = 0; i < n; i++) {
            char ch = str.charAt(i);
            if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < n) {
                char lo = str.charAt(i + 1);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    int cp = 0x10000 + ((ch - 0xD800) << 10) + (lo - 0xDC00);
                    buf[o++] = (byte) (0xF0 | ((cp >> 18) & 0x07));
                    buf[o++] = (byte) (0x80 | ((cp >> 12) & 0x3F));
                    buf[o++] = (byte) (0x80 | ((cp >> 6) & 0x3F));
                    buf[o++] = (byte) (0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (ch < 0x80) {
                buf[o++] = (byte) ch;
            } else if (ch < 0x800) {
                buf[o++] = (byte) (0xC0 | ((ch >> 6) & 0x1F));
                buf[o++] = (byte) (0x80 | (ch & 0x3F));
            } else {
                buf[o++] = (byte) (0xE0 | ((ch >> 12) & 0x0F));
                buf[o++] = (byte) (0x80 | ((ch >> 6) & 0x3F));
                buf[o++] = (byte) (0x80 | (ch & 0x3F));
            }
        }
        return o;
    }

    /**
     * Decodes {@code len} bytes of {@code a} from {@code from} as strict UTF-8 and returns the String
     * value (Empty for {@code len} 0), or null when the bytes are not strictly valid
     * ({@code decodeUtf8Bytes}, ElmBytesRuntime.cpp:253-330, with {@code Utf8::scan}'s checks in its
     * order, Utf8.hpp:51-98). The range must lie inside {@code a}; no byte outside it is read.
     */
    public static Object decode(byte[] a, int from, int len) {
        if (len == 0) {
            return Empty.INSTANCE;
        }
        char[] out = new char[len]; // never more UTF-16 units than bytes
        int n = 0;
        int i = 0;
        while (i < len) {
            int c = a[from + i] & 0xFF;
            if ((c & 0x80) == 0) {
                out[n++] = (char) c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                if (i + 1 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                if ((c2 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x1F) << 6) | (c2 & 0x3F);
                if (cp < 0x80) {
                    return null; // overlong
                }
                out[n++] = (char) cp;
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                if (i + 2 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                int c3 = a[from + i + 2] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x0F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
                if (cp < 0x800) {
                    return null; // overlong
                }
                if (cp >= 0xD800 && cp <= 0xDFFF) {
                    return null; // surrogate
                }
                out[n++] = (char) cp;
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                if (i + 3 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                int c3 = a[from + i + 2] & 0xFF;
                int c4 = a[from + i + 3] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80 || (c4 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x07) << 18) | ((c2 & 0x3F) << 12) | ((c3 & 0x3F) << 6) | (c4 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    return null;
                }
                int v = cp - 0x10000;
                out[n++] = (char) (0xD800 + (v >> 10));
                out[n++] = (char) (0xDC00 + (v & 0x3FF));
                i += 4;
            } else {
                return null; // a stray continuation byte or a 0xF8+ lead
            }
        }
        return new String(out, 0, n);
    }
}
