package eco.kernel.system.io.httpclient;

import java.nio.charset.StandardCharsets;

/**
 * The text model of the HTTP clients: libcurl handles bytes, so every string that crosses into
 * {@link CurlEasy} (URL, method, header lines) is a <em>byte string</em>, a Java String whose chars
 * are 0..255, one per byte (ISO-8859-1). The kernels turn Elm text into such strings as the native
 * {@code StringOps::toStdString} does (UTF-8 with a lone surrogate as its own three-byte sequence), and
 * turn received bytes back into Elm text as {@code allocStringFromUTF8} does
 * (runtime/src/allocator/HeapHelpers.hpp:489-550): leniently, never failing.
 */
public final class ByteText {
    private ByteText() {}

    /** The UTF-8 bytes of {@code s}, a lone surrogate as three bytes, as a byte string. */
    public static String fromText(String s) {
        boolean ascii = true;
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                ascii = false;
                break;
            }
        }
        if (ascii) {
            return s;
        }
        return latin1(utf8(s));
    }

    /** The UTF-8 bytes of {@code s}, a lone surrogate as three bytes (generalized UTF-8). */
    public static byte[] utf8(String s) {
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream(s.length() + 8);
        int n = s.length();
        for (int i = 0; i < n; i++) {
            char ch = s.charAt(i);
            if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < n) {
                char lo = s.charAt(i + 1);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    int cp = 0x10000 + ((ch - 0xD800) << 10) + (lo - 0xDC00);
                    out.write(0xF0 | ((cp >> 18) & 0x07));
                    out.write(0x80 | ((cp >> 12) & 0x3F));
                    out.write(0x80 | ((cp >> 6) & 0x3F));
                    out.write(0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (ch < 0x80) {
                out.write(ch);
            } else if (ch < 0x800) {
                out.write(0xC0 | ((ch >> 6) & 0x1F));
                out.write(0x80 | (ch & 0x3F));
            } else {
                out.write(0xE0 | ((ch >> 12) & 0x0F));
                out.write(0x80 | ((ch >> 6) & 0x3F));
                out.write(0x80 | (ch & 0x3F));
            }
        }
        return out.toByteArray();
    }

    /** The byte string of {@code b}. */
    public static String latin1(byte[] b) {
        return new String(b, StandardCharsets.ISO_8859_1);
    }

    /** The bytes of byte string {@code s}. */
    public static byte[] bytes(String s) {
        return s.getBytes(StandardCharsets.ISO_8859_1);
    }

    /** The text of the UTF-8 byte string {@code s}, decoded leniently ({@link #decode(byte[])}). */
    public static String toText(String s) {
        boolean ascii = true;
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                ascii = false;
                break;
            }
        }
        return ascii ? s : decode(bytes(s));
    }

    /**
     * {@code allocStringFromUTF8}'s decoding: a byte that cannot start a sequence is dropped,
     * continuation bytes are not checked, a sequence cut off by the end of the input takes its missing
     * bytes as zero, and a value above 0x10FFFF is dropped.
     */
    public static String decode(byte[] u) {
        StringBuilder sb = new StringBuilder(u.length);
        int i = 0;
        int n = u.length;
        while (i < n) {
            int c = u[i] & 0xFF;
            int cp;
            if ((c & 0x80) == 0) {
                cp = c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                cp = (c & 0x1F) << 6;
                if (i + 1 < n) {
                    cp |= u[i + 1] & 0x3F;
                }
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                cp = (c & 0x0F) << 12;
                if (i + 1 < n) {
                    cp |= (u[i + 1] & 0x3F) << 6;
                }
                if (i + 2 < n) {
                    cp |= u[i + 2] & 0x3F;
                }
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                cp = (c & 0x07) << 18;
                if (i + 1 < n) {
                    cp |= (u[i + 1] & 0x3F) << 12;
                }
                if (i + 2 < n) {
                    cp |= (u[i + 2] & 0x3F) << 6;
                }
                if (i + 3 < n) {
                    cp |= u[i + 3] & 0x3F;
                }
                i += 4;
            } else {
                i += 1;
                continue;
            }
            if (cp <= 0xFFFF) {
                sb.append((char) cp);
            } else if (cp <= 0x10FFFF) {
                cp -= 0x10000;
                sb.append((char) (0xD800 | (cp >> 10)));
                sb.append((char) (0xDC00 | (cp & 0x3FF)));
            }
        }
        return sb.toString();
    }
}
