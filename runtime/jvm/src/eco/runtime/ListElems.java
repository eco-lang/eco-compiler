package eco.runtime;

/**
 * The elements of a list gathered into one typed array, for the sorts (JVM phase 6 K7, plan 04 S4:
 * {@code ListOps.sortWith} and the List kernel's {@code sortWith}/{@code sortBy}). The elements' kind
 * decides the array: all Ints a {@code long[]}, all Floats a {@code double[]}, all Chars an {@code int[]}
 * (code points), anything else (or a mix of kinds) an {@code Object[]} of the boxed values. Each element is
 * classified by its value ({@link Shapes#kindOf} for a boxed cell's head), so a {@code ConsO} cell holding a
 * {@code Long} counts as an Int. Chunk runs are gathered a run at a time, cells one by one: no view and no
 * cell is made per element.
 *
 * <p>Callbacks get the elements through their typed entries ({@code call_J_O}, {@code call_JJ_O}, ...;
 * any entry is correct on any closure, closures-and-calls.md §4), as the cell walkers do. {@link #list} makes the
 * result, a permutation of the elements, through {@link ChunkBuilder} (chunks from
 * {@link ChunkBuilder#MIN} elements, else cells).
 */
public final class ListElems {
    /** The number of elements. */
    public final int n;
    /** Their common kind ({@link Shapes#KIND_BOXED} when they are not all Ints, Floats or Chars). */
    public final int kind;
    private final long[] js;
    private final double[] ds;
    private final int[] cs;
    private final Object[] os;

    private ListElems(int n, int kind, long[] js, double[] ds, int[] cs, Object[] os) {
        this.n = n;
        this.kind = kind;
        this.js = js;
        this.ds = ds;
        this.cs = cs;
        this.os = os;
    }

    /** The kind of the head of {@code c} by value: a typed cell's kind, else the kind of its head's class. */
    private static int valueKind(Cons c) {
        int k = c.headKind();
        return k != Shapes.KIND_BOXED ? k : Shapes.kindOf(c.head());
    }

