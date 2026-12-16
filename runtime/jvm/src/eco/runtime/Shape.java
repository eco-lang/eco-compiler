package eco.runtime;

/**
 * The accessor API shared by the slot-indexed heap shapes, {@link Record}, {@link Custom},
 * {@link Tuple2} and {@link Tuple3} (master plan F8; design_docs/jvm-backend/values-and-shapes.md §2 "Accessor API"),
 * so that generic walkers (equality, ordering, hashing, printing) handle all four with one loop. Slot
 * kinds are {@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}; a typed getter on a slot of another
 * kind throws ClassCastException, an index out of range IndexOutOfBoundsException.
 */
public interface Shape {
    /** The number of slots. */
    int arity();

    /** The slot kind of slot {@code i}. */
    int kind(int i);

    /** Slot {@code i}, boxed (an Int, Float or Char as Long, Double or ElmChar). */
    Object get(int i);

    /** Slot {@code i}, an Int. */
    long getLong(int i);

    /** Slot {@code i}, a Float. */
    double getDouble(int i);

    /** Slot {@code i}, a Char (its code point). */
    int getChar(int i);
}
