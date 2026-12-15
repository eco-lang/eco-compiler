package eco.program.shapes.support;

import eco.runtime.Custom;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key C:OO: what sub-plan 08 emits as
 * eco/program/shapes/CustomO2. Used by eco.runtime.ShapeClassesTest.
 */
public final class CustomO2 extends Custom {
    public final Object f0;
    public final Object f1;

    public CustomO2(int tag, Object f0, Object f1) {
        super(tag);
        this.f0 = f0;
        this.f1 = f1;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(int tag, Object[] boxed) {
        return new CustomO2(tag, boxed[0], boxed[1]);
    }

    @Override
    public int arity() {
        return 2;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 0;
            case 1 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> f1;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }
}
