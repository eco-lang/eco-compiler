package eco.kernel.elm;

import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.ByteArrayOutputStream;

/**
 * The elm/url kernel ({@code Elm_Kernel_Url_*}), a port of elm-kernel-cpp/src/url/UrlExports.cpp:
 * JavaScript's {@code encodeURIComponent} and {@code decodeURIComponent} over a UTF-8 copy of the
 * string. The copy is made as {@code StringOps::toStdString} makes it (StringOps.cpp:1538-1600): a
 * surrogate pair is one 4-byte sequence and a lone surrogate its own 3-byte sequence. Not
 * {@code java.net.URLEncoder}/{@code URLDecoder}, which are form encoding (space and {@code +}) and
 * lenient.
 */
public final class Url {
    private Url() {}

    /** {@code StringOps::toStdString}: the UTF-8 of {@code s}, a lone surrogate as 3 bytes (no U+FFFD). */
    static byte[] utf8(java.lang.String s) {
        ByteArrayOutputStream out = new ByteArrayOutputStream(s.length() + 8);
        int n = s.length();
        for (int i = 0; i < n; i++) {
            char c = s.charAt(i);
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n) {
                char c2 = s.charAt(i + 1);
                if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                    int cp = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                    out.write(0xF0 | ((cp >> 18) & 0x07));
                    out.write(0x80 | ((cp >> 12) & 0x3F));
                    out.write(0x80 | ((cp >> 6) & 0x3F));
                    out.write(0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (c < 0x80) {
                out.write(c);
            } else if (c < 0x800) {
                out.write(0xC0 | (c >> 6));
                out.write(0x80 | (c & 0x3F));
            } else {
                out.write(0xE0 | (c >> 12));
                out.write(0x80 | ((c >> 6) & 0x3F));
                out.write(0x80 | (c & 0x3F));
            }
        }
        return out.toByteArray();
    }

    /** {@code shouldEncode} (UrlExports.cpp:36-48): whether byte {@code c} is outside {@code A-Za-z0-9-_.!~*'()}. */
    private static boolean shouldEncode(int c) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            return false;
        }
        switch (c) {
            case '-', '_', '.', '!', '~', '*', '\'', '(', ')' -> {
                return false;
            }
            default -> {
                return true;
            }
        }
    }

    /** {@code hexToInt} (UrlExports.cpp:50-56): the value of a hexadecimal digit, or -1. */
    private static int hexToInt(int c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'A' && c <= 'F') {
            return 10 + (c - 'A');
        }
        if (c >= 'a' && c <= 'f') {
            return 10 + (c - 'a');
        }
        return -1;
    }

    private static final char[] HEX = "0123456789ABCDEF".toCharArray();

    /**
     * {@code percentEncode : String -> String} (UrlExports.cpp:110-126): every byte of the UTF-8 copy
     * outside the unreserved set as {@code %XX}, upper-case hex.
     */
    public static Object percentEncode(Object str) {
        byte[] input = utf8(Rt.str(str));
        StringBuilder sb = new StringBuilder(input.length * 3);
        for (byte b : input) {
            int c = b & 0xFF;
            if (shouldEncode(c)) {
                sb.append('%').append(HEX[c >> 4]).append(HEX[c & 0xF]);
            } else {
                sb.append((char) c);
            }
        }
        return Str.out(sb);
    }

    /**
     * {@code percentDecode : String -> Maybe String} (UrlExports.cpp:128-153): {@code Nothing} for a
     * {@code %} followed by fewer than two bytes or by a non-hex byte, and for decoded bytes that are not
     * strict UTF-8; a {@code +} is kept.
     */
    public static Object percentDecode(Object str) {
        byte[] input = utf8(Rt.str(str));
        ByteArrayOutputStream decoded = new ByteArrayOutputStream(input.length);
        for (int i = 0; i < input.length; i++) {
            if (input[i] == '%') {
                if (i + 2 >= input.length) {
                    return Empty.INSTANCE;
                }
                int high = hexToInt(input[i + 1] & 0xFF);
                int low = hexToInt(input[i + 2] & 0xFF);
                if (high < 0 || low < 0) {
                    return Empty.INSTANCE;
                }
                decoded.write((high << 4) | low);
                i += 2;
            } else {
                decoded.write(input[i]);
            }
        }
        StringBuilder units = utf8ToUtf16(decoded.toByteArray());
        if (units == null) {
            return Empty.INSTANCE;
        }
        return Shapes.custom(0, new Object[] {Str.out(units)});
    }

    /**
     * {@code utf8ToUtf16} (UrlExports.cpp:58-108): strict UTF-8 to UTF-16, or null for an overlong
     * form, an encoded surrogate, a value above U+10FFFF, a bad lead or continuation byte, or a
     * sequence cut off by the end.
     */
    static StringBuilder utf8ToUtf16(byte[] bytes) {
        StringBuilder result = new StringBuilder(bytes.length);
        int i = 0;
        int n = bytes.length;
        while (i < n) {
            int b0 = bytes[i++] & 0xFF;
            int cp;
            if ((b0 & 0x80) == 0) {
                cp = b0;
            } else if ((b0 & 0xE0) == 0xC0) {
                if (i >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
                if (cp < 0x80) {
                    return null;
                }
            } else if ((b0 & 0xF0) == 0xE0) {
                if (i + 1 >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                int b2 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    return null;
                }
            } else if ((b0 & 0xF8) == 0xF0) {
                if (i + 2 >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                int b2 = bytes[i++] & 0xFF;
                int b3 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    return null;
                }
            } else {
                return null;
            }
            if (cp < 0x10000) {
                result.append((char) cp);
            } else {
                cp -= 0x10000;
                result.append((char) (0xD800 | (cp >> 10)));
                result.append((char) (0xDC00 | (cp & 0x3FF)));
            }
        }
        return result;
    }
}
