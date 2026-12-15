package eco.runtime;

/**
 * A list cell (D4): a head and a {@link #tail} (another Cons or {@link Empty#INSTANCE}). Immutable once
 * published. The abstract base of the list-cell classes (master plan F5, F8;
 * design_docs/jvm-backend/values-and-shapes.md §2): the fixed family
 * {@code eco.runtime.shape.ConsO/ConsJ/ConsD/ConsC} (the head a boxed value, a {@code long}, a
 * {@code double}, a code point {@code int}).
 *
 * <p>The tail is a field of this base, so {@link #tail()} is a plain field read whatever the subclass.
 * It is not {@code final} (JVM phase 6 K5, plans/jvm-phase6-03-forward-lists.md; invariants
 * JVM_REP_004, JVM_REP_010): the runtime's list builders make a result first to last, each new cell
 * made by {@link #withTail} or {@link Shapes} and linked by {@link #linkTail} from its predecessor. The
 * rule: <em>a cell's tail is written only by the runtime builder that allocated it, only before that
 * builder returns the list, and never after the cell is reachable from Elm code.</em> Only
 * {@code ListOps}, {@code ListBuilder} and {@code Rt} call {@link #linkTail} (it is package-private;
 * test/scripts/check-jvm-cons-tail-writes.sh checks the bytecode), so to every other reader a cell is
 * immutable. Elm values stay on the eco thread (JVM_SCHED_002), so no published cell needs the Java
 * memory model's final-field guarantee.
 *
 * <p>Java code reads a cell through {@link #head()}, {@link #tail()}, {@link #headKind()} and the
 * typed {@link #headLong()}, {@link #headDouble()}, {@link #headChar()}, copies one onto a new tail with
 * {@link #withTail}, and builds one with {@link Shapes#cons} (or the typed
 * {@code Shapes.cons(long, Object)}, {@code cons(double, Object)}, {@code consChar(int, Object)}).
 *
 * <p><b>Chunk views</b> (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md). A list may also hold
 * chunk views, {@code eco.runtime.shape.ChunkJ/ChunkD/ChunkC/ChunkO}: subclasses of the cell classes
 * ({@link ListChunk}) that view a run of an immutable backing array, made only through
 * {@code Shapes.chunkJ} etc. A view's head is the inherited typed field; its {@link #tail} field is
 * <em>null while its run continues</em> past the head, and {@link #tail()} then computes the next view
 * ({@link #restOfRun}). So every walker that uses {@link #tail()} is correct over chunks with no change
 * (one view per element: slow, never wrong); a walker that sees big lists asks {@link #chunk()} and walks
 * the run itself ({@link ListChunk}, {@link ListCursor}). A view at its run's last element has its
 * {@code next} as its tail field and reads exactly as a cell. The field is null nowhere else: a cell's
 * tail is never null. Generated code must read the tail through {@link #tail()}, never with
 * {@code getfield}, once views exist (eco-jvmc, plan 04 S1).
 */
public abstract class Cons {
    /**
     * The tail: another Cons or {@link Empty#INSTANCE}; null only in a chunk view whose run continues
     * (see above). Read it with {@link #tail()}. Only the constructor and {@link #linkTail} write it.
     */
    public Object tail;

    /** For subclasses (the head is the subclass's typed field). */
    protected Cons(Object tail) {
        this.tail = tail;
    }

    /** The head, boxed (an Int, Float or Char as Long, Double or ElmChar). */
    public abstract Object head();

    /**
     * The tail: another Cons or {@link Empty#INSTANCE}. For a cell the field; for a chunk view whose run
     * continues, a new view one element on. Final and small, so it inlines everywhere.
     */
    public final Object tail() {
        Object t = tail;
        return t != null ? t : restOfRun();
    }

    /**
     * The tail of a chunk view whose run continues (its tail field is null): the view one element on.
     * Overridden only by the chunk views; a cell's tail field is never null, so this is never reached on
     * one.
     */
    protected Object restOfRun() {
        throw new IllegalStateException("a list cell's tail is never null");
    }

    /**
     * This node as a chunk view whose run continues past its head, or null: null for every cell, and for
     * a view at its run's last element (which reads as a cell: its tail is its {@code next}). A walker
     * that sees big lists tests this and walks the run ({@link ListChunk#run()} elements, then
     * {@link ListChunk#next()}) instead of calling {@link #tail()} per element.
     */
    public final ListChunk chunk() {
        return tail == null ? (ListChunk) this : null;
    }

    /**
     * Links a cell that a runtime list builder has just made and not yet returned to {@code next}: the
     * following cell of the list being built, or the shared rest of the result (never null). The
     * write-before-publication rule above: never on a cell the builder did not allocate itself, and never
     * once the list has been handed out.
     */
    final void linkTail(Object next) {
        assert !(this instanceof ListChunk) && next != null : "linkTail: only on a builder's own cell";
        this.tail = next;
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

    /**
     * A new cell of the same class with this cell's head and {@code newTail} as its tail (no boxing). The
     * new cell belongs to the caller, so a runtime builder may {@link #linkTail} it before it returns.
     */
    public abstract Cons withTail(Object newTail);
}
