package eco.program.shapes.support;

import eco.runtime.Custom;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key C:OJJOO: what sub-plan 08 emits as
 * eco/program/shapes/CustomOJ2O2. Used by eco.runtime.ShapeClassesTest.
 */
public final class CustomOJ2O2 extends Custom {
    public final Object f0;
    public final long f1;
    public final long f2;
    public final Object f3;
    public final Object f4;

    public CustomOJ2O2(int tag, Object f0, long f1, long f2, Object f3, Object f4) {
        super(tag);
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
        this.f3 = f3;
        this.f4 = f4;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(int tag, Object[] boxed) {
        return new CustomOJ2O2(tag, boxed[0], ((Long) boxed[1]).longValue(), ((Long) boxed[2]).longValue(), boxed[3], boxed[4]);
    }

    @Override
    public int arity() {
        return 5;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 0;
            case 1 -> 1;
            case 2 -> 1;
            case 3 -> 0;
            case 4 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> Long.valueOf(f1);
            case 2 -> Long.valueOf(f2);
            case 3 -> f3;
            case 4 -> f4;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public long getLong(int i) {
        return switch (i) {
            case 1 -> f1;
            case 2 -> f2;
            default -> super.getLong(i);
        };
    }
}
