package eco.runtime;

/**
 * A list cell (D4): a head and a {@link #tail} (another Cons or {@link Empty#INSTANCE}). Immutable once
 * published. The abstract base of the list-cell classes (master plan F5, F8;
 * design_docs/jvm-backend/shapes.md): the fixed family
 * {@code eco.runtime.shape.ConsO/ConsJ/ConsD/ConsC} (the head a boxed value, a {@code long}, a
 * {@code double}, a code point {@code int}).
 *
 * <p>The tail is a final field of this base, so {@link #tail()} is a plain field read whatever the
 * subclass. Java code reads a cell through {@link #head()}, {@link #tail()}, {@link #headKind()} and the
 * typed {@link #headLong()}, {@link #headDouble()}, {@link #headChar()}, copies one onto a new tail with
 * {@link #withTail}, and builds one with {@link Shapes#cons} (or the typed
 * {@code Shapes.cons(long, Object)}, {@code cons(double, Object)}, {@code consChar(int, Object)}).
 */
public abstract class Cons {
    /** The tail: another Cons or {@link Empty#INSTANCE}. Generated code reads it with {@code getfield}. */
    public Object tail; // R3 prototype: written once, before publication, by forward builders

    /** For subclasses (the head is the subclass's typed field). */
    protected Cons(Object tail) {
        this.tail = tail;
    }

    /** The head, boxed (an Int, Float or Char as Long, Double or ElmChar). */
    public abstract Object head();

    /** The tail: another Cons or {@link Empty#INSTANCE}. */
    public final Object tail() {
        return tail;
    }

    /** The slot kind of the head ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public abstract int headKind();

    /** The head, an Int; a ClassCastException if it is not one. */
    public long headLong() {
        return ((Long) head()).longValue();
    }

    /** The head, a Float; a ClassCastException if it is not one. */
    public double headDouble() {
        return ((Double) head()).doubleValue();
    }

    /** The head, a Char (its code point); a ClassCastException if it is not one. */
    public int headChar() {
        return ((ElmChar) head()).code;
    }

    /** A new cell of the same class with this cell's head and {@code newTail} as its tail (no boxing). */
    public abstract Cons withTail(Object newTail);
}
