package eco.runtime;

import eco.runtime.shape.ChunkD;
import eco.runtime.shape.ChunkJ;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import java.util.Arrays;

/**
 * R4 prototype: chunk producers and chunk-aware walks for Int and Float lists. A list is cells and
 * {@link ListChunk} views mixed freely; a node whose {@code tail} field is null is a chunk view whose tail is
 * computed (a view with a run of one, or a memoised one, has its tail and is walked as a cell).
 */
public final class Chunks {
    private Chunks() {}

    static final Object NIL = Empty.INSTANCE;
    /** Producers make chunks (else cells, as today). */
    public static final boolean ON = !Boolean.getBoolean("r4.off");
    /** take of a prefix of one chunk's run shares the backing (O(1)) instead of copying. */
    static final boolean SHARE = Boolean.getBoolean("r4.share");
    /** Fewer elements than this are built as cells (native: 4). */
    static final int MIN = 4;

    /** 1 Int, 2 Float, else -1 (an element of another kind, or a boxed one that is not a Long/Double). */
    static int kindOf(Cons c) {
        int k = c.headKind();
        if (k == Shapes.KIND_INT || k == Shapes.KIND_FLOAT) {
            return k;
        }
        Object h = c.head();
        return h instanceof Long ? Shapes.KIND_INT : h instanceof Double ? Shapes.KIND_FLOAT : -1;
    }

    static long longOf(Cons c) {
        return c instanceof ConsJ j ? j.head : ((Long) c.head()).longValue();
    }

    static double doubleOf(Cons c) {
        return c instanceof ConsD d ? d.head : ((Double) c.head()).doubleValue();
    }

    /** List.range lo hi as one chunk (cells under MIN elements). */
    public static Object range(long lo, long hi) {
        if (hi < lo) {
            return NIL;
        }
        long n = hi - lo + 1;
        if (!ON || n < MIN || n > Integer.MAX_VALUE - 8) {
            Object l = NIL;
            for (long i = hi; i >= lo; i--) {
                l = new ConsJ(i, l);
            }
            return l;
        }
        long[] a = new long[(int) n];
        for (int i = 0; i < a.length; i++) {
            a[i] = lo + i;
        }
        return new ChunkJ(a, 0, a.length, NIL);
    }

    /** The number of elements: O(cells + chunks). */
    public static long length(Object list) {
        long n = 0;
        Object p = list;
        while (p instanceof Cons c) {
            Object t = c.tail;
            if (t == null) {
                ListChunk ch = (ListChunk) c;
                n += ch.run();
                p = ch.next();
            } else {
                n++;
                p = t;
            }
        }
        return n;
    }

    /** The suffix after n elements: walks cells, skips whole runs, one view inside a run. */
    public static Object drop(long n, Object list) {
        Object p = list;
        long k = n;
        while (k > 0 && p instanceof Cons c) {
            Object t = c.tail;
            if (t == null) {
                ListChunk ch = (ListChunk) c;
                int r = ch.run();
                if (k < r) {
                    return ch.viewAt((int) k);
                }
                k -= r;
                p = ch.next();
            } else {
                k--;
                p = t;
            }
        }
        return p;
    }

    // ---- gathering Int / Float elements forward ------------------------------------------------------------

    /** Elements gathered forward, at most a limit; {@code more} when the list has elements beyond them. */
    static final class JBuf {
        long[] a = new long[16];
        int n;
        boolean more;
        boolean bad; // an element not an Int

        void need(int k) {
            if (n + k > a.length) {
                a = Arrays.copyOf(a, Math.max(a.length * 2, n + k));
            }
        }
    }

    static final class DBuf {
        double[] a = new double[16];
        int n;
        boolean more;
        boolean bad;

        void need(int k) {
            if (n + k > a.length) {
                a = Arrays.copyOf(a, Math.max(a.length * 2, n + k));
            }
        }
    }

    static JBuf gatherJ(Object list, long limit) {
        JBuf b = new JBuf();
        Object p = list;
        while (p instanceof Cons c) {
            if (b.n >= limit) {
                b.more = true;
                return b;
            }
            Object t = c.tail;
            if (t == null && c instanceof ChunkJ ch) {
                int r = ch.end - ch.off;
                int take = (int) Math.min(r, limit - b.n);
                b.need(take);
                System.arraycopy(ch.a, ch.off, b.a, b.n, take);
                b.n += take;
                if (take < r) {
                    b.more = true;
                    return b;
                }
                p = ch.next;
            } else {
                if (t == null || kindOf(c) != Shapes.KIND_INT) {
                    b.bad = true;
                    return b;
                }
                b.need(1);
                b.a[b.n++] = longOf(c);
                p = t;
            }
        }
        return b;
    }

