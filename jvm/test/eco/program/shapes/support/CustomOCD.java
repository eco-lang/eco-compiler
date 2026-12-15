package eco.program.shapes.support;

import eco.runtime.ElmChar;
import eco.runtime.Custom;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key C:OCD: what sub-plan 08 emits as
 * eco/program/shapes/CustomOCD. Used by eco.runtime.ShapeClassesTest.
 */
public final class CustomOCD extends Custom {
    public final Object f0;
    public final int f1;
    public final double f2;

    public CustomOCD(int tag, Object f0, int f1, double f2) {
        super(tag);
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(int tag, Object[] boxed) {
        return new CustomOCD(tag, boxed[0], ((ElmChar) boxed[1]).code, ((Double) boxed[2]).doubleValue());
    }

    @Override
    public int arity() {
        return 3;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 0;
            case 1 -> 3;
            case 2 -> 2;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> ElmChar.of(f1);
            case 2 -> Double.valueOf(f2);
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public double getDouble(int i) {
        return switch (i) {
            case 2 -> f2;
            default -> super.getDouble(i);
        };
    }

    @Override
    public int getChar(int i) {
        return switch (i) {
            case 1 -> f1;
            default -> super.getChar(i);
        };
    }
}
