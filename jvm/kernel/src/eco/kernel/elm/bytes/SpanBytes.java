package eco.kernel.elm.bytes;

import eco.runtime.Empty;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteOrder;

/**
 * The bytes-family span helpers that eco-jvmc's lowering of fused {@code Bytes.Encode} encoders calls
 * (JVM phase 6 K1/K10, plans/jvm-phase6-01-bytes-fusion.md; runtime/src/codegen/jvm/EcoToJvmSpan.cpp).
 *
 * <p>On the JVM a {@code !eco.span.cursor<bytes, u8>} is an {@code int} position into a {@code byte[]}
 * that the generated method keeps in a hidden local per cursor class (JVM_SPAN_001): nothing moves under
 * a JVM reference, so there is none of native's raw-pointer cursor, rebase or builder machinery
 * (BFOPS_025, BFOPS_039). Each writer stores at {@code pos} and returns the advanced position, as the
 * native ops return the advanced cursor (Passes/SpanToLLVM.cpp: a {@code trunc} or {@code fptrunc},
 * a {@code bswap} for big-endian, one unaligned store). Integers are truncated to the scalar's width
 * (a signed and an unsigned scalar of one width write the same bits, EcoSpanOps.td); an f32 is the f64
 * rounded to nearest ({@code (float)}, native's {@code fptrunc}) and stored by its raw bits, NaN payload
 * kept (native's bitcast). Multi-byte stores go through byte-array view {@code VarHandle}s, which C2
 * compiles to one unaligned store (plus a byte swap for the other order).
 *
 * <p>{@link #arrayOf} and {@link #offsetOf} expose a published {@link ElmBytes}' array to generated
 * code, which only reads it (the source of {@code eco.span.copy}); the array of a buffer being filled
 * comes from {@link #alloc} and is handed to {@link ElmBytes#wrap} before the writes, which is safe
 * because nothing reads the Bytes value before {@code eco.span.finish} (SPAN_003).
 */
public final class SpanBytes {
    private SpanBytes() {}

    /** The array of the empty Bytes value (Empty): nothing is ever read from or written to it. */
    private static final byte[] NO_BYTES = new byte[0];

    private static final VarHandle I16LE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I16BE = MethodHandles.byteArrayViewVarHandle(short[].class, ByteOrder.BIG_ENDIAN);
    private static final VarHandle I32LE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I32BE = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.BIG_ENDIAN);
    private static final VarHandle I64LE = MethodHandles.byteArrayViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
    private static final VarHandle I64BE = MethodHandles.byteArrayViewVarHandle(long[].class, ByteOrder.BIG_ENDIAN);

    /**
     * {@code eco.span.alloc} (bytes): a zeroed buffer of {@code n} bytes, {@code n} read as unsigned as
     * natively ({@code elm_alloc_bytebuffer(u32)}, runtime/src/allocator/ElmBytesRuntime.cpp:54). A size
     * the JVM cannot allocate ends the program with {@link Encoder#checkedSize}'s message (E8). The
     * caller wraps it with {@link ElmBytes#wrap}, which gives Empty for 0 bytes (HEAP_071).
     */
    public static byte[] alloc(int n) {
        return new byte[Encoder.checkedSize(Integer.toUnsignedLong(n))];
    }

    /** The array behind the Bytes value {@code b} (an {@link ElmBytes} or Empty), to read only. */
    public static byte[] arrayOf(Object b) {
        return b == Empty.INSTANCE ? NO_BYTES : ((ElmBytes) b).array();
    }

    /** The offset of the Bytes value {@code b}'s first byte in {@link #arrayOf}{@code (b)}. */
    public static int offsetOf(Object b) {
        return b == Empty.INSTANCE ? 0 : ((ElmBytes) b).arrayOffset();
    }

    /**
     * {@code eco.bytes.encoder_width}: the byte width of the encoder tree {@code enc}, as
     * {@code elm_encoder_size} (elm-kernel-cpp/src/bytes/BytesExports.cpp:410-414) reads it, refused
     * above the limit as there ({@link Encoder#checkedSize}).
     */
    public static int encoderWidth(Object enc) {
        return Encoder.checkedSize(Encoder.size(enc));
    }

    /** {@code eco.span.write} (u8): the low byte of {@code v}. */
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

    /** i16 writes the same bits as u16. */
    public static int putI16LE(byte[] a, int pos, long v) {
        return putU16LE(a, pos, v);
    }

    public static int putI16BE(byte[] a, int pos, long v) {
        return putU16BE(a, pos, v);
    }

    public static int putU32LE(byte[] a, int pos, long v) {
        I32LE.set(a, pos, (int) v);
        return pos + 4;
    }

    public static int putU32BE(byte[] a, int pos, long v) {
        I32BE.set(a, pos, (int) v);
        return pos + 4;
    }

    /** i32 writes the same bits as u32. */
    public static int putI32LE(byte[] a, int pos, long v) {
        return putU32LE(a, pos, v);
    }

    public static int putI32BE(byte[] a, int pos, long v) {
        return putU32BE(a, pos, v);
    }

    public static int putF32LE(byte[] a, int pos, double v) {
        I32LE.set(a, pos, Float.floatToRawIntBits((float) v));
        return pos + 4;
    }

    public static int putF32BE(byte[] a, int pos, double v) {
        I32BE.set(a, pos, Float.floatToRawIntBits((float) v));
        return pos + 4;
    }

    public static int putF64LE(byte[] a, int pos, double v) {
        I64LE.set(a, pos, Double.doubleToRawLongBits(v));
        return pos + 8;
    }

    public static int putF64BE(byte[] a, int pos, double v) {
        I64BE.set(a, pos, Double.doubleToRawLongBits(v));
        return pos + 8;
    }
}
