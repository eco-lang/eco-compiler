package eco.kernel.elm;

import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/url kernel ({@code Elm_Kernel_Url_*}), a port of elm-kernel-cpp/src/url/UrlExports.cpp:
 * JavaScript's {@code encodeURIComponent} and {@code decodeURIComponent} over a UTF-8 copy of the
 * string. The copy is made as {@code StringOps::toStdString} makes it (StringOps.cpp:1538-1600;
 * {@link EStrs#toUtf8}): a surrogate pair is one 4-byte sequence and a lone surrogate its own
 * 3-byte sequence. No {@code java.lang.String} in between (phase 5, H7). Not
 * {@code java.net.URLEncoder}/{@code URLDecoder}, which are form encoding (space and {@code +}) and
 * lenient.
 */
public final class Url {
    private Url() {}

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

    private static final byte[] HEX = "0123456789ABCDEF".getBytes(java.nio.charset.StandardCharsets.US_ASCII);

    /**
     * {@code percentEncode : String -> String} (UrlExports.cpp:110-126): every byte of the UTF-8 copy
     * ({@link EStrs#toUtf8}, a lone surrogate as its own 3-byte sequence) outside the unreserved set
     * as {@code %XX}, upper-case hex. The result is ASCII, built straight in the byte form.
     */
    public static Object percentEncode(Object str) {
        byte[] input = EStrs.toUtf8(Rt.estr(str));
        int n = input.length;
        int extra = 0;
        for (byte b : input) {
            if (shouldEncode(b & 0xFF)) {
                extra += 2;
            }
        }
        byte[] out = new byte[n + extra];
        int k = 0;
        for (byte b : input) {
            int c = b & 0xFF;
            if (shouldEncode(c)) {
                out[k++] = '%';
                out[k++] = HEX[c >> 4];
                out[k++] = HEX[c & 0xF];
            } else {
                out[k++] = (byte) c;
            }
        }
        return EStrs.ownAscii(out, 0, k);
    }

    /**
     * {@code percentDecode : String -> Maybe String} (UrlExports.cpp:128-153): {@code Nothing} for a
     * {@code %} followed by fewer than two bytes or by a non-hex byte, and for decoded bytes that are
     * not strict UTF-8 ({@code utf8ToUtf16}, UrlExports.cpp:58-108, which rejects what
     * {@link EStrs#fromUtf8Strict} rejects: overlong forms, encoded surrogates, values above
     * U+10FFFF, bad lead or continuation bytes, truncation); a {@code +} is kept.
     */
    public static Object percentDecode(Object str) {
        byte[] input = EStrs.toUtf8(Rt.estr(str));
        int n = input.length;
        byte[] decoded = new byte[n];
        int k = 0;
        for (int i = 0; i < n; i++) {
            if (input[i] == '%') {
                if (i + 2 >= n) {
                    return Empty.INSTANCE;
                }
                int high = hexToInt(input[i + 1] & 0xFF);
                int low = hexToInt(input[i + 2] & 0xFF);
                if (high < 0 || low < 0) {
                    return Empty.INSTANCE;
                }
                decoded[k++] = (byte) ((high << 4) | low);
                i += 2;
            } else {
                decoded[k++] = input[i];
            }
        }
        Object units = EStrs.fromUtf8Strict(decoded, 0, k);
        if (units == null) {
            return Empty.INSTANCE;
        }
        return Shapes.customO(0, units);
    }
}
