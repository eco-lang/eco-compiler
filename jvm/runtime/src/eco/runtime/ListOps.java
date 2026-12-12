package eco.runtime;

import java.util.ArrayList;

/**
 * The {@code eco.list.*} template ops (runtime/src/codegen/EcoListOps.td) over plain {@link Cons} /
 * {@link Empty} lists. The JVM profile turns {@code list.chunks} on so that the compiler emits these
 * templates (design_docs/jvm-backend/profile.md): List.map then calls its callback first element first,
 * as eco does natively (SPAN_014/SPAN_015). There is no chunk representation on the JVM; every method
 * reproduces the callback order, short-circuiting and sharing of the native expansion
 * (runtime/src/codegen/Passes/EcoSpanTemplate.cpp), which is what Debug.log and {@code eco.value.eq}'s
 * identity fast path can observe.
 *
 * <p>The callback is applied with {@link Closure#apply} (D5). When the op names a {@code callee}, that is
 * the function the closure calls with its captures, so applying the closure is the same call. Elements,
 * accumulators and results are boxed (D4).
 */
public final class ListOps {
    private ListOps() {}

    private static final Object NIL = Empty.INSTANCE;

    /**
     * The cells {@code cells} copied in order onto {@code tail}, each keeping its own head and class
     * ({@link Cons#withTail}: no boxing of a typed head).
     */
    static Object copyCells(ArrayList<Cons> cells, Object tail) {
        Object l = tail;
        for (int i = cells.size() - 1; i >= 0; i--) {
            l = cells.get(i).withTail(l);
        }
        return l;
    }

