package eco.kernel.io.http;

import eco.kernel.elm.bytes.Utf8;
import eco.runtime.Empty;
import java.nio.charset.StandardCharsets;

/** Conversions between Elm/Java text and the byte strings the HTTP server keeps (see {@link H1Wire}). */
public final class HttpText {
    private HttpText() {}

    /**
     * The UTF-8 bytes of an Elm String value, a lone surrogate written in its 3-byte form, as native
     * {@code StringOps::toStdString} does (the Bytes kernel's generalized UTF-8).
     */
    public static byte[] utf8(Object elmString) {
        if (elmString == Empty.INSTANCE) {
            return new byte[0];
        }
        byte[] out = new byte[(int) Utf8.width(elmString)];
        Utf8.encodeInto(elmString, out, 0);
        return out;
    }

    /** The byte string of an Elm String value (its generalized UTF-8 bytes as ISO-8859-1 chars). */
    public static String byteString(Object elmString) {
        return new String(utf8(elmString), StandardCharsets.ISO_8859_1);
    }

    /** The byte string of a Java string. */
    public static String toByteString(String javaString) {
        return byteString(javaString.isEmpty() ? Empty.INSTANCE : javaString);
    }

    /**
     * The Java text of a byte string decoded as UTF-8 the way native {@code allocStringFromUTF8} does
     * (runtime/src/allocator/HeapHelpers.hpp:490-560): a byte that cannot start a sequence is dropped, continuation
     * bytes are not checked, a sequence cut off by the end reads its missing bytes as zero, and a value above
     * 0x10FFFF is dropped.
     */
    public static String decodeLenient(String bytes) {
        int n = bytes.length();
        boolean ascii = true;
        for (int i = 0; i < n; i++) {
            if (bytes.charAt(i) >= 0x80) {
                ascii = false;
                break;
            }
        }
        if (ascii) {
            return bytes;
        }
        StringBuilder sb = new StringBuilder(n);
        int i = 0;
        while (i < n) {
            int c = bytes.charAt(i) & 0xFF;
            int cp;
            if ((c & 0x80) == 0) {
                cp = c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                cp = (c & 0x1F) << 6;
                if (i + 1 < n) {
                    cp |= bytes.charAt(i + 1) & 0x3F;
                }
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                cp = (c & 0x0F) << 12;
                if (i + 1 < n) {
                    cp |= (bytes.charAt(i + 1) & 0x3F) << 6;
                }
                if (i + 2 < n) {
                    cp |= bytes.charAt(i + 2) & 0x3F;
                }
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                cp = (c & 0x07) << 18;
                if (i + 1 < n) {
                    cp |= (bytes.charAt(i + 1) & 0x3F) << 12;
                }
                if (i + 2 < n) {
                    cp |= (bytes.charAt(i + 2) & 0x3F) << 6;
                }
                if (i + 3 < n) {
                    cp |= bytes.charAt(i + 3) & 0x3F;
                }
                i += 4;
            } else {
                i += 1;
                continue;
            }
            if (cp <= 0xFFFF) {
                sb.append((char) cp);
            } else if (cp <= 0x10FFFF) {
                sb.appendCodePoint(cp);
            }
        }
        return sb.toString();
    }

    /** The Elm String value of a byte string ({@code allocStringFromUTF8}). */
    public static Object elm(String bytes) {
        String s = decodeLenient(bytes);
        return s.isEmpty() ? Empty.INSTANCE : s;
    }
}
