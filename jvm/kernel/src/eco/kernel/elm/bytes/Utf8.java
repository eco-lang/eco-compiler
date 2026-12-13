package eco.kernel.elm.bytes;

import eco.runtime.EStrs;
import eco.runtime.Rt;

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
 *
 * <p>Phase 5 (H7): Strings are read and built in place through {@link EStrs} ({@code utf8Length},
 * {@code writeUtf8}, {@code fromUtf8Strict}): no {@code java.lang.String} in between, and an
 * all-ASCII decode goes straight to the byte form without an intermediate {@code char[]}.
 */
public final class Utf8 {
    private Utf8() {}

    /** The UTF-8 width of the String value {@code s} ({@code getStringWidth}, BytesExports.cpp:335-390). */
    public static long width(Object s) {
        return EStrs.utf8Length(Rt.estr(s));
    }

    /**
     * Writes the String value {@code s} as generalized UTF-8 into {@code buf} at {@code at} and returns
     * the offset after it ({@code writeEncoder}'s {@code ENC_UTF8} case, BytesExports.cpp:235-292).
     */
    public static int encodeInto(Object s, byte[] buf, int at) {
        return EStrs.writeUtf8(Rt.estr(s), buf, at);
    }

    /**
     * Decodes {@code len} bytes of {@code a} from {@code from} as strict UTF-8 and returns the String
     * value (Empty for {@code len} 0), or null when the bytes are not strictly valid
     * ({@code decodeUtf8Bytes}, ElmBytesRuntime.cpp:253-330, with {@code Utf8::scan}'s checks,
     * Utf8.hpp:51-98; {@link EStrs#fromUtf8Strict}). The range must lie inside {@code a}; no byte
     * outside it is read.
     */
    public static Object decode(byte[] a, int from, int len) {
        return EStrs.fromUtf8Strict(a, from, len);
    }
}
