package eco.kernel.elm.bytes;

import eco.kernel.elm.Bytes;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Random;
import kernel.support.BytesBuild;
import kernel.support.KT;

/**
 * {@link SpanBytes} and {@link Encoder#writeAt}, the helpers of fused Bytes encoders on the JVM (phase 6
 * K1, JVM_SPAN_001), against the kernel's unfused encoder: random encoders (every scalar width and byte
 * order, Ints past 32 bits and negative, Floats from random bit patterns including NaN payloads,
 * infinities, -0.0 and subnormals, UTF-8 Strings with lone surrogates and astral characters, Bytes slices at
 * non-zero offsets, opaque sub-encoders written by {@code writeAt} at an offset) are written once by
 * {@code Bytes.encode} of the equivalent encoder tree and once through the helpers in the order a fused
 * encoder calls them; the two must be byte-identical. Also: {@code alloc(0)} wraps to Empty,
 * {@code encoderWidth} is {@code Encoder.size}, the f32 rounding keeps a NaN payload as native's fptrunc
 * on x86-64 does, and {@code arrayOf}/{@code offsetOf} of Empty.
 */
public final class SpanBytesTest {
    private SpanBytesTest() {}

    static final Random R = new Random(20261214);
    static final Object LE = NullCons.of(0);
    static final Object BE = NullCons.of(1);

    /** One fused write: the encoder it stands for, and the helper call. */
    interface Step {
        Object encoder();

        int write(byte[] a, int pos);
    }

    static long randomLong() {
        return switch (R.nextInt(6)) {
            case 0 -> R.nextInt(256);
            case 1 -> -R.nextInt(70000);
            case 2 -> R.nextLong();
            case 3 -> Long.MIN_VALUE;
            case 4 -> 0xFFFF_FFFFL + R.nextInt(3);
            default -> R.nextInt();
        };
    }

    static double randomDouble() {
        return switch (R.nextInt(8)) {
            case 0 -> Double.longBitsToDouble(R.nextLong());
            case 1 -> Double.longBitsToDouble(0x7FF0_0000_0000_0000L | (R.nextLong() & 0x000F_FFFF_FFFF_FFFFL) | 1L);
            case 2 -> -0.0;
            case 3 -> R.nextBoolean() ? Double.POSITIVE_INFINITY : Double.NEGATIVE_INFINITY;
            case 4 -> Double.MIN_VALUE * R.nextInt(1000);
            case 5 -> (double) Float.MIN_VALUE / 3;
            case 6 -> 3.4028235677973366e38; // rounds to infinity as a float
            default -> R.nextGaussian() * 1e6;
        };
    }

    static String randomString() {
        StringBuilder sb = new StringBuilder();
        int n = R.nextInt(12);
        for (int k = 0; k < n; k++) {
            switch (R.nextInt(5)) {
                case 0 -> sb.append((char) ('a' + R.nextInt(26)));
                case 1 -> sb.append((char) (0x80 + R.nextInt(0x780)));
                case 2 -> sb.append((char) (0x800 + R.nextInt(0xD000)));
                case 3 -> sb.appendCodePoint(0x10000 + R.nextInt(0xFFFFF));
                default -> sb.append((char) (0xD800 + R.nextInt(0x800))); // a lone surrogate
            }
        }
        return sb.toString();
    }

    /** A Bytes value: Empty, a short copy, or a slice sharing a larger array at a non-zero offset. */
    static Object randomBytes() {
        int len = R.nextInt(3) == 0 ? 0 : 1 + R.nextInt(60);
        byte[] base = new byte[len + 40];
        R.nextBytes(base);
        if (len == 0) {
            return Empty.INSTANCE;
        }
        Object whole = ElmBytes.wrap(base);
        return ElmBytes.slice((ElmBytes) whole, 1 + R.nextInt(39), len);
    }

    static Step scalar(String name, Object enc, SpanFn f) {
        return new Step() {
            public Object encoder() {
                return enc;
            }

            public int write(byte[] a, int pos) {
                return f.put(a, pos);
            }

            @Override
            public String toString() {
                return name;
            }
        };
    }

