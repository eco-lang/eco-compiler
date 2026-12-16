package eco.runtime;

/**
 * A position in a list as a {@code (node, idx)} pair (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md
 * S2; the Java analogue of native's EcoListCursor): walks cells and chunk views ({@link ListChunk}) alike
 * without making a view per element. In a cell the position is the cell; in a view whose run continues it
 * is an index into the run, read through {@link ListChunk}.
 *
 * <pre>
 * for (ListCursor c = new ListCursor(list); c.more(); c.advance()) {
 *     ... c.headKind(), c.headLong(), c.head() ...
 * }
 * </pre>
 *
 * <p>Typed reads follow {@link Cons}: {@link #headLong()} of an element that is not an Int is a
 * ClassCastException. {@link #rest()} turns the position back into a list value (a view only when the
 * position is inside a run); {@link #cellOnto} copies the current element into a new cell. Small and
 * final, so a walk that keeps it local is scalar-replaced. Not shared between threads.
 */
public final class ListCursor {
    /** The current node (a Cons), or the list's end (Empty, or whatever ended an ill-formed list). */
    private Object node;
    /** {@code node} as a chunk view while its run continues past the current element's run start; else null. */
    private ListChunk run;
    /** The current element's index in {@link #run} (relative to {@code node}; 0 when {@code run} is null). */
    private int idx;
    /** The length of {@link #run} ({@link ListChunk#run()}). */
    private int len;

    /** A cursor at the first element of {@code list} (at the end for Empty). */
    public ListCursor(Object list) {
        enter(list);
    }

    private void enter(Object l) {
        node = l;
        idx = 0;
        ListChunk r = l instanceof Cons c ? c.chunk() : null;
        run = r;
        if (r != null) {
            len = r.run();
        }
    }

    /** True while the cursor is at an element (false at the end of the list). */
    public boolean more() {
        return node instanceof Cons;
    }

    /** Moves to the next element ({@link #more()} must be true). */
    public void advance() {
        ListChunk r = run;
        if (r != null) {
            if (++idx < len) {
                return;
            }
            enter(r.next());
        } else {
            enter(((Cons) node).tail());
        }
    }

    /**
     * Moves on by at most {@code n} elements, a run at a time inside chunks; returns how many it moved
     * (less than {@code n} only when the list ended).
     */
    public long skip(long n) {
        long done = 0;
        while (done < n && node instanceof Cons c) {
            ListChunk r = run;
            if (r != null) {
                int left = len - idx;
                if (n - done < left) {
                    idx += (int) (n - done);
                    return n;
                }
                done += left;
                enter(r.next());
            } else {
                done++;
                enter(c.tail());
            }
        }
        return done;
    }

    /** The number of elements left in the current run (1 at a cell, 0 at the end). */
    public int leftInRun() {
        return run != null ? len - idx : node instanceof Cons ? 1 : 0;
    }

    /** The kind of the current element ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public int headKind() {
        return ((Cons) node).headKind(); // every element of a run has its view's kind
    }

    /** The current element, boxed (an Int, Float or Char as Long, Double or ElmChar). */
    public Object head() {
        ListChunk r = run;
        return r == null ? ((Cons) node).head() : r.headAt(idx);
    }

    /** The current element, an Int; a ClassCastException if it is not one. */
    public long headLong() {
        ListChunk r = run;
        return r == null ? ((Cons) node).headLong() : r.longAt(idx);
    }

    /** The current element, a Float; a ClassCastException if it is not one. */
    public double headDouble() {
        ListChunk r = run;
        return r == null ? ((Cons) node).headDouble() : r.doubleAt(idx);
    }

    /** The current element, a Char (its code point); a ClassCastException if it is not one. */
    public int headChar() {
        ListChunk r = run;
        return r == null ? ((Cons) node).headChar() : r.charAt(idx);
    }

    /**
     * The list from the current element on, as a value: the node itself, or a view into the run when the
     * position is past the view's head; the list's end when {@link #more()} is false.
     */
    public Object rest() {
        return run == null || idx == 0 ? node : run.viewAt(idx);
    }

    /** The list after the current element ({@link #more()} must be true). */
    public Object restAfter() {
        ListChunk r = run;
        if (r == null) {
            return ((Cons) node).tail();
        }
        return idx + 1 < len ? r.viewAt(idx + 1) : r.next();
    }

    /**
     * A new cell of the current element onto {@code tail}, of the element's cell class (never a view):
     * {@code Cons.withTail} for a cell. It belongs to the caller ({@link Cons#withTail}).
     */
    public Cons cellOnto(Object tail) {
        ListChunk r = run;
        return r == null ? ((Cons) node).withTail(tail) : r.cellAt(idx, tail);
    }

    /**
     * A Cons whose head is the current element: the cell itself, or for an element of a run a new cell
     * onto Empty. For code that keeps elements (to read their heads or copy them with {@code withTail}),
     * never their positions.
     */
    public Cons headCell() {
        ListChunk r = run;
        return r == null ? (Cons) node : r.cellAt(idx, Empty.INSTANCE);
    }

    /** True when both cursors are at the same position of the same list (so the rest is shared). */
    public boolean sameAs(ListCursor o) {
        return node == o.node && idx == o.idx;
    }
}
