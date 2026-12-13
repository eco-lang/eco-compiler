package eco.kernel.elm.bytes;

import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;

/**
 * The primitive reads of {@code Bytes.Decode} (elm-kernel-cpp/src/bytes/BytesExports.cpp:503-630).
 *
 * <p>Each takes the buffer and an offset and returns {@code Tuple2(newOffset, value)}, the offset
 * first, built with the typed tuple factories ({@code Tuple2JJ}, {@code Tuple2JD}, {@code Tuple2JO}):
 * no box. A read that would go past the end, or that has a negative offset or length, or
 * ({@link #string}) malformed UTF-8, throws {@link DecodeFailure#INSTANCE} instead of returning
 * ({@code decoderNothing}, :513-515). Bounds are checked without overflow for any 64-bit offset and
 * length, as the native {@code size_t} sums do.
 *
 * <p>Multi-byte numbers are assembled from the requested byte order directly, which is what native's
 * memcpy plus {@code bswap} on its little-endian host computes. Signed reads sign-extend the 8-, 16- or
 * 32-bit pattern; unsigned reads zero-extend it.
 */
public final class Reads {
    private Reads() {}

    /** Returns {@code bytes} as an {@code ElmBytes} when {@code width} bytes from {@code offset} lie in it, else fails the read. */
    private static ElmBytes need(Object bytes, long offset, long width) {
        int len = ElmBytes.width(bytes);
        if (offset < 0 || width < 0 || offset > len || width > len - offset) {
            throw DecodeFailure.INSTANCE;
        }
        return (ElmBytes) bytes; // width > 0 here, so not Empty
    }

    private static int u8(ElmBytes b, long at) {
        return b.array()[b.arrayOffset() + (int) at] & 0xFF;
    }

    private static int raw16(ElmBytes b, long at, boolean le) {
        int x = u8(b, at);
        int y = u8(b, at + 1);
        return le ? x | (y << 8) : (x << 8) | y;
    }

    private static int raw32(ElmBytes b, long at, boolean le) {
        int x0 = u8(b, at);
        int x1 = u8(b, at + 1);
        int x2 = u8(b, at + 2);
        int x3 = u8(b, at + 3);
        return le ? x0 | (x1 << 8) | (x2 << 16) | (x3 << 24) : (x0 << 24) | (x1 << 16) | (x2 << 8) | x3;
    }

    private static long raw64(ElmBytes b, long at, boolean le) {
        long v = 0;
        for (int k = 0; k < 8; k++) {
            long x = u8(b, at + k);
            v |= le ? x << (8 * k) : x << (56 - 8 * k);
        }
        return v;
    }

    /** {@code isLittleEndian} (BytesExports.cpp:67-70): the Bool {@code True} means little-endian. */
    private static boolean isLE(Object isLE) {
        return isLE == Boolean.TRUE;
    }

    /** The read's result {@code (newOffset, value)} of two Ints, built typed (no box; JVM phase 4 G9). */
    private static Tuple2 result(long newOffset, long value) {
        return Shapes.tuple2JJ(newOffset, value);
    }

    /** {@code Elm_Kernel_Bytes_read_i8} (:517-522). */
    public static Object i8(Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 1);
        return result(offset + 1, (byte) u8(b, offset));
    }

    /** {@code Elm_Kernel_Bytes_read_u8} (:524-528). */
    public static Object u8(Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 1);
        return result(offset + 1, u8(b, offset));
    }

    /** {@code Elm_Kernel_Bytes_read_i16} (:532-541). */
    public static Object i16(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 2);
        return result(offset + 2, (short) raw16(b, offset, isLE(isLE)));
    }

    /** {@code Elm_Kernel_Bytes_read_i32} (:543-552). */
    public static Object i32(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 4);
        return result(offset + 4, raw32(b, offset, isLE(isLE)));
    }

    /** {@code Elm_Kernel_Bytes_read_u16} (:554-562). */
    public static Object u16(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 2);
        return result(offset + 2, raw16(b, offset, isLE(isLE)));
    }

    /** {@code Elm_Kernel_Bytes_read_u32} (:564-572). */
    public static Object u32(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 4);
        return result(offset + 4, Integer.toUnsignedLong(raw32(b, offset, isLE(isLE))));
    }

    /** {@code Elm_Kernel_Bytes_read_f32} (:574-584): the raw bits as a float, widened to a Float. */
    public static Object f32(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 4);
        double v = Float.intBitsToFloat(raw32(b, offset, isLE(isLE)));
        return Shapes.tuple2JD(offset + 4, v);
    }

    /** {@code Elm_Kernel_Bytes_read_f64} (:586-596). */
    public static Object f64(Object isLE, Object bytes, long offset) {
        ElmBytes b = need(bytes, offset, 8);
        double v = Double.longBitsToDouble(raw64(b, offset, isLE(isLE)));
        return Shapes.tuple2JD(offset + 8, v);
    }

    /**
     * {@code Elm_Kernel_Bytes_read_bytes} (:598-607): {@code length} bytes from {@code offset} as a new
     * Bytes value, a slice for 32 bytes and more, a copy below ({@code makeByteBufferSlice}); Empty for
     * a length of 0, which (unlike {@link #string}) is still bounds-checked.
     */
    public static Object bytes(long length, Object bytes, long offset) {
        int len = ElmBytes.width(bytes);
        if (offset < 0 || length < 0 || offset > len || length > len - offset) {
            throw DecodeFailure.INSTANCE;
        }
        Object slice = length == 0 ? Empty.INSTANCE : ElmBytes.slice((ElmBytes) bytes, (int) offset, (int) length);
        return Shapes.tuple2JO(offset + length, slice);
    }

    /**
     * {@code Elm_Kernel_Bytes_read_string} (:609-630): {@code length} bytes from {@code offset} decoded
     * as strict UTF-8 ({@link Utf8#decode}). A length of 0 gives the empty String at any offset, with
     * no bounds check (:612-614), so {@code (offset, "")} even past the end or at a negative offset.
     */
    public static Object string(long length, Object bytes, long offset) {
        if (length == 0) {
            return Shapes.tuple2JO(offset, Empty.INSTANCE);
        }
        ElmBytes b = need(bytes, offset, length);
        Object s = Utf8.decode(b.array(), b.arrayOffset() + (int) offset, (int) length);
        if (s == null) {
            throw DecodeFailure.INSTANCE;
        }
        return Shapes.tuple2JO(offset + length, s);
    }
}
