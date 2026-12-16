package eco.program.shapes.support;

import eco.runtime.ElmChar;
import eco.runtime.Record;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key R:DCOO: what sub-plan 08 emits as
 * eco/program/shapes/RecordDCO2. Used by eco.runtime.ShapeClassesTest.
 */
public final class RecordDCO2 extends Record {
    public final double f0;
    public final int f1;
    public final Object f2;
    public final Object f3;

    public RecordDCO2(double f0, int f1, Object f2, Object f3) {
        super();
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
        this.f3 = f3;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(Object[] boxed) {
        return new RecordDCO2(((Double) boxed[0]).doubleValue(), ((ElmChar) boxed[1]).code, boxed[2], boxed[3]);
    }

    @Override
    public int arity() {
        return 4;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 2;
            case 1 -> 3;
            case 2 -> 0;
            case 3 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> Double.valueOf(f0);
            case 1 -> ElmChar.of(f1);
            case 2 -> f2;
            case 3 -> f3;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public double getDouble(int i) {
        return switch (i) {
            case 0 -> f0;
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
