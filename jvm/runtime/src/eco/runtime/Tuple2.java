package eco.runtime;

/**
 * A pair {@code (a, b)} (D4). Immutable once published. The abstract base of the pair classes (master
 * plan F5, F8; design_docs/jvm-backend/values-and-shapes.md §2): the fixed family {@code eco.runtime.shape.Tuple2xy}, x and y each O, J, D or C (a boxed
 * value, a {@code long}, a {@code double}, a code point {@code int}).
 *
 * <p>Java code reads a pair through the accessor API ({@link #arity}, {@link #kind}, {@link #get},
 * {@link #getLong}, {@link #getDouble}, {@link #getChar}) and builds one with {@link Shapes#tuple2}.
 */
public abstract class Tuple2 implements Shape {
    /** For subclasses (the fields are the subclass's typed fields). */
    protected Tuple2() {}

    /** The number of fields, 2. */
    public final int arity() {
        return 2;
    }

    /** The slot kind of field {@code i} ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public abstract int kind(int i);

    /** Field {@code i}, boxed (an Int, Float or Char as Long, Double or ElmChar). */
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
