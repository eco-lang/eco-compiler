package eco.kernel.elm.bytes;

import eco.runtime.DebugRender;
import eco.runtime.Empty;
import eco.runtime.StructuralValue;
import java.util.Arrays;

/**
 * A non-empty elm/bytes {@code Bytes} value: {@code length} bytes of {@code data} from {@code offset}.
 * The empty Bytes is never an {@code ElmBytes}: it is {@link Empty#INSTANCE}, as natively it is the
 * Empty constant ({@code alloc::emptyBytes()}, runtime/src/allocator/HeapHelpers.hpp:224-227; no
 * ByteBuffer of length 0 is ever allocated, HEAP_071). Every producer goes through {@link #of} or
 * {@link #slice}, which return Empty for zero bytes.
 *
 * <p>Immutable once published: nothing writes {@code data} after the constructor returns, so a slice
 * may share its parent's array, as natively a {@code ByteBufferSlice} shares its base's bytes
 * ({@code makeByteBufferSlice}, HeapHelpers.hpp:2267-2304). A slice of a slice refers to the root
 * array directly, so a slice never refers to another slice (as natively).
 *
 * <p>Equality ({@link #equals}) is by content, as natively ({@code eqHelp},
 * elm-kernel-cpp/src/core/Utils.cpp:610-616); Bytes is not {@code comparable} in Elm, so there is no
 * ordering. The untyped debug printer shows {@code <N bytes>} through {@link DebugRender}
 * ({@code print_value}'s ByteBuffer case, runtime/src/allocator/RuntimeExports.cpp:3754-3758).
 *
 * <p>This is also the API other kernels (HTTP bodies, files, sockets) use to make and read Bytes:
 * {@link #wrap} takes ownership of an array the caller never writes again, {@link #copyOf} copies,
 * {@link #width}, {@link #byteAt} and {@link #toByteArray} read any Bytes value (Empty included).
 */
public final class ElmBytes implements DebugRender, StructuralValue {
    private final byte[] data;
    private final int offset;
    private final int length;

    private ElmBytes(byte[] data, int offset, int length) {
        this.data = data;
        this.offset = offset;
        this.length = length;
    }

    /**
     * The Bytes value of {@code data[offset .. offset+length)}, sharing {@code data}: Empty for zero
     * bytes. The caller gives up the array: nothing may write it afterwards.
     */
    static Object of(byte[] data, int offset, int length) {
        return length == 0 ? Empty.INSTANCE : new ElmBytes(data, offset, length);
    }

    /**
     * The Bytes value holding all of {@code data}, which the caller hands over and never writes again;
     * Empty for a zero-length array.
     */
    public static Object wrap(byte[] data) {
        return of(data, 0, data.length);
    }

    /** The Bytes value holding a copy of {@code data[offset .. offset+length)}; Empty for zero bytes. */
    public static Object copyOf(byte[] data, int offset, int length) {
        return length == 0 ? Empty.INSTANCE : new ElmBytes(Arrays.copyOfRange(data, offset, offset + length), 0, length);
    }

    /** The width of the Bytes value {@code v} (Empty or an {@code ElmBytes}). */
    public static int width(Object v) {
        return v == Empty.INSTANCE ? 0 : ((ElmBytes) v).length;
    }

    /** Byte {@code i} (unsigned, 0..255) of the Bytes value {@code v}; {@code i} must be in range. */
    public static int byteAt(Object v, int i) {
        ElmBytes b = (ElmBytes) v;
        return b.data[b.offset + i] & 0xFF;
    }

    /** A fresh copy of the bytes of the Bytes value {@code v}. */
    public static byte[] toByteArray(Object v) {
        if (v == Empty.INSTANCE) {
            return new byte[0];
        }
        ElmBytes b = (ElmBytes) v;
        return Arrays.copyOfRange(b.data, b.offset, b.offset + b.length);
    }

    /** Copies all bytes of the Bytes value {@code v} to {@code dst} at {@code at}. */
    public static void copyTo(Object v, byte[] dst, int at) {
        if (v != Empty.INSTANCE) {
            ElmBytes b = (ElmBytes) v;
            System.arraycopy(b.data, b.offset, dst, at, b.length);
        }
    }

    /** The number of bytes (at least 1). */
    public int length() {
        return length;
    }

    // Package-private raw access for the readers in this package.
    byte[] array() {
        return data;
    }

    int arrayOffset() {
        return offset;
    }

    /**
     * The bytes {@code [from, from+count)} of {@code src} (in range, {@code count > 0}) as a Bytes value,
     * as {@code makeByteBufferSlice} (HeapHelpers.hpp:2267-2304) makes it: a copy below
     * {@link #SLICE_MIN_LEN} bytes, otherwise a slice sharing the array.
     */
    static Object slice(ElmBytes src, int from, int count) {
        if (count == 0) {
            return Empty.INSTANCE;
        }
        int start = src.offset + from;
        if (count < SLICE_MIN_LEN) {
            return new ElmBytes(Arrays.copyOfRange(src.data, start, start + count), 0, count);
        }
        return new ElmBytes(src.data, start, count);
    }

    /** {@code MAKE_BYTEBUFFER_SLICE_MIN_LEN} (HeapHelpers.hpp:2255). */
    static final int SLICE_MIN_LEN = 32;

    /** Content equality ({@code eqHelp}'s ByteBuffer case, Utils.cpp:610-616). */
    public boolean contentEquals(ElmBytes o) {
        return length == o.length
                && Arrays.equals(data, offset, offset + length, o.data, o.offset, o.offset + o.length);
    }

    /** Elm's {@code ==} on Bytes: by content (eco.runtime.StructuralValue; Utils.cpp:610-616). */
    @Override
    public boolean structEquals(Object o) {
        return o instanceof ElmBytes b && contentEquals(b);
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof ElmBytes b && contentEquals(b);
    }

    @Override
    public int hashCode() {
        int h = 1;
        for (int i = 0; i < length; i++) {
            h = 31 * h + data[offset + i];
        }
        return h;
    }

    /** {@code <N bytes>}, as the native untyped printer shows a ByteBuffer (RuntimeExports.cpp:3754-3758). */
    @Override
    public String debugRender() {
        return "<" + length + " bytes>";
    }

    @Override
    public String toString() {
        return debugRender();
    }
}
