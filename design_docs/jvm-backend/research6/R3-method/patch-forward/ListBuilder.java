package eco.runtime;

/**
 * A growable sequence of list elements of one slot kind, for the {@code eco.list.*} templates that the
 * lowering expands inline with a direct call of their callee (runtime/src/codegen/jvm/EcoToJvmList.cpp;
 * plans/jvm-phase3-08-shape-lowering.md, "Typed list templates"). Generated code adds elements at their
 * JVM type ({@link #addJ} long, {@link #addD} double, {@link #addC} code point, {@link #addO} boxed), so
 * nothing is boxed, and then either builds the list first to last ({@link #buildJ} etc., the cells made
 * back to front through {@link Shapes}) or reads the elements back by index ({@link #getJ} etc.: foldr's
 * last-to-first walk). One builder holds one kind; using another kind's methods on it is a bug of the
 * caller (an exception).
 *
 * <p>Not shared between threads; never seen by Elm code.
 */
public final class ListBuilder {
    // R3 prototype: the cells are made forward as elements are added (each linked by writing its
    // predecessor's tail before the list is published); getX materialises an array from them (foldr).
    private Cons head;
    private Cons last;
    private int n;
    private long[] js;
    private double[] ds;
    private int[] cs;
    private Object[] os;

    /** An empty builder. */
    public ListBuilder() {}

    /** The number of elements added. */
    public int size() {
        return n;
    }

    private void link(Cons cell) {
        if (last == null) {
            head = cell;
        } else {
            last.tail = cell;
        }
        last = cell;
        n++;
    }

    /** Adds an Int. */
    public void addJ(long v) {
        link(new eco.runtime.shape.ConsJ(v, Empty.INSTANCE));
    }

    /** Adds a Float. */
    public void addD(double v) {
        link(new eco.runtime.shape.ConsD(v, Empty.INSTANCE));
    }

    /** Adds a Char (code point). */
    public void addC(int v) {
        link((Cons) Shapes.consChar(v, Empty.INSTANCE));
    }

    /** Adds a boxed value. */
    public void addO(Object v) {
        link((Cons) Shapes.cons(v, Empty.INSTANCE));
    }

    /** Element {@code i}, an Int. */
    public long getJ(int i) {
        if (js == null) {
            js = new long[n];
            int k = 0;
            for (Object p = head; p instanceof Cons c; p = c.tail) {
                js[k++] = c.headLong();
            }
        }
        return js[i];
    }

    /** Element {@code i}, a Float. */
    public double getD(int i) {
        if (ds == null) {
            ds = new double[n];
            int k = 0;
            for (Object p = head; p instanceof Cons c; p = c.tail) {
                ds[k++] = c.headDouble();
            }
        }
        return ds[i];
    }

    /** Element {@code i}, a Char. */
    public int getC(int i) {
        if (cs == null) {
            cs = new int[n];
            int k = 0;
            for (Object p = head; p instanceof Cons c; p = c.tail) {
                cs[k++] = c.headChar();
            }
        }
        return cs[i];
    }

    /** Element {@code i}, boxed. */
    public Object getO(int i) {
        if (os == null) {
            os = new Object[n];
            int k = 0;
            for (Object p = head; p instanceof Cons c; p = c.tail) {
                os[k++] = c.head();
            }
        }
        return os[i];
    }

    private Object done() {
        return head == null ? Empty.INSTANCE : head;
    }

    /** The Ints as a list, first to last. */
    public Object buildJ() {
        return done();
    }

    /** The Floats as a list. */
    public Object buildD() {
        return done();
    }

    /** The Chars as a list. */
    public Object buildC() {
        return done();
    }

    /** The boxed values as a list. */
    public Object buildO() {
        return done();
    }
}
