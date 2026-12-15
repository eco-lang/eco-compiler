package eco.program.shapes.support;

import eco.runtime.Custom;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key C:O: what sub-plan 08 emits as
 * eco/program/shapes/CustomO. Used by eco.runtime.ShapeClassesTest.
 */
public final class CustomO extends Custom {
    public final Object f0;

    public CustomO(int tag, Object f0) {
        super(tag);
        this.f0 = f0;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(int tag, Object[] boxed) {
        return new CustomO(tag, boxed[0]);
    }

    @Override
    public int arity() {
        return 1;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> f0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }
}
