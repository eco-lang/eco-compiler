package r2;

import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteOrder;

/**
 * The runtime helpers eco.span.write / write_scalar would lower to on the JVM (a sketch of
 * eco.runtime.SpanBytes): each writes at {@code pos} of {@code a} and returns the advanced cursor (an int).
 * Unaligned, endian-aware stores through byte-array view VarHandles, which C2 compiles to one store
 * (plus a bswap for the other byte order). Integers are truncated (static_cast), an f32 is rounded from
 * the f64 ((float), as static_cast<float>) and its raw bits stored.
 */
public final class SpanBytes {
    private SpanBytes() {}

    static final VarHandle I16LE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.LITTLE_ENDIAN);
    static final VarHandle I16BE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.BIG_ENDIAN);
    static final VarHandle I32LE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);
    static final VarHandle I32BE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.BIG_ENDIAN);
    static final VarHandle F32LE = MethodHandles.byteArrayViewVarHandle(float[].class, ByteOrder.LITTLE_ENDIAN);
    static final VarHandle F32BE = MethodHandles.byteArrayViewVarHandle(float[].class, ByteOrder.BIG_ENDIAN);
    static final VarHandle F64LE = MethodHandles.byteArrayViewVarHandle(double[].class, ByteOrder.LITTLE_ENDIAN);
    static final VarHandle F64BE = MethodHandles.byteArrayViewVarHandle(double[].class, ByteOrder.BIG_ENDIAN);

    public static int putU8(byte[] a, int pos, long v) {
        a[pos] = (byte) v;
        return pos + 1;
    }

    public static int putU16LE(byte[] a, int pos, long v) {
        I16LE.set(a, pos, (short) v);
        return pos + 2;
    }

    public static int putU16BE(byte[] a, int pos, long v) {
        I16BE.set(a, pos, (short) v);
        return pos + 2;
    }

    public static int putU32LE(byte[] a, int pos, long v) {
        I32LE.set(a, pos, (int) v);
        return pos + 4;
    }

    public static int putU32BE(byte[] a, int pos, long v) {
        I32BE.set(a, pos, (int) v);
        return pos + 4;
    }

    public static int putF32LE(byte[] a, int pos, double v) {
        F32LE.set(a, pos, (float) v);
        return pos + 4;
    }

    public static int putF32BE(byte[] a, int pos, double v) {
        F32BE.set(a, pos, (float) v);
        return pos + 4;
    }

    public static int putF64LE(byte[] a, int pos, double v) {
        F64LE.set(a, pos, v);
        return pos + 8;
    }

    public static int putF64BE(byte[] a, int pos, double v) {
        F64BE.set(a, pos, v);
        return pos + 8;
    }

    /** The same store as four byte stores (C2's MergeStores may combine them). */
    public static int shiftU32LE(byte[] a, int pos, int v) {
        a[pos] = (byte) v;
        a[pos + 1] = (byte) (v >>> 8);
        a[pos + 2] = (byte) (v >>> 16);
        a[pos + 3] = (byte) (v >>> 24);
        return pos + 4;
    }
}
