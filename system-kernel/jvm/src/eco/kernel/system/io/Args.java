package eco.kernel.system.io;

import eco.runtime.Shape;
import eco.runtime.Shapes;

/**
 * Reads the primitive slots of the tuples and records an eco/system kernel takes as arguments by their
 * kind, through the typed getters, so that decoding an argument never boxes an Int (phase 4, sub-plan 08:
 * the generic {@code get(i)} of a typed slot boxes). A slot of the boxed kind (a layout the kernel
 * did not expect, never made by compiled code: HEAP_046) is unboxed as before.
 */
public final class Args {
    private Args() {}

    /** Slot {@code k} of {@code s}, an Int. */
    public static long i(Object s, int k) {
        Shape sh = (Shape) s;
        return sh.kind(k) == Shapes.KIND_INT ? sh.getLong(k) : (Long) sh.get(k);
    }

    /** Slot {@code k} of {@code s}, a Float. */
    public static double f(Object s, int k) {
        Shape sh = (Shape) s;
        return sh.kind(k) == Shapes.KIND_FLOAT ? sh.getDouble(k) : (Double) sh.get(k);
    }
}
