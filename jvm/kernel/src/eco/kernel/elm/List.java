package eco.kernel.elm;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/core {@code List} kernel ({@code Elm_Kernel_List_*}, sub-plan 06), a port of
 * elm-kernel-cpp/src/core/ListExports.cpp and the {@code ListOps} shunts it forwards to
 * (runtime/src/allocator/ListOps.hpp).
 *
 * <p>Representation (D4): a list is {@link Cons} cells ending in {@link Empty#INSTANCE}; every head
 * is boxed ({@code Long}, {@code Double}, {@link ElmChar}, {@code Boolean} or any value). Natively the
 * {@code _Int}, {@code _Float} and {@code _Char} variants choose the slot kind a result is stored in;
 * on the JVM every head is boxed, so each variant is its root form (a closure's result already comes
 * back boxed, D5).
 *
 * <p>Every function iterates: none recurses on the length of a list. Closures are called only through
 * {@link Closure#apply}, first element first, once per element, as natively.
 *
 * <p>In this package {@code List} and {@code String} name kernel classes, so the Java ones are
 * written in full.
 */
public final class List {
    private List() {}

    // --- Helpers -------------------------------------------------------------------------------------

    /** The elements of {@code list} in order. */
    static Object[] toObjects(Object list) {
        int n = 0;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            n++;
        }
        Object[] out = new Object[n];
        int i = 0;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            out[i++] = c.head();
        }
        return out;
    }

    /** The list of {@code xs[0 .. n)} in order, ending in {@code tail}. */
    static Object fromObjects(Object[] xs, int n, Object tail) {
        Object l = tail;
        for (int i = n - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    // --- cons (ListExports.cpp:560-588) ----------------------------------------------------------------

    /** {@code Elm_Kernel_List_cons}: {@code head :: tail}. */
    public static Object cons(Object head, Object tail) {
        return Shapes.cons(head, tail);
    }

    /** {@code Elm_Kernel_List_cons_Int}: the head arrives raw; the factory stores it (D4). */
    public static Object cons_Int(long head, Object tail) {
        return Shapes.cons(head, tail);
    }

    /** {@code Elm_Kernel_List_cons_Float}. */
    public static Object cons_Float(double head, Object tail) {
        return Shapes.cons(head, tail);
    }

    /** {@code Elm_Kernel_List_cons_Char}: the head is a code point. */
    public static Object cons_Char(int head, Object tail) {
        return Shapes.consChar(head, tail);
    }

    // --- fromArray / toArray (ListExports.cpp:590-627) ---------------------------------------------------

    /**
     * {@code Elm_Kernel_List_fromArray}: identity on a list, as natively (eco types the kernel
     * {@code List a -> List a}; {@code String.split} already returns a list). A JsArray
     * ({@code Object[]}), which no well-typed program passes, is converted for robustness.
     */
    public static Object fromArray(Object array) {
        if (array instanceof Object[] a) {
            return fromObjects(a, a.length, Empty.INSTANCE);
        }
        return array;
    }

    /**
     * {@code Elm_Kernel_List_toArray}: identity on a list ({@code []} included), as natively; it feeds
     * {@code String.join}, which takes a list. Any other value gives the empty JsArray, as natively.
     */
    public static Object toArray(Object list) {
        if (list == Empty.INSTANCE || list instanceof Cons) {
            return list;
        }
        return JsArray.empty();
    }

    // --- map2 .. map5 (ListExports.cpp:639-682; kernelListMapN): stop at the shortest list -----------

    private static Object mapN(Object f, Object[] lists) {
        final int k = lists.length;
        Object[] cur = lists.clone();
        java.util.ArrayList<Object> out = new java.util.ArrayList<>();
        while (true) {
            Object[] args = new Object[k];
            for (int j = 0; j < k; j++) {
                if (!(cur[j] instanceof Cons c)) {
                    return fromObjects(out.toArray(), out.size(), Empty.INSTANCE);
                }
                args[j] = c.head();
                cur[j] = c.tail();
            }
            out.add(Closure.apply(f, args));
        }
    }

    /** {@code Elm_Kernel_List_map2}. */
    public static Object map2(Object f, Object xs, Object ys) {
        return mapN(f, new Object[] {xs, ys});
    }

    /** {@code Elm_Kernel_List_map2_Int}: as {@link #map2} (results are boxed on the JVM). */
    public static Object map2_Int(Object f, Object xs, Object ys) {
        return map2(f, xs, ys);
    }

    /** {@code Elm_Kernel_List_map2_Float}. */
    public static Object map2_Float(Object f, Object xs, Object ys) {
        return map2(f, xs, ys);
    }

    /** {@code Elm_Kernel_List_map2_Char}. */
    public static Object map2_Char(Object f, Object xs, Object ys) {
        return map2(f, xs, ys);
    }

    /** {@code Elm_Kernel_List_map3}. */
    public static Object map3(Object f, Object xs, Object ys, Object zs) {
        return mapN(f, new Object[] {xs, ys, zs});
    }

    /** {@code Elm_Kernel_List_map3_Int}. */
    public static Object map3_Int(Object f, Object xs, Object ys, Object zs) {
        return map3(f, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map3_Float}. */
    public static Object map3_Float(Object f, Object xs, Object ys, Object zs) {
        return map3(f, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map3_Char}. */
    public static Object map3_Char(Object f, Object xs, Object ys, Object zs) {
        return map3(f, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map4}. */
    public static Object map4(Object f, Object ws, Object xs, Object ys, Object zs) {
        return mapN(f, new Object[] {ws, xs, ys, zs});
    }

    /** {@code Elm_Kernel_List_map4_Int}. */
    public static Object map4_Int(Object f, Object ws, Object xs, Object ys, Object zs) {
        return map4(f, ws, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map4_Float}. */
    public static Object map4_Float(Object f, Object ws, Object xs, Object ys, Object zs) {
        return map4(f, ws, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map4_Char}. */
    public static Object map4_Char(Object f, Object ws, Object xs, Object ys, Object zs) {
        return map4(f, ws, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map5}. */
    public static Object map5(Object f, Object vs, Object ws, Object xs, Object ys, Object zs) {
        return mapN(f, new Object[] {vs, ws, xs, ys, zs});
    }

    /** {@code Elm_Kernel_List_map5_Int}. */
    public static Object map5_Int(Object f, Object vs, Object ws, Object xs, Object ys, Object zs) {
        return map5(f, vs, ws, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map5_Float}. */
    public static Object map5_Float(Object f, Object vs, Object ws, Object xs, Object ys, Object zs) {
        return map5(f, vs, ws, xs, ys, zs);
    }

    /** {@code Elm_Kernel_List_map5_Char}. */
    public static Object map5_Char(Object f, Object vs, Object ws, Object xs, Object ys, Object zs) {
        return map5(f, vs, ws, xs, ys, zs);
    }

    // --- Shunts (ListExports.cpp:694-718, ListOps) ------------------------------------------------------

    /** {@code Elm_Kernel_List_reverse}. */
    public static Object reverse(Object list) {
        Object r = Empty.INSTANCE;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            r = c.withTail(r);
        }
        return r;
    }

    /**
     * {@code Elm_Kernel_List_append}: {@code a ++ b}, sharing {@code b}; {@code b} itself when
     * {@code a} is {@code []}, {@code a} itself when {@code b} is {@code []} ({@code ListOps::append}).
     */
    public static Object append(Object a, Object b) {
        return Rt.listAppend(a, b);
    }

    /** {@code Elm_Kernel_List_concat}: the elements of every list in {@code lists}, in order, as one new list. */
    public static Object concat(Object lists) {
        java.util.ArrayList<Object> out = new java.util.ArrayList<>();
        for (Object p = lists; p instanceof Cons c; p = c.tail()) {
            for (Object q = c.head(); q instanceof Cons d; q = d.tail()) {
                out.add(d.head());
            }
        }
        return fromObjects(out.toArray(), out.size(), Empty.INSTANCE);
    }

    /** {@code Elm_Kernel_List_take}: a new list of the first {@code n} elements; {@code []} when {@code n <= 0}. */
    public static Object take(long n, Object list) {
        if (n <= 0) {
            return Empty.INSTANCE;
        }
        java.util.ArrayList<Object> out = new java.util.ArrayList<>();
        long k = 0;
        for (Object p = list; k < n && p instanceof Cons c; p = c.tail(), k++) {
            out.add(c.head());
        }
        return fromObjects(out.toArray(), out.size(), Empty.INSTANCE);
    }

    /** {@code Elm_Kernel_List_drop}: the shared suffix after {@code n} elements; {@code list} itself when {@code n <= 0}. */
    public static Object drop(long n, Object list) {
        Object p = list;
        for (long k = 0; k < n; k++) {
            if (!(p instanceof Cons c)) {
                return Empty.INSTANCE;
            }
            p = c.tail();
        }
        return p instanceof Cons ? p : Empty.INSTANCE;
    }

    // --- Sorting (ListExports.cpp:720-900): stable, over indices ----------------------------------------

    /** A strict "less than" on indices. */
    @FunctionalInterface
    interface IndexLess {
        boolean less(int i, int j);
    }

    /**
     * Sorts {@code 0 .. n-1} stably by {@code less}: a bottom-up merge sort that takes from the right run
     * only when its head is strictly less than the left run's, so equal elements keep their order.
     * Unlike {@code java.util} sorts it never checks the comparator's consistency, so an inconsistent
     * Elm comparator gives some permutation rather than an exception (R3 §9). Not the same sequence of
     * comparisons as libstdc++'s {@code std::stable_sort}, which matters only to a comparator with
     * effects or an inconsistent one.
     */
    static int[] stableSortIndices(int n, IndexLess less) {
        int[] a = new int[n];
        for (int i = 0; i < n; i++) {
            a[i] = i;
        }
        int[] b = new int[n];
        for (int width = 1; width < n; width *= 2) {
            for (int lo = 0; lo < n; lo += 2 * width) {
                int mid = Math.min(lo + width, n);
                int hi = Math.min(lo + 2 * width, n);
                int i = lo;
                int j = mid;
                int k = lo;
                while (i < mid && j < hi) {
                    if (less.less(a[j], a[i])) {
                        b[k++] = a[j++];
                    } else {
                        b[k++] = a[i++];
                    }
                }
                while (i < mid) {
                    b[k++] = a[i++];
                }
                while (j < hi) {
                    b[k++] = a[j++];
                }
            }
            int[] t = a;
            a = b;
            b = t;
        }
        return a;
    }

    private static Object fromPermutation(int[] perm, Object[] elems) {
        Object l = Empty.INSTANCE;
        for (int i = perm.length - 1; i >= 0; i--) {
            l = Shapes.cons(elems[perm[i]], l);
        }
        return l;
    }

    /**
     * {@code Elm_Kernel_List_sortBy}: the key of every element first, in list order (one call each),
     * then a stable sort of the elements by {@code Utils.compare} on their keys.
     */
    public static Object sortBy(Object f, Object list) {
        Object[] elems = toObjects(list);
        if (elems.length == 0) {
            return Empty.INSTANCE;
        }
        Object[] keys = new Object[elems.length];
        for (int i = 0; i < elems.length; i++) {
            keys[i] = Closure.apply1(f, elems[i]);
        }
        int[] perm = stableSortIndices(elems.length, (i, j) -> Rt.cmp3(keys[i], keys[j]) < 0);
        return fromPermutation(perm, elems);
    }

    /**
     * {@code Elm_Kernel_List_sortWith}: a stable sort in which {@code a} goes before {@code b} exactly
     * when {@code f a b} is {@code LT}.
     */
    public static Object sortWith(Object f, Object list) {
        Object[] elems = toObjects(list);
        if (elems.length == 0) {
            return Empty.INSTANCE;
        }
        int[] perm = stableSortIndices(elems.length,
                (i, j) -> Rt.getTag(Closure.apply2(f, elems[i], elems[j])) == 0);
        return fromPermutation(perm, elems);
    }
}
