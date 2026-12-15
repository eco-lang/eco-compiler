package eco.program.shapes.support;

import eco.runtime.Record;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key R:JJDO: what sub-plan 08 emits as
 * eco/program/shapes/RecordJ2DO. Used by eco.runtime.ShapeClassesTest.
 */
public final class RecordJ2DO extends Record {
    public final long f0;
    public final long f1;
    public final double f2;
    public final Object f3;

    public RecordJ2DO(long f0, long f1, double f2, Object f3) {
        super();
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
        this.f3 = f3;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(Object[] boxed) {
        return new RecordJ2DO(((Long) boxed[0]).longValue(), ((Long) boxed[1]).longValue(), ((Double) boxed[2]).doubleValue(), boxed[3]);
    }

    @Override
    public int arity() {
        return 4;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 1;
            case 1 -> 1;
            case 2 -> 2;
            case 3 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> Long.valueOf(f0);
            case 1 -> Long.valueOf(f1);
            case 2 -> Double.valueOf(f2);
            case 3 -> f3;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public long getLong(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> f1;
            default -> super.getLong(i);
        };
    }

    @Override
    public double getDouble(int i) {
        return switch (i) {
            case 2 -> f2;
            default -> super.getDouble(i);
        };
    }
}
