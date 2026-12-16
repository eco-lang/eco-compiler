package eco.runtime;

/**
 * A list built first to last, for the {@code eco.list.*} templates that the lowering expands inline with
 * a direct call of their callee (runtime/src/codegen/jvm/EcoToJvmList.cpp: map, indexed_map, filter,
 * filter_map, map2..map5; plans/jvm-phase3-08-shape-lowering.md, "Typed list templates") and for
 * {@link ListOps}. Generated code adds elements at their JVM type ({@link #addJ} long, {@link #addD}
 * double, {@link #addC} code point, {@link #addO} boxed), so nothing is boxed, and then takes the list
 * with {@link #buildJ} etc.
 *
 * <p>Each add makes the element's cell at once ({@link Shapes}: a typed {@code ConsJ/ConsD/ConsC} for a
 * raw Int, Float or Char, the class of the value for a boxed one) with the empty tail and links the
 * previous cell to it (JVM phase 6 K5, plans/jvm-phase6-03-forward-lists.md; the write-before-publication
 * rule of {@link Cons}, invariant JVM_REP_010). No array is grown and no cell is made twice. A build hands
 * the list out and forgets it, so no later add can reach a published cell. The result is cells (the map
 * family returns cells, JVM_LIST_003), except in forced-chunk mode, where it is rebuilt as chunks
 * ({@link ChunkBuilder#rechunk}).
 *
 * <p>foldr, which reads its elements last to first with {@link #size} and {@link #getJ} etc., allocates the
 * subclass {@link FoldrBuilder} (an array per kind, no cells) and calls the same methods, so the lowering
 * only changes the class it allocates. On a plain ListBuilder those index reads remain for programs
 * lowered before that split: they make an array of the cells on first use.
 *
 * <p>Not shared between threads; never seen by Elm code.
 */
public class ListBuilder {
    /** The first cell, or null while nothing has been added. */
    private Cons first;
    /** The last cell (its tail Empty until the next add links it), or null while nothing has been added. */
    private Cons last;
    /** The cells by index, made on demand by the compatibility reads ({@link #getJ} etc.). */
    private Cons[] got;

    /** An empty builder. */
    public ListBuilder() {}

    private void link(Cons cell) {
        Cons l = last;
        if (l == null) {
            first = cell;
        } else {
            l.linkTail(cell);
        }
        last = cell;
    }

    /** Adds an Int. */
    public void addJ(long v) {
        link(Shapes.cons(v, Empty.INSTANCE));
    }

    /** Adds a Float. */
    public void addD(double v) {
        link(Shapes.cons(v, Empty.INSTANCE));
    }

    /** Adds a Char (code point). */
    public void addC(int v) {
        link(Shapes.consChar(v, Empty.INSTANCE));
    }

    /** Adds a boxed value (its cell class from the value's runtime class, as {@link Shapes#cons}). */
    public void addO(Object v) {
        link(Shapes.cons(v, Empty.INSTANCE));
    }

    /** The list, first to last; the builder is empty afterwards. */
    private Object take() {
        Cons f = first;
        first = null;
        last = null;
        got = null;
        return f == null ? Empty.INSTANCE : ChunkBuilder.rechunk(f);
    }

    /** The Ints as a list, first to last ({@code ConsJ} cells). */
    public Object buildJ() {
        return take();
    }

    /** The Floats as a list ({@code ConsD} cells). */
    public Object buildD() {
        return take();
    }

    /** The Chars as a list ({@code ConsC} cells). */
    public Object buildC() {
        return take();
    }

    /** The boxed values as a list (the cell class from each value's runtime class, as Shapes.cons). */
    public Object buildO() {
        return take();
    }

    // --- Compatibility: index reads for programs lowered before FoldrBuilder ----------------------------

    /** The number of elements added (a walk of the cells; programs lowered now use FoldrBuilder). */
    public int size() {
        int n = 0;
        for (Object p = first; p instanceof Cons c; p = c.tail()) {
            n++;
        }
        return n;
    }

    /** The cells by index, made once. */
    private Cons[] cells() {
        if (got == null) {
            Cons[] a = new Cons[size()];
            int k = 0;
            for (Object p = first; p instanceof Cons c; p = c.tail()) {
                a[k++] = c;
            }
            got = a;
        }
        return got;
    }

    /** Element {@code i}, an Int. */
    public long getJ(int i) {
        return cells()[i].headLong();
    }

    /** Element {@code i}, a Float. */
    public double getD(int i) {
        return cells()[i].headDouble();
    }

    /** Element {@code i}, a Char. */
    public int getC(int i) {
        return cells()[i].headChar();
    }

    /** Element {@code i}, boxed. */
    public Object getO(int i) {
        return cells()[i].head();
    }
}