    interface SpanFn {
        int put(byte[] a, int pos);
    }

    static Step randomStep(int depth) {
        switch (R.nextInt(depth < 2 ? 13 : 12)) {
            case 0: {
                long v = randomLong();
                return scalar("u8 " + v, BytesBuild.u8(v), (a, p) -> SpanBytes.putU8(a, p, v));
            }
            case 1: {
                long v = randomLong();
                boolean be = R.nextBoolean();
                return scalar("u16 " + v, BytesBuild.u16(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putU16BE(a, p, v) : SpanBytes.putU16LE(a, p, v));
            }
            case 2: {
                long v = randomLong();
                boolean be = R.nextBoolean();
                return scalar("i16 " + v, BytesBuild.i16(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putI16BE(a, p, v) : SpanBytes.putI16LE(a, p, v));
            }
            case 3: {
                long v = randomLong();
                boolean be = R.nextBoolean();
                return scalar("u32 " + v, BytesBuild.u32(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putU32BE(a, p, v) : SpanBytes.putU32LE(a, p, v));
            }
            case 4: {
                long v = randomLong();
                boolean be = R.nextBoolean();
                return scalar("i32 " + v, BytesBuild.i32(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putI32BE(a, p, v) : SpanBytes.putI32LE(a, p, v));
            }
            case 5:
            case 6: {
                double v = randomDouble();
                boolean be = R.nextBoolean();
                return scalar("f32 " + Long.toHexString(Double.doubleToRawLongBits(v)), BytesBuild.f32(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putF32BE(a, p, v) : SpanBytes.putF32LE(a, p, v));
            }
            case 7: {
                double v = randomDouble();
                boolean be = R.nextBoolean();
                return scalar("f64 " + Long.toHexString(Double.doubleToRawLongBits(v)), BytesBuild.f64(be ? BE : LE, v),
                        (a, p) -> be ? SpanBytes.putF64BE(a, p, v) : SpanBytes.putF64LE(a, p, v));
            }
            case 8: {
                String s = randomString();
                Object enc = BytesBuild.string(s);
                Object str = ((eco.runtime.Custom) enc).get(1);
                return scalar("utf8", enc, (a, p) -> Utf8.encodeInto(str, a, p));
            }
            case 9:
            case 10: {
                // Bytes.Encode.bytes inside a fused encoder: a cursor over the value and an arraycopy.
                Object b = randomBytes();
                return scalar("bytes " + ElmBytes.width(b), BytesBuild.bytes(b), (a, p) -> {
                    int n = ElmBytes.width(b);
                    System.arraycopy(SpanBytes.arrayOf(b), SpanBytes.offsetOf(b), a, p, n);
                    return p + n;
                });
            }
            case 11: {
                // An opaque sub-encoder (partial fusion): written by the kernel walker at the cursor.
                Step[] inner = new Step[R.nextInt(5)];
                for (int k = 0; k < inner.length; k++) {
                    inner[k] = randomStep(depth + 1);
                }
                Object[] encs = new Object[inner.length];
                for (int k = 0; k < inner.length; k++) {
                    encs[k] = inner[k].encoder();
                }
                Object seq = BytesBuild.seq(encs);
                return scalar("opaque", seq, (a, p) -> Encoder.writeAt(seq, a, p));
            }
            default: {
                long v = randomLong();
                return scalar("i8 " + v, BytesBuild.i8(v), (a, p) -> SpanBytes.putU8(a, p, v));
            }
        }
    }

    static byte[] bytesOf(Object b) {
        return ElmBytes.toByteArray(b);
    }

    public static void main(String[] args) {
        KT t = KT.start("SpanBytesTest");

        // alloc / wrap / Empty
        byte[] zero = SpanBytes.alloc(0);
        t.eq("alloc 0 length", 0, zero.length);
        t.same("wrap of alloc 0 is Empty", Empty.INSTANCE, ElmBytes.wrap(zero));
        t.eq("alloc 5 length", 5, SpanBytes.alloc(5).length);
        t.eq("arrayOf Empty length", 0, SpanBytes.arrayOf(Empty.INSTANCE).length);
        t.eq("offsetOf Empty", 0, SpanBytes.offsetOf(Empty.INSTANCE));
        byte[] base = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
            27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40};
        Object slice = ElmBytes.slice((ElmBytes) ElmBytes.wrap(base), 5, 33);
        t.same("arrayOf a slice shares the array", base, SpanBytes.arrayOf(slice));
        t.eq("offsetOf a slice", 5, SpanBytes.offsetOf(slice));

        // Fixed values against native (test/jvm/lowering/bytes-spans.mlir, ecoc -emit=jit).
        byte[] a = new byte[8];
        t.eq("putF32LE NaN payload pos", 4, SpanBytes.putF32LE(a, 0, Double.longBitsToDouble(0x7FF8000100000001L)));
        t.eq("putF32LE NaN payload bytes", "[8, 0, -64, 127, 0, 0, 0, 0]", Arrays.toString(a));
        Arrays.fill(a, (byte) 0);
        t.eq("putU32BE truncation", 4, SpanBytes.putU32BE(a, 0, 0x1_2345_6789L));
        t.eq("putU32BE bytes", "[35, 69, 103, -119, 0, 0, 0, 0]", Arrays.toString(a));
        t.eq("putF64BE -0.1", 8, SpanBytes.putF64BE(a, 0, -0.1));
        t.eq("putF64BE -0.1 bytes", "[-65, -71, -103, -103, -103, -103, -103, -102]", Arrays.toString(a));
        t.eq("putU8 truncation", 1, SpanBytes.putU8(a, 0, 511));
        t.eq("putU8 byte", (byte) -1, a[0]);

        // Random encoders: fused helpers against the kernel's unfused Bytes.encode.
        int cases = 4000;
        long total = 0;
        int opaque = 0;
        for (int c = 0; c < cases; c++) {
            List<Step> steps = new ArrayList<>();
            int n = R.nextInt(12);
            for (int k = 0; k < n; k++) {
                steps.add(randomStep(0));
            }
            Object[] encs = new Object[steps.size()];
            for (int k = 0; k < encs.length; k++) {
                encs[k] = steps.get(k).encoder();
            }
            Object tree = BytesBuild.seq(encs);
            byte[] want = bytesOf(Bytes.encode(tree));
            total += want.length;
            for (Step s : steps) {
                opaque += s.toString().equals("opaque") ? 1 : 0;
            }
            int width = SpanBytes.encoderWidth(tree);
            if (width != Encoder.size(tree)) {
                t.eq("case " + c + " encoderWidth", Encoder.size(tree), (long) width);
            }
            byte[] buf = SpanBytes.alloc(width);
            Object result = ElmBytes.wrap(buf);
            int pos = 0;
            for (Step s : steps) {
                pos = s.write(buf, pos);
            }
            if (pos != width) {
                t.eq("case " + c + " end position " + steps, width, pos);
            }
            if (!Arrays.equals(want, bytesOf(result))) {
                t.eq("case " + c + " bytes " + steps, Arrays.toString(want), Arrays.toString(bytesOf(result)));
            }
            if (width == 0 && result != Empty.INSTANCE) {
                t.ok("case " + c + ": a 0-byte encode is Empty", false);
            }
            // writeAt of the whole tree at an offset gives the same bytes there.
            int off = R.nextInt(5);
            byte[] at = new byte[width + off];
            int end = Encoder.writeAt(tree, at, off);
            if (end != width + off || !Arrays.equals(want, Arrays.copyOfRange(at, off, off + width))) {
                t.ok("case " + c + " writeAt at " + off, false);
            }
        }
        System.out.println("random encoders: " + cases + " cases, " + total + " bytes, " + opaque + " opaque sub-encoders");
        t.ok("random encoders wrote bytes", total > 10000 && opaque > 100);
        t.done();
    }
}