    private static Object fromList(ArrayList<Object> xs, Object tail) {
        Object l = tail;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = Shapes.cons(xs.get(i), l);
        }
        return l;
    }

    /** {@code eco.list.map}: {@code f} over the elements first to last (SPAN_014). */
    public static Object map(Object f, Object list) {
        ArrayList<Object> out = new ArrayList<>();
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            out.add(Closure.apply1(f, c.head()));
        }
        return fromList(out, NIL);
    }

    /** {@code eco.list.indexed_map}: {@code f i x} with {@code i} (an Int) from 0, first to last. */
    public static Object indexedMap(Object f, Object list) {
        ArrayList<Object> out = new ArrayList<>();
        long i = 0;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            out.add(Closure.apply2(f, Long.valueOf(i), c.head()));
            i++;
        }
        return fromList(out, NIL);
    }

    /** {@code eco.list.map2} .. {@code map5}: {@code f} over the elements first to last, to the shortest list. */
    public static Object mapN(Object f, Object[] lists) {
        Object[] cur = lists.clone();
        ArrayList<Object> out = new ArrayList<>();
        while (true) {
            Object[] args = new Object[cur.length];
            for (int k = 0; k < cur.length; k++) {
                if (!(cur[k] instanceof Cons c)) {
                    return fromList(out, NIL);
                }
                args[k] = c.head();
                cur[k] = c.tail();
            }
            out.add(Closure.apply(f, args));
        }
    }

    /** {@code eco.list.filter}: the elements {@code f} keeps ({@code f} returns a Bool), first to last. */
    public static Object filter(Object f, Object list) {
        ArrayList<Object> out = new ArrayList<>();
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            if (Closure.apply1(f, c.head()) == Boolean.TRUE) {
                out.add(c.head());
            }
        }
        return fromList(out, NIL);
    }

    /** {@code eco.list.foldl}: {@code f x acc} over the elements first to last. */
    public static Object foldl(Object f, Object acc, Object list) {
        Object a = acc;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            a = Closure.apply2(f, c.head(), a);
        }
        return a;
    }

    /** {@code eco.list.foldr}: {@code f x acc} over the elements last to first. */
    public static Object foldr(Object f, Object acc, Object list) {
        ArrayList<Object> xs = new ArrayList<>();
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            xs.add(c.head());
        }
        Object a = acc;
        for (int i = xs.size() - 1; i >= 0; i--) {
            a = Closure.apply2(f, xs.get(i), a);
        }
        return a;
    }

    /** {@code eco.list.any}: first to last until {@code f} returns True; a Bool. */
    public static Object any(Object f, Object list) {
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            if (Closure.apply1(f, c.head()) == Boolean.TRUE) {
                return Boolean.TRUE;
            }
        }
        return Boolean.FALSE;
    }

    /** {@code eco.list.all}: first to last until {@code f} returns False; a Bool. */
    public static Object all(Object f, Object list) {
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            if (Closure.apply1(f, c.head()) != Boolean.TRUE) {
                return Boolean.FALSE;
            }
        }
        return Boolean.TRUE;
    }

    /** {@code eco.list.length}. */
    public static long length(Object list) {
        long n = 0;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            n++;
        }
        return n;
    }

    /** {@code eco.list.reverse}: a new list (Empty for an empty one). */
    public static Object reverse(Object list) {
        Object r = NIL;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            r = c.withTail(r);
        }
        return r;
    }

    /**
     * {@code eco.list.concat}: every inner list before the last non-empty one copied, that one shared as
     * the tail.
     */
    public static Object concat(Object lists) {
        ArrayList<Object> inner = new ArrayList<>();
        int last = -1;
        for (Object p = lists; p instanceof Cons c; p = c.tail()) {
            if (c.head() instanceof Cons) {
                last = inner.size();
            }
            inner.add(c.head());
        }
        if (last < 0) {
            return NIL;
        }
        ArrayList<Cons> out = new ArrayList<>();
        for (int i = 0; i < last; i++) {
            for (Object p = inner.get(i); p instanceof Cons c; p = c.tail()) {
                out.add(c);
            }
        }
        return copyCells(out, inner.get(last));
    }

    /** {@code eco.list.take}: Empty when n <= 0, the list itself when n reaches its length, else a copy. */
    public static Object take(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        if (n >= length(list)) {
            return list;
        }
        ArrayList<Cons> out = new ArrayList<>();
        Object p = list;
        for (long i = 0; i < n && p instanceof Cons c; i++, p = c.tail()) {
            out.add(c);
        }
        return copyCells(out, NIL);
    }

    /** {@code eco.list.drop}: the suffix after the first n elements, shared. */
    public static Object drop(long n, Object list) {
        Object p = list;
        for (long i = 0; i < n && p instanceof Cons c; i++) {
            p = c.tail();
        }
        return p;
    }

    /** Builder for {@code eco.list.filter_map}, whose regions the lowering emits inline: a new builder. */
    public static ArrayList<Object> builder() {
        return new ArrayList<>();
    }

    /** Adds {@code v} to a {@link #builder}. */
    public static void add(Object v, ArrayList<Object> b) {
        b.add(v);
    }

    /** The list of a {@link #builder}'s elements in order. */
    public static Object build(ArrayList<Object> b) {
        return fromList(b, NIL);
    }

    /** A sort run, sorted by insertion (EcoSpanTemplate.cpp kSortRun). */
    private static final int SORT_RUN = 16;

    /**
     * {@code eco.list.sort_with}: the native template's stable sort, comparator calls included
     * (EcoSpanTemplate.cpp sortWith): under two elements the list itself; else indices sorted by
     * insertion in runs of 16, then by bottom-up pairwise merges, where an element goes ahead of an earlier
     * one only when the comparator says GT.
     */
    public static Object sortWith(Object f, Object list) {
        ArrayList<Object> es = new ArrayList<>();
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            es.add(c.head());
        }
        int n = es.size();
        if (n < 2) {
            return list;
        }
        Object[] e = es.toArray();
        int[] src = new int[n];
        int[] dst = new int[n];
        for (int i = 0; i < n; i++) {
            src[i] = i;
        }
        for (int s = 0; s < n; s += SORT_RUN) {
            int end = Math.min(s + SORT_RUN, n);
            for (int i = s + 1; i < end; i++) {
                int v = src[i];
                int j = i;
                while (s < j && gt(f, e, src[j - 1], v)) {
                    src[j] = src[j - 1];
                    j--;
                }
                src[j] = v;
            }
        }
        for (int width = SORT_RUN; width < n; width *= 2) {
            for (int lo = 0; lo < n; lo += 2 * width) {
                int mid = Math.min(lo + width, n);
                int hi = Math.min(lo + 2 * width, n);
                int i = lo, j = mid;
                for (int k = lo; k < hi; k++) {
                    boolean leftLive = i < mid;
                    boolean takeLeft = (leftLive && j < hi) ? !gt(f, e, src[i], src[j]) : leftLive;
                    dst[k] = takeLeft ? src[i++] : src[j++];
                }
            }
            int[] t = src;
            src = dst;
            dst = t;
        }
        Object r = NIL;
        for (int i = n - 1; i >= 0; i--) {
            r = Shapes.cons(e[src[i]], r);
        }
        return r;
    }

    private static boolean gt(Object f, Object[] e, int a, int b) {
        return Rt.getTag(Closure.apply2(f, e[a], e[b])) == 2;
    }
}