    /** The elements of {@code list}, in order. */
    public static ListElems of(Object list) {
        long len = ListOps.length(list);
        if (len > Integer.MAX_VALUE - 8) {
            throw new IllegalStateException("list too long to sort: " + len);
        }
        int n = (int) len;
        if (n == 0) {
            return new ListElems(0, Shapes.KIND_BOXED, null, null, null, new Object[0]);
        }
        // One kind for all? (a walk of the cells and of each run's first element)
        Cons first = (Cons) list;
        int kind = valueKind(first);
        for (Object p = list; p instanceof Cons c && kind != Shapes.KIND_BOXED; ) {
            ListChunk ch = c.chunk();
            if (valueKind(c) != kind) {
                kind = Shapes.KIND_BOXED;
            }
            p = ch == null ? c.tail() : ch.next();
        }
        int i = 0;
        switch (kind) {
            case Shapes.KIND_INT -> {
                long[] a = new long[n];
                for (Object p = list; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a[i++] = c.headKind() == Shapes.KIND_INT ? c.headLong() : ((Long) c.head()).longValue();
                        p = c.tail();
                    } else {
                        int r = ch.run();
                        System.arraycopy(ch.backing(), ch.offset(), a, i, r);
                        i += r;
                        p = ch.next();
                    }
                }
                return new ListElems(n, kind, a, null, null, null);
            }
            case Shapes.KIND_FLOAT -> {
                double[] a = new double[n];
                for (Object p = list; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a[i++] = c.headKind() == Shapes.KIND_FLOAT ? c.headDouble() : ((Double) c.head()).doubleValue();
                        p = c.tail();
                    } else {
                        int r = ch.run();
                        System.arraycopy(ch.backing(), ch.offset(), a, i, r);
                        i += r;
                        p = ch.next();
                    }
                }
                return new ListElems(n, kind, null, a, null, null);
            }
            case Shapes.KIND_CHAR -> {
                int[] a = new int[n];
                for (Object p = list; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a[i++] = c.headKind() == Shapes.KIND_CHAR ? c.headChar() : ((ElmChar) c.head()).code;
                        p = c.tail();
                    } else {
                        int r = ch.run();
                        System.arraycopy(ch.backing(), ch.offset(), a, i, r);
                        i += r;
                        p = ch.next();
                    }
                }
                return new ListElems(n, kind, null, null, a, null);
            }
            default -> {
                Object[] a = new Object[n];
                for (Object p = list; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a[i++] = c.head();
                        p = c.tail();
                    } else {
                        for (int k = 0, r = ch.run(); k < r; k++) {
                            a[i++] = ch.headAt(k);
                        }
                        p = ch.next();
                    }
                }
                return new ListElems(n, Shapes.KIND_BOXED, null, null, null, a);
            }
        }
    }

    /** {@code f} on element {@code i}, the result boxed. */
    public Object applyO(Closure f, int i) {
        return switch (kind) {
            case Shapes.KIND_INT -> f.call_J_O(js[i]);
            case Shapes.KIND_FLOAT -> f.call_D_O(ds[i]);
            case Shapes.KIND_CHAR -> f.call_C_O(cs[i]);
            default -> f.call1(os[i]);
        };
    }

    /** {@code f} on element {@code i}, an Int result. */
    public long applyJ(Closure f, int i) {
        return switch (kind) {
            case Shapes.KIND_INT -> f.call_J_J(js[i]);
            case Shapes.KIND_FLOAT -> f.call_D_J(ds[i]);
            case Shapes.KIND_CHAR -> f.call_C_J(cs[i]);
            default -> f.call_O_J(os[i]);
        };
    }

    /** {@code f} on element {@code i}, a Float result. */
    public double applyD(Closure f, int i) {
        return switch (kind) {
            case Shapes.KIND_INT -> f.call_J_D(js[i]);
            case Shapes.KIND_FLOAT -> f.call_D_D(ds[i]);
            case Shapes.KIND_CHAR -> f.call_C_D(cs[i]);
            default -> f.call_O_D(os[i]);
        };
    }

    /** {@code f} on element {@code i}, a Char result (a code point). */
    public int applyC(Closure f, int i) {
        return switch (kind) {
            case Shapes.KIND_INT -> f.call_J_C(js[i]);
            case Shapes.KIND_FLOAT -> f.call_D_C(ds[i]);
            case Shapes.KIND_CHAR -> f.call_C_C(cs[i]);
            default -> f.call_O_C(os[i]);
        };
    }

    /** {@code f x y} on elements {@code i} and {@code j}, the result boxed (both of {@link #kind}). */
    public Object apply2O(Closure f, int i, int j) {
        return switch (kind) {
            case Shapes.KIND_INT -> f.call_JJ_O(js[i], js[j]);
            case Shapes.KIND_FLOAT -> f.call_DD_O(ds[i], ds[j]);
            case Shapes.KIND_CHAR -> f.call_CC_O(cs[i], cs[j]);
            default -> f.call2(os[i], os[j]);
        };
    }

    /** The elements in the order {@code perm} (a permutation of {@code 0 .. n-1}) as a new list. */
    public Object list(int[] perm) {
        int m = perm.length;
        if (!ChunkBuilder.worth(m)) {
            Object l = Empty.INSTANCE;
            for (int i = m - 1; i >= 0; i--) {
                int e = perm[i];
                l = switch (kind) {
                    case Shapes.KIND_INT -> Shapes.cons(js[e], l);
                    case Shapes.KIND_FLOAT -> Shapes.cons(ds[e], l);
                    case Shapes.KIND_CHAR -> Shapes.consChar(cs[e], l);
                    default -> Shapes.cons(os[e], l);
                };
            }
            return l;
        }
        ChunkBuilder b = ChunkBuilder.forward(m, Empty.INSTANCE);
        switch (kind) {
            case Shapes.KIND_INT -> {
                for (int e : perm) {
                    b.addJ(js[e]);
                }
            }
            case Shapes.KIND_FLOAT -> {
                for (int e : perm) {
                    b.addD(ds[e]);
                }
            }
            case Shapes.KIND_CHAR -> {
                for (int e : perm) {
                    b.addC(cs[e]);
                }
            }
            default -> {
                for (int e : perm) {
                    b.addO(os[e]);
                }
            }
        }
        return b.finish();
    }
}
