package eco.runtime;

/**
 * A non-empty record (D4), its fields in the compiler's layout order ({@code Types.computeRecordLayout}:
 * unboxable fields first, each group sorted by name), so an {@code eco.project.record field_index} is a
 * slot index. The empty record is {@link Empty#INSTANCE}, never a Record of arity 0. Immutable once
 * published.
 *
 * <p>The abstract base of the record classes (master plan F5, F7, F8, F9;
 * design_docs/jvm-backend/values-and-shapes.md §2): {@link GenericRecord} ({@code Object[]}-backed, the fallback) and
 * the per-program classes {@code eco/program/shapes/Record<layout>} with typed fields, registered with
 * {@link Shapes#register}. Java code reads a record through the accessor API ({@link #arity},
 * {@link #kind}, {@link #get}, {@link #getLong}, {@link #getDouble}, {@link #getChar}) and builds one with
 * {@link Shapes#record}.
 */
public abstract class Record implements Shape {
    /** For the subclasses: the generated classes (values-and-shapes.md §2 "Generated classes") and GenericRecord. */
    protected Record() {}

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
