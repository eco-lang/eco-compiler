package eco.kernel.eco;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.bytes.R2Access;
import eco.runtime.Empty;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteOrder;

/**
 * R2 prototype: the bytes-span helpers a fused encoder calls on the JVM (cursor = long write position,
 * buffer = the ElmBytes being filled, Empty for 0 bytes). See /tmp/jvm6/R2/proto/tools/rewrite_spans.py.
 */
public final class R2span {
    private R2span() {}

    private static final VarHandle I16LE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I16BE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.BIG_ENDIAN);
    private static final VarHandle I32LE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I32BE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.BIG_ENDIAN);
    private static final VarHandle F32LE = MethodHandles.byteArrayViewVarHandle(float[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle F32BE = MethodHandles.byteArrayViewVarHandle(float[].class, ByteOrder.BIG_ENDIAN);
    private static final VarHandle F64LE = MethodHandles.byteArrayViewVarHandle(double[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle F64BE = MethodHandles.byteArrayViewVarHandle(double[].class, ByteOrder.BIG_ENDIAN);

    /** eco.span.alloc (bytes): a fresh zeroed buffer of {@code n} bytes; Empty for 0 (HEAP_071). */
    public static Object alloc(int n) {
        return ElmBytes.wrap(new byte[n]);
    }

    public static long putU8(Object b, long pos, long v) {
        R2Access.array(b)[(int) pos] = (byte) v;
        return pos + 1;
    }

    public static long putU16LE(Object b, long pos, long v) {
        I16LE.set(R2Access.array(b), (int) pos, (short) v);
        return pos + 2;
    }

    public static long putU16BE(Object b, long pos, long v) {
        I16BE.set(R2Access.array(b), (int) pos, (short) v);
        return pos + 2;
    }

    public static long putU32LE(Object b, long pos, long v) {
        I32LE.set(R2Access.array(b), (int) pos, (int) v);
        return pos + 4;
    }

    public static long putU32BE(Object b, long pos, long v) {
        I32BE.set(R2Access.array(b), (int) pos, (int) v);
        return pos + 4;
    }

    public static long putF32LE(Object b, long pos, double v) {
        F32LE.set(R2Access.array(b), (int) pos, (float) v);
        return pos + 4;
    }

    public static long putF32BE(Object b, long pos, double v) {
        F32BE.set(R2Access.array(b), (int) pos, (float) v);
        return pos + 4;
    }

    public static long putF64LE(Object b, long pos, double v) {
        F64LE.set(R2Access.array(b), (int) pos, v);
        return pos + 8;
    }

    public static long putF64BE(Object b, long pos, double v) {
        F64BE.set(R2Access.array(b), (int) pos, v);
        return pos + 8;
    }

    /** eco.string.utf8_encode: the string's generalized UTF-8 at pos (nothing for an empty buffer). */
    public static long utf8Encode(Object b, long pos, Object s) {
        if (b == Empty.INSTANCE) {
            return pos;
        }
        return R2Access.encodeUtf8(s, R2Access.array(b), (int) pos);
    }

    /** eco.string.utf8_width. */
    public static int utf8Width(Object s) {
        return (int) R2Access.utf8Width(s);
    }
}
