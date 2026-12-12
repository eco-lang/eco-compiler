package eco.kernel.elm;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/core {@code JsArray} kernel ({@code Elm_Kernel_JsArray_*}, sub-plan 06), a port of
 * elm-kernel-cpp/src/core/JsArrayExports.cpp and JsArray.cpp.
 *
 * <p>Representation: a JsArray is a plain {@code Object[]} (the runtime's printer and equality assume
 * it), elements boxed (D4). The empty JsArray is a zero-length {@code Object[]}, never
 * {@link Empty#INSTANCE}. An array is immutable once published, so every "mutating" kernel copies,
 * as natively every operation returns a fresh array.
 *
 * <p>Natively the {@code _Int}, {@code _Float} and {@code _Char} element variants choose the slot kind
 * elements are stored in; on the JVM every element is boxed, so each is its root form. The leading
 * {@code _Int} of {@code initialize_Int}, {@code unsafeGet_Int} and the like says the Int parameters
 * arrive raw ({@code long}); the unsuffixed roots take them boxed, as natively.
 *
 * <p>Higher-order kernels call Elm only through {@link Closure#apply}, in index order (last to first
 * for {@code foldr}), once per element.
 */
public final class JsArray {
    private JsArray() {}

    private static final Object[] EMPTY = new Object[0];

    private static Object[] arr(Object a) {
        return (Object[]) a;
    }

    private static long unboxIndex(Object v) {
        return ((Long) v).longValue();
    }

    // --- Construction ------------------------------------------------------------------------------

    /** {@code Elm_Kernel_JsArray_empty}: the (shared, immutable) zero-length array. */
    public static Object empty() {
        return EMPTY;
    }

    /** {@code Elm_Kernel_JsArray_singleton}. */
    public static Object singleton(Object value) {
        return new Object[] {value};
    }

    /** {@code Elm_Kernel_JsArray_singleton_Int}. */
    public static Object singleton_Int(long value) {
        return new Object[] {Long.valueOf(value)};
    }

    /** {@code Elm_Kernel_JsArray_singleton_Float}. */
    public static Object singleton_Float(double value) {
        return new Object[] {Double.valueOf(value)};
    }

    /** {@code Elm_Kernel_JsArray_singleton_Char}. */
    public static Object singleton_Char(int value) {
        return new Object[] {ElmChar.of(value)};
    }

    /** {@code Elm_Kernel_JsArray_length}. */
    public static long length(Object array) {
        return arr(array).length;
    }

    // --- initialize (JsArrayExports.cpp:248-283): [f offset .. f (offset + size - 1)] ------------------

    private static Object initializeImpl(long size, long offset, Object f) {
        if (size <= 0) {
            return EMPTY;
        }
        Object[] out = new Object[Math.toIntExact(size)];
        for (int i = 0; i < out.length; i++) {
            out[i] = Closure.apply1(f, Long.valueOf(offset + i));
        }
        return out;
    }

    /** {@code Elm_Kernel_JsArray_initialize}: size and offset boxed. */
    public static Object initialize(Object size, Object offset, Object f) {
        return initializeImpl(unboxIndex(size), unboxIndex(offset), f);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int}. */
    public static Object initialize_Int(long size, long offset, Object f) {
        return initializeImpl(size, offset, f);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Int}. */
    public static Object initialize_Int_Int(long size, long offset, Object f) {
        return initializeImpl(size, offset, f);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Float}. */
    public static Object initialize_Int_Float(long size, long offset, Object f) {
        return initializeImpl(size, offset, f);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Char}. */
    public static Object initialize_Int_Char(long size, long offset, Object f) {
        return initializeImpl(size, offset, f);
    }

    // --- initializeFromList (JsArray.cpp:6-65): (array of up to max heads, rest of the list) -----------

    private static Object initializeFromListImpl(long max, Object list) {
        java.util.ArrayList<Object> out = new java.util.ArrayList<>();
        Object p = list;
        while (out.size() < max && p instanceof Cons c) {
            out.add(c.head());
            p = c.tail();
        }
        Object rest = p instanceof Cons ? p : Empty.INSTANCE;
        return Shapes.tuple2(out.isEmpty() ? EMPTY : out.toArray(), rest);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList}: max boxed; returns a Tuple2 {@code (array, rest)}. */
    public static Object initializeFromList(Object max, Object list) {
        return initializeFromListImpl(unboxIndex(max), list);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int}. */
    public static Object initializeFromList_Int(long max, Object list) {
        return initializeFromListImpl(max, list);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Int}. */
    public static Object initializeFromList_Int_Int(long max, Object list) {
        return initializeFromListImpl(max, list);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Float}. */
    public static Object initializeFromList_Int_Float(long max, Object list) {
        return initializeFromListImpl(max, list);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Char}. */
    public static Object initializeFromList_Int_Char(long max, Object list) {
        return initializeFromListImpl(max, list);
    }

    // --- Element access ------------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_JsArray_unsafeGet_Int}: element {@code index}. Natively an index outside the
     * array is an assertion failure (no result); here it throws {@code ArrayIndexOutOfBoundsException}
     * (the whole 64-bit index is checked, as natively).
     */
    public static Object unsafeGet_Int(long index, Object array) {
        Object[] a = arr(array);
        if (index < 0 || index >= a.length) {
            throw new ArrayIndexOutOfBoundsException("JsArray.unsafeGet: index " + index + " of length " + a.length);
        }
        return a[(int) index];
    }

    /** {@code Elm_Kernel_JsArray_unsafeGet}: index boxed. */
    public static Object unsafeGet(Object index, Object array) {
        return unsafeGet_Int(unboxIndex(index), array);
    }

    /**
     * A copy of {@code array} with element {@code index} set to {@code value}; an index outside the
     * array gives an unchanged copy (JsArrayExports.cpp:487-512).
     */
    private static Object setImpl(long index, Object value, Object array) {
        Object[] a = arr(array).clone();
        if (index >= 0 && index < a.length) {
            a[(int) index] = value;
        }
        return a.length == 0 ? EMPTY : a;
    }

    /**
     * {@code Elm_Kernel_JsArray_unsafeSet}: the compiler declares it {@code (i64, !eco.value, !eco.value)}
     * (census/G1-kernels.tsv), so the index arrives raw (KERN_006).
     */
    public static Object unsafeSet(long index, Object value, Object array) {
        return setImpl(index, value, array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Int}: the value is a raw Int. */
    public static Object unsafeSet_Int(long index, long value, Object array) {
        return setImpl(index, Long.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Float}. */
    public static Object unsafeSet_Float(long index, double value, Object array) {
        return setImpl(index, Double.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Char}. */
    public static Object unsafeSet_Char(long index, int value, Object array) {
        return setImpl(index, ElmChar.of(value), array);
    }

    /** {@code Elm_Kernel_JsArray_push}: a copy with {@code value} appended. */
    public static Object push(Object value, Object array) {
        Object[] a = arr(array);
        Object[] out = java.util.Arrays.copyOf(a, a.length + 1);
        out[a.length] = value;
        return out;
    }

    /** {@code Elm_Kernel_JsArray_push_Int}. */
    public static Object push_Int(long value, Object array) {
        return push(Long.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_push_Float}. */
    public static Object push_Float(double value, Object array) {
        return push(Double.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_push_Char}. */
    public static Object push_Char(int value, Object array) {
        return push(ElmChar.of(value), array);
    }

    // --- Folds (JsArrayExports.cpp:671-785): f element accumulator ----------------------------------

    /** {@code Elm_Kernel_JsArray_foldl}: first to last; an empty array gives {@code acc} itself. */
    public static Object foldl(Object f, Object acc, Object array) {
        Object[] a = arr(array);
        Object r = acc;
        for (int i = 0; i < a.length; i++) {
            r = Closure.apply2(f, a[i], r);
        }
        return r;
    }

    /** {@code Elm_Kernel_JsArray_foldr}: last to first. */
    public static Object foldr(Object f, Object acc, Object array) {
        Object[] a = arr(array);
        Object r = acc;
        for (int i = a.length - 1; i >= 0; i--) {
            r = Closure.apply2(f, a[i], r);
        }
        return r;
    }

    // --- map / indexedMap (JsArrayExports.cpp:285-349) --------------------------------------------------

    /** {@code Elm_Kernel_JsArray_map}. */
    public static Object map(Object f, Object array) {
        Object[] a = arr(array);
        if (a.length == 0) {
            return EMPTY;
        }
        Object[] out = new Object[a.length];
        for (int i = 0; i < a.length; i++) {
            out[i] = Closure.apply1(f, a[i]);
        }
        return out;
    }

    /** {@code Elm_Kernel_JsArray_map_Int}. */
    public static Object map_Int(Object f, Object array) {
        return map(f, array);
    }

    /** {@code Elm_Kernel_JsArray_map_Float}. */
    public static Object map_Float(Object f, Object array) {
        return map(f, array);
    }

    /** {@code Elm_Kernel_JsArray_map_Char}. */
    public static Object map_Char(Object f, Object array) {
        return map(f, array);
    }

    private static Object indexedMapImpl(Object f, long offset, Object array) {
        Object[] a = arr(array);
        if (a.length == 0) {
            return EMPTY;
        }
        Object[] out = new Object[a.length];
        for (int i = 0; i < a.length; i++) {
            out[i] = Closure.apply2(f, Long.valueOf(offset + i), a[i]);
        }
        return out;
    }

    /** {@code Elm_Kernel_JsArray_indexedMap}: {@code f (offset + i) x}; offset boxed. */
    public static Object indexedMap(Object f, Object offset, Object array) {
        return indexedMapImpl(f, unboxIndex(offset), array);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int}. */
    public static Object indexedMap_Int(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Int}. */
    public static Object indexedMap_Int_Int(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Float}. */
    public static Object indexedMap_Int_Float(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Char}. */
    public static Object indexedMap_Int_Char(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array);
    }

    // --- slice / appendN ----------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_JsArray_slice_Int}: JavaScript {@code Array.slice}: a negative bound counts from
     * the end, bounds are clamped, and {@code start > end} gives an empty array (JsArrayExports.cpp:540).
     */
    public static Object slice_Int(long start, long end, Object array) {
        Object[] a = arr(array);
        long len = a.length;
        long s = start;
        long e = end;
        if (s < 0) {
            s += len;
        }
        if (e < 0) {
            e += len;
        }
        if (s < 0) {
            s = 0;
        }
        if (e > len) {
            e = len;
        }
        if (s > e) {
            s = e;
        }
        if (s == e) {
            return EMPTY;
        }
        return java.util.Arrays.copyOfRange(a, (int) s, (int) e);
    }

    /** {@code Elm_Kernel_JsArray_slice}: bounds boxed. */
    public static Object slice(Object start, Object end, Object array) {
        return slice_Int(unboxIndex(start), unboxIndex(end), array);
    }

    /**
     * {@code Elm_Kernel_JsArray_appendN_Int}: {@code dest} followed by the first {@code n - length dest}
     * elements of {@code source} (none when {@code dest} already has {@code n}). As natively, {@code n}
     * is read as an unsigned 32-bit count (JsArrayExports.cpp:1108).
     */
    public static Object appendN_Int(long n, Object dest, Object source) {
        Object[] d = arr(dest);
        Object[] s = arr(source);
        long cap = n & 0xFFFFFFFFL;
        long available = d.length < cap ? cap - d.length : 0;
        int toCopy = (int) Math.min(available, s.length);
        if (d.length + toCopy == 0) {
            return EMPTY;
        }
        Object[] out = java.util.Arrays.copyOf(d, d.length + toCopy);
        System.arraycopy(s, 0, out, d.length, toCopy);
        return out;
    }

    /** {@code Elm_Kernel_JsArray_appendN}: {@code n} boxed. */
    public static Object appendN(Object n, Object dest, Object source) {
        return appendN_Int(unboxIndex(n), dest, source);
    }

    // --- eco extras (JsArrayExports.cpp:1020-1053), not referenced by elm/core ----------------------

    /**
     * {@code Elm_Kernel_JsArray_unsafeInsert}: a copy with {@code value} inserted so it is element
     * {@code index}; an index below 0 inserts at the front, one beyond the length at the end.
     */
    public static Object unsafeInsert(long index, Object value, Object array) {
        Object[] a = arr(array);
        int at = index < 0 ? 0 : (int) Math.min(index, a.length);
        Object[] out = new Object[a.length + 1];
        System.arraycopy(a, 0, out, 0, at);
        out[at] = value;
        System.arraycopy(a, at, out, at + 1, a.length - at);
        return out;
    }

    /** {@code Elm_Kernel_JsArray_removeIndex}: a copy without element {@code index}; outside the array, an unchanged copy. */
    public static Object removeIndex(long index, Object array) {
        Object[] a = arr(array);
        if (index < 0 || index >= a.length) {
            return a.length == 0 ? EMPTY : a.clone();
        }
        if (a.length == 1) {
            return EMPTY;
        }
        Object[] out = new Object[a.length - 1];
        System.arraycopy(a, 0, out, 0, (int) index);
        System.arraycopy(a, (int) index + 1, out, (int) index, a.length - (int) index - 1);
        return out;
    }
}
