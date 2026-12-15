package eco.runtime;

/**
 * The elements of a list in an array of one slot kind, read back by index: the buffer of the inline
 * {@code eco.list.foldr} template (runtime/src/codegen/jvm/EcoToJvmList.cpp), which adds the elements
 * first to last and then calls its callee on them last to first, as {@link ListOps#foldr}. It is a
 * {@link ListBuilder} so that the template calls the same methods ({@code ListBuilder.add<x>},
 * {@code size}, {@code get<x>}) and only allocates this class; here they keep a growable array and make
 * no cell (the map family's ListBuilder builds cells forward instead; plans/jvm-phase6-03-forward-lists.md).
 * Generated code adds elements at their JVM type ({@link #addJ} long, {@link #addD} double, {@link #addC}
 * code point, {@link #addO} boxed), so nothing is boxed. One builder holds one kind; using another kind's
 * methods on it is a bug of the caller (an exception). The build methods make the list of the elements
 * (cells back to front; chunks in forced-chunk mode, {@link ChunkBuilder#rechunk}), for completeness; the
 * foldr template never calls them.
 *
 * <p>Not shared between threads; never seen by Elm code.
 */
public final class FoldrBuilder extends ListBuilder {
    private long[] js;
    private double[] ds;
    private int[] cs;
    private Object[] os;
    private int n;

    /** An empty builder. */
    public FoldrBuilder() {}

    /** The number of elements added. */
    @Override
    public int size() {
        return n;
    }

    private static int grow(int cap) {
        return cap < 8 ? 8 : cap * 2;
    }

    /** Adds an Int. */
    @Override
    public void addJ(long v) {
        if (js == null || n == js.length) {
            js = java.util.Arrays.copyOf(js == null ? new long[0] : js, grow(js == null ? 0 : js.length));
        }
        js[n++] = v;
    }

    /** Adds a Float. */
    @Override
    public void addD(double v) {
        if (ds == null || n == ds.length) {
            ds = java.util.Arrays.copyOf(ds == null ? new double[0] : ds, grow(ds == null ? 0 : ds.length));
        }
        ds[n++] = v;
    }

    /** Adds a Char (code point). */
    @Override
    public void addC(int v) {
        if (cs == null || n == cs.length) {
            cs = java.util.Arrays.copyOf(cs == null ? new int[0] : cs, grow(cs == null ? 0 : cs.length));
        }
        cs[n++] = v;
    }

    /** Adds a boxed value. */
    @Override
    public void addO(Object v) {
        if (os == null || n == os.length) {
            os = java.util.Arrays.copyOf(os == null ? new Object[0] : os, grow(os == null ? 0 : os.length));
        }
        os[n++] = v;
    }

    /** Element {@code i}, an Int. */
    @Override
    public long getJ(int i) {
        return js[i];
    }

    /** Element {@code i}, a Float. */
    @Override
    public double getD(int i) {
        return ds[i];
    }

    /** Element {@code i}, a Char. */
    @Override
    public int getC(int i) {
        return cs[i];
    }

    /** Element {@code i}, boxed. */
    @Override
    public Object getO(int i) {
        return os[i];
    }

    /** The Ints as a list ({@code ConsJ} cells); the builder is empty afterwards. */
    @Override
    public Object buildJ() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(js[i], l);
        }
        n = 0;
        return ChunkBuilder.rechunk(l);
    }

    /** The Floats as a list ({@code ConsD} cells); the builder is empty afterwards. */
    @Override
    public Object buildD() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(ds[i], l);
        }
        n = 0;
        return ChunkBuilder.rechunk(l);
    }

    /** The Chars as a list ({@code ConsC} cells); the builder is empty afterwards. */
    @Override
    public Object buildC() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.consChar(cs[i], l);
        }
        n = 0;
        return ChunkBuilder.rechunk(l);
    }

    /** The boxed values as a list (cell classes as Shapes.cons); the builder is empty afterwards. */
    @Override
    public Object buildO() {
        Object l = Empty.INSTANCE;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(os[i], l);
        }
        n = 0;
        return ChunkBuilder.rechunk(l);
    }
}
