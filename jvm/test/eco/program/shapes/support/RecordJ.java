package eco.program.shapes.support;

import eco.runtime.Record;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key R:J: what sub-plan 08 emits as
 * eco/program/shapes/RecordJ. Used by eco.runtime.ShapeClassesTest.
 */
public final class RecordJ extends Record {
    public final long f0;

    public RecordJ(long f0) {
        super();
        this.f0 = f0;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(Object[] boxed) {
        return new RecordJ(((Long) boxed[0]).longValue());
    }

    @Override
    public int arity() {
        return 1;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 1;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> Long.valueOf(f0);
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
