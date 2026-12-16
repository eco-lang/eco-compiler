package eco.runtime;

/**
 * A constructor with at least one field (D4): {@link #tag} is the constructor's tag (natively the
 * 16-bit {@code Custom::ctor}; elm/core's {@code RBNode_elm_builtin} has the reserved tag 0xFFFF).
 * Nullary constructors are {@link NullCons} or {@link Empty#INSTANCE}, never a Custom. Immutable once
 * published.
 *
 * <p>The abstract base of the constructor classes (master plan F5, F7, F8, F9;
 * design_docs/jvm-backend/values-and-shapes.md §2): {@link GenericCustom} ({@code Object[]}-backed, the fallback) and
 * the per-program classes {@code eco/program/shapes/Custom<layout>} with typed fields, keyed by layout
 * (the slot kinds), not by tag: the tag is this base's final field, passed to the constructor. Java code
 * reads a constructor through the accessor API ({@link #tag()}, {@link #arity}, {@link #kind},
 * {@link #get}, {@link #getLong}, {@link #getDouble}, {@link #getChar}) and builds one with
 * {@link Shapes#custom}.
 */
public abstract class Custom implements Shape {
    /**
     * The tag. Generated code may read it with {@code getfield eco/runtime/Custom.tag I} where the value
     * is known to be a Custom (it calls {@link Rt#getTag} otherwise); Java code calls {@link #tag()}.
     */
    public final int tag;

    /** For the subclasses: the generated classes (values-and-shapes.md §2 "Generated classes") and GenericCustom. */
    protected Custom(int tag) {
        this.tag = tag;
    }

    /** The constructor's tag. */
    public final int tag() {
        return tag;
    }

    /** The number of fields. */
    public abstract int arity();

    /** The slot kind of field {@code i} ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public abstract int kind(int i);

    /** Field {@code i}, boxed (an Int, Float or Char field as Long, Double or ElmChar). */
    public abstract Object get(int i);

    /** Field {@code i}, an Int; a ClassCastException if it is not one. */
    public long getLong(int i) {
        return ((Long) get(i)).longValue();
    }

    /** Field {@code i}, a Float; a ClassCastException if it is not one. */
    public double getDouble(int i) {
        return ((Double) get(i)).doubleValue();
    }

    /** Field {@code i}, a Char (its code point); a ClassCastException if it is not one. */
    public int getChar(int i) {
        return ((ElmChar) get(i)).code;
    }
}
