package r2;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.shape.ConsO;
import eco.runtime.shape.CustomJO;
import eco.runtime.shape.CustomO;

/**
 * elm/bytes' getWidths / getWidth as eco-jvmc could lower them if `eco.get_tag` on a value of a list type
 * became `v == Empty.INSTANCE` and on a value of a custom type with no nullary constructor became
 * `((Custom) v).tag` (getfield), instead of the Rt.getTag instanceof chain. Same semantics as the
 * generated P4.Bytes_Encode_getWidths_$_2556 / getWidth_$_2558.
 */
public final class Widths {
    private Widths() {}

    public static long getWidths(long width, Object builders) {
        long w = width;
        for (Object l = builders; l != Empty.INSTANCE; l = ((Cons) l).tail) {
            w += getWidth(((ConsO) l).head);
        }
        return w;
    }

    public static long getWidth(Object b) {
        return switch (((Custom) b).tag) {
            case 0, 3 -> 1;
            case 1, 4 -> 2;
            case 2, 5, 6 -> 4;
            case 7 -> 8;
            case 8, 9 -> ((CustomJO) b).f0;
            default -> eco.kernel.elm.Bytes.width(((CustomO) b).f0);
        };
    }
}
