package kernel.support;

import eco.kernel.elm.Bytes;
import eco.kernel.elm.bytes.ElmBytes;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * Builds elm/bytes {@code Encoder} values as compiled Elm code does under the JVM profile: a
 * {@link Custom} with the constructor's declaration index as tag and boxed fields (I8 0, I16 1, I32 2,
 * U8 3, U16 4, U32 5, F32 6, F64 7, Seq 8, Utf8 9, Bytes 10), {@code Seq} and {@code Utf8} carrying
 * their width as elm/bytes' {@code sequence} and {@code string} compute it. Also raw Bytes values.
 */
public final class BytesBuild {
    private BytesBuild() {}

    public static Object i8(long v) {
        return Shapes.custom(0, new Object[] {v});
    }

    public static Object i16(Object e, long v) {
        return Shapes.custom(1, e, v);
    }

    public static Object i32(Object e, long v) {
        return Shapes.custom(2, e, v);
    }

    public static Object u8(long v) {
        return Shapes.custom(3, new Object[] {v});
    }

    public static Object u16(Object e, long v) {
        return Shapes.custom(4, e, v);
    }

    public static Object u32(Object e, long v) {
        return Shapes.custom(5, e, v);
    }

    public static Object f32(Object e, double v) {
        return Shapes.custom(6, e, v);
    }

    public static Object f64(Object e, double v) {
        return Shapes.custom(7, e, v);
    }

    /** {@code Bytes.Encode.sequence}: {@code Seq (getWidths 0 encoders) encoders}. */
    public static Object seq(Object... encoders) {
        Object list = Empty.INSTANCE;
        long width = 0;
        for (int k = encoders.length - 1; k >= 0; k--) {
            list = Shapes.cons(encoders[k], list);
            width += width(encoders[k]);
        }
        return Shapes.custom(8, width, list);
    }

    /** {@code Bytes.Encode.string}: {@code Utf8 (getStringWidth s) s}. */
    public static Object string(String s) {
        Object str = Rt.fromJavaString(s);
        return Shapes.custom(9, Bytes.getStringWidth(str), str);
    }

    public static Object bytes(Object b) {
        return Shapes.custom(10, new Object[] {b});
    }

    /** elm/bytes' {@code getWidth} (Encode.elm:313-328). */
    static long width(Object encoder) {
        Custom c = (Custom) encoder;
        return switch (c.tag()) {
            case 0, 3 -> 1;
            case 1, 4 -> 2;
            case 2, 5, 6 -> 4;
            case 7 -> 8;
            case 8, 9 -> (Long) c.get(0);
            case 10 -> ElmBytes.width(c.get(0));
            default -> 0;
        };
    }

    /** A Bytes value holding the given byte values (each 0..255). */
    public static Object raw(int... values) {
        byte[] a = new byte[values.length];
        for (int k = 0; k < a.length; k++) {
            a[k] = (byte) values[k];
        }
        return ElmBytes.wrap(a);
    }

    /** A Bytes value from space-separated hex pairs, for example {@code "c3 a9"}. */
    public static Object hex(String pairs) {
        String[] parts = pairs.trim().split(" +");
        int[] v = new int[parts.length];
        for (int k = 0; k < v.length; k++) {
            v[k] = Integer.parseInt(parts[k], 16);
        }
        return raw(v);
    }
}
