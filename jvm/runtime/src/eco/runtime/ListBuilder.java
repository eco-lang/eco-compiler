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
    private long[] js;
    private double[] ds;
    private int[] cs;
    private Object[] os;
    private int n;

    /** An empty builder. */
    public ListBuilder() {}

    /** The number of elements added. */
    public int size() {
        return n;
    }

    private static int grow(int cap) {
        return cap < 8 ? 8 : cap * 2;
    }

    /** Adds an Int. */
    public void addJ(long v) {
        if (js == null || n == js.length) {
            js = java.util.Arrays.copyOf(js == null ? new long[0] : js, grow(js == null ? 0 : js.length));
        }
        js[n++] = v;
    }

    /** Adds a Float. */
    public void addD(double v) {
        if (ds == null || n == ds.length) {
            ds = java.util.Arrays.copyOf(ds == null ? new double[0] : ds, grow(ds == null ? 0 : ds.length));
        }
        ds[n++] = v;
    }

    /** Adds a Char (code point). */
    public void addC(int v) {
        if (cs == null || n == cs.length) {
            cs = java.util.Arrays.copyOf(cs == null ? new int[0] : cs, grow(cs == null ? 0 : cs.length));
        }
        cs[n++] = v;
    }

    /** Adds a boxed value. */
    public void addO(Object v) {
        if (os == null || n == os.length) {
            os = java.util.Arrays.copyOf(os == null ? new Object[0] : os, grow(os == null ? 0 : os.length));
        }
        os[n++] = v;
    }

    /** Element {@code i}, an Int. */
    public long getJ(int i) {
        return js[i];
    }

    /** Element {@code i}, a Float. */
    public double getD(int i) {
        return ds[i];
    }

    /** Element {@code i}, a Char. */
    public int getC(int i) {
        return cs[i];
    }

    /** Element {@code i}, boxed. */
    public Object getO(int i) {
        return os[i];
    }

    /** The Ints as a list, first to last ({@code ConsJ} cells). */
    public Object buildJ() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(js[i], l);
        }
        return l;
    }

    /** The Floats as a list ({@code ConsD} cells). */
    public Object buildD() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(ds[i], l);
        }
        return l;
    }

    /** The Chars as a list ({@code ConsC} cells). */
    public Object buildC() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.consChar(cs[i], l);
        }
        return l;
    }

    /** The boxed values as a list (the cell class from each value's runtime class, as Shapes.cons). */
    public Object buildO() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(os[i], l);
        }
        return l;
    }
}