    static DBuf gatherD(Object list, long limit) {
        DBuf b = new DBuf();
        Object p = list;
        while (p instanceof Cons c) {
            if (b.n >= limit) {
                b.more = true;
                return b;
            }
            Object t = c.tail;
            if (t == null && c instanceof ChunkD ch) {
                int r = ch.end - ch.off;
                int take = (int) Math.min(r, limit - b.n);
                b.need(take);
                System.arraycopy(ch.a, ch.off, b.a, b.n, take);
                b.n += take;
                if (take < r) {
                    b.more = true;
                    return b;
                }
                p = ch.next;
            } else {
                if (t == null || kindOf(c) != Shapes.KIND_FLOAT) {
                    b.bad = true;
                    return b;
                }
                b.need(1);
                b.a[b.n++] = doubleOf(c);
                p = t;
            }
        }
        return b;
    }

    static Object cellsJ(long[] a, int from, int to, Object tail) {
        Object l = tail;
        for (int i = to - 1; i >= from; i--) {
            l = new ConsJ(a[i], l);
        }
        return l;
    }

    static Object cellsD(double[] a, int from, int to, Object tail) {
        Object l = tail;
        for (int i = to - 1; i >= from; i--) {
            l = new ConsD(a[i], l);
        }
        return l;
    }

    /** A list of a[0, n) then tail: a chunk from MIN elements on. */
    static Object listJ(long[] a, int n, Object tail) {
        if (n < MIN) {
            return cellsJ(a, 0, n, tail);
        }
        long[] e = a.length - n > 64 ? Arrays.copyOf(a, n) : a;
        return new ChunkJ(e, 0, n, tail);
    }

    static Object listD(double[] a, int n, Object tail) {
        if (n < MIN) {
            return cellsD(a, 0, n, tail);
        }
        double[] e = a.length - n > 64 ? Arrays.copyOf(a, n) : a;
        return new ChunkD(e, 0, n, tail);
    }

    /** The kind of the list's first element when chunks are on and it is Int or Float, else -1. */
    static int chunkKind(Object list) {
        return ON && list instanceof Cons c ? kindOf(c) : -1;
    }

    /** take n (n > 0, list a Cons): a chunk copy, the list itself when n reaches its length; null to fall back. */
    public static Object take(long n, Object list) {
        int k = chunkKind(list);
        if (SHARE && list instanceof ListChunk ch && ((Cons) list).tail == null && n <= ch.run()) {
            if (n == ch.run() && ch.next() == NIL) {
                return list;
            }
            if (list instanceof ChunkJ cj) {
                return n < MIN ? cellsJ(cj.a, cj.off, cj.off + (int) n, NIL) : new ChunkJ(cj.a, cj.off, cj.off + (int) n, NIL);
            }
            if (list instanceof ChunkD cd) {
                return n < MIN ? cellsD(cd.a, cd.off, cd.off + (int) n, NIL) : new ChunkD(cd.a, cd.off, cd.off + (int) n, NIL);
            }
        }
        if (k == Shapes.KIND_INT) {
            JBuf b = gatherJ(list, n);
            if (!b.bad) {
                return b.more ? listJ(b.a, b.n, NIL) : list;
            }
        } else if (k == Shapes.KIND_FLOAT) {
            DBuf b = gatherD(list, n);
            if (!b.bad) {
                return b.more ? listD(b.a, b.n, NIL) : list;
            }
        }
        return null;
    }

    /** a ++ b (both non-empty): a copied into a chunk whose next is b; null to fall back. */
    public static Object append(Object a, Object b) {
        int k = chunkKind(a);
        if (k == Shapes.KIND_INT) {
            JBuf x = gatherJ(a, Long.MAX_VALUE);
            if (!x.bad) {
                return listJ(x.a, x.n, b);
            }
        } else if (k == Shapes.KIND_FLOAT) {
            DBuf x = gatherD(a, Long.MAX_VALUE);
            if (!x.bad) {
                return listD(x.a, x.n, b);
            }
        }
        return null;
    }

    /** reverse (list a Cons): one chunk filled from the back; null to fall back. */
    public static Object reverse(Object list) {
        int k = chunkKind(list);
        if (k == Shapes.KIND_INT) {
            JBuf x = gatherJ(list, Long.MAX_VALUE);
            if (!x.bad) {
                long[] r = new long[x.n];
                for (int i = 0; i < x.n; i++) {
                    r[i] = x.a[x.n - 1 - i];
                }
                return listJ(r, x.n, NIL);
            }
        } else if (k == Shapes.KIND_FLOAT) {
            DBuf x = gatherD(list, Long.MAX_VALUE);
            if (!x.bad) {
                double[] r = new double[x.n];
                for (int i = 0; i < x.n; i++) {
                    r[i] = x.a[x.n - 1 - i];
                }
                return listD(r, x.n, NIL);
            }
        }
        return null;
    }
}
