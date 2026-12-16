package eco.runtime;

/**
 * A chunk view (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md; design_docs/jvm-backend/values-and-shapes.md §2
 * §1): a list node that is a {@link Cons} (the cell class of its kind: {@code eco.runtime.shape.ChunkJ}
 * extends {@code ConsJ}, and likewise {@code ChunkD}, {@code ChunkC}, {@code ChunkO}) and views the run
 * of elements {@code backing[offset(), end())} of an immutable typed array, followed by the list
 * {@link #next()}. Every element of a run has the view's {@link #headKind()}.
 *
 * <p>Element {@code k} of the view (relative: {@code 0 <= k < run()}) is element {@code k} of the list
 * from this node on. Chunk boundaries are not identity: equality, ordering, hashing, printing, ports and
 * JSON see only the element sequence (the JVM twin of HEAP_039). Views are made only through
 * {@link Shapes} ({@code chunkJ}/{@code chunkD}/{@code chunkC}/{@code chunkO}); nothing writes a backing
 * once a view of it exists.
 *
 * <p>Walkers reach a view through {@link Cons#chunk()} (non-null only while the run continues past the
 * head) and walk the run themselves, or use {@link ListCursor}, so that no view is made per element.
 */
public interface ListChunk {
    /** The number of elements from this view's head to the end of its run (at least 1). */
    int run();

    /** The list after the run: a Cons or {@link Empty#INSTANCE}. */
    Object next();

    /** The list from element {@code k} of the run on ({@code 0 <= k < run()}): this view when k is 0. */
    Cons viewAt(int k);

    /**
     * The backing array ({@code long[]}, {@code double[]}, {@code int[]} code points or {@code Object[]}
     * by {@link #headKind()}). Read only: never write it.
     */
    Object backing();

    /** The index of this view's head in {@link #backing()}. */
    int offset();

    /** One past the index of the run's last element in {@link #backing()}. */
    int end();

    /** The kind of every element of the run ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    int headKind();

    /** Element {@code k} of the run, boxed (an Int, Float or Char as Long, Double or ElmChar). */
    Object headAt(int k);

    /** Element {@code k} of the run, an Int; a ClassCastException if it is not one. */
    default long longAt(int k) {
        return ((Long) headAt(k)).longValue();
    }

    /** Element {@code k} of the run, a Float; a ClassCastException if it is not one. */
    default double doubleAt(int k) {
        return ((Double) headAt(k)).doubleValue();
    }

    /** Element {@code k} of the run, a Char (its code point); a ClassCastException if it is not one. */
    default int charAt(int k) {
        return ((ElmChar) headAt(k)).code;
    }

    /**
     * A new cell (the cell class of the view's kind, never a view) of element {@code k} onto
     * {@code tail}. It belongs to the caller, as {@link Cons#withTail}'s result does.
     */
    Cons cellAt(int k, Object tail);
}
