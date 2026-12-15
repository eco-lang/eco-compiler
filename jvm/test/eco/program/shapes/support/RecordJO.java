package eco.program.shapes.support;

import eco.runtime.Record;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key R:JO: what sub-plan 08 emits as
 * eco/program/shapes/RecordJO. Used by eco.runtime.ShapeClassesTest.
 */
public final class RecordJO extends Record {
    public final long f0;
    public final Object f1;

    public RecordJO(long f0, Object f1) {
        super();
        this.f0 = f0;
        this.f1 = f1;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(Object[] boxed) {
        return new RecordJO(((Long) boxed[0]).longValue(), boxed[1]);
    }

    @Override
    public int arity() {
        return 2;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 1;
            case 1 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> Long.valueOf(f0);
            case 1 -> f1;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public long getLong(int i) {
        return switch (i) {
            case 0 -> f0;
            default -> super.getLong(i);
        };
    }
}
