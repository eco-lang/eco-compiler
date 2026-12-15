package eco.kernel.elm;

import eco.runtime.ChunkBuilder;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.ListChunk;
import eco.runtime.Shapes;

/**
 * The elm/core {@code JsArray} kernel ({@code Elm_Kernel_JsArray_*}), a port of
 * elm-kernel-cpp/src/core/JsArrayExports.cpp and JsArray.cpp on typed storage (phase 4 G10,
 * design_docs/jvm-backend/values-and-shapes.md §7).
 *
 * <p>Representation ({@link JsArrays}): an Int array is a {@code long[]}, a Float array a {@code double[]},
 * a Char array an {@code int[]} of code points, every other array an {@code Object[]}; the kind is
 * canonical (HEAP_046), and every operation that yields no element returns the shared empty array
 * ({@link JsArrays#empty}, a zero-length {@code Object[]}, never {@link Empty#INSTANCE}). An array is
 * immutable once published, so every "mutating" kernel copies, as natively every operation returns a
 * fresh array.
 *
 * <p>How each operation knows the kind (as natively): an element variant ({@code singleton/push/unsafeSet
 * _Int/_Float/_Char}; the element suffix of {@code map_X}, {@code initialize_Int_X},
 * {@code indexedMap_Int_X}, {@code initializeFromList_Int_X}) stores in that kind; an unsuffixed form
 * takes it from the value it stores (a Long is an Int, F7: JsArrayExports.cpp:468-472, :1019), or for a
 * built array from the first element ({@link JsArrays.Builder}); an operation on existing arrays
 * ({@code slice}, {@code appendN}, {@code unsafeInsert}, {@code removeIndex}) keeps its input's class,
 * {@code appendN} the class of the operand that has elements (:610-625). The leading {@code _Int} of
 * {@code initialize_Int}, {@code unsafeGet_Int}, {@code slice_Int} and the like says the Int parameters
 * arrive raw ({@code long}); the unsuffixed roots take them boxed, as natively.
 *
 * <p>Higher-order kernels call Elm through the closure's typed entries (closures-and-calls.md §5, phase 4 G8): an
 * index raw ({@code long}), an element in its array's kind, a result in the kind the variant stores
 * ({@code call_J_J} for {@code initialize_Int_Int}, {@code call_JD_O} for {@code indexedMap} over a
 * {@code double[]}, ...), in index order (last to first for {@code foldr}), once per element. The folds
 * take the accumulator's kind from the accumulator (a boxed Int is folded raw) and have kernel twins
 * with a raw accumulator ({@code foldl$OJO_J}, ...; design_docs/jvm-backend/closures-and-calls.md §14).
 */
public final class JsArray {
    private JsArray() {}

    private static long unboxIndex(Object v) {
        return ((Long) v).longValue();
    }

    // --- Construction ------------------------------------------------------------------------------

    /** {@code Elm_Kernel_JsArray_empty}: the (shared, immutable) zero-length array. */
    public static Object empty() {
        return JsArrays.empty();
    }

    /** {@code Elm_Kernel_JsArray_singleton}: in the value's kind (a Long gives a {@code long[]}). */
    public static Object singleton(Object value) {
        return switch (value) {
            case Long l -> new long[] {l.longValue()};
            case Double d -> new double[] {d.doubleValue()};
            case ElmChar c -> new int[] {c.code};
            default -> JsArrays.checked(new Object[] {value});
        };
    }

    /** {@code Elm_Kernel_JsArray_singleton_Int}. */
    public static Object singleton_Int(long value) {
        return new long[] {value};
    }

    /** {@code Elm_Kernel_JsArray_singleton_Float}. */
    public static Object singleton_Float(double value) {
        return new double[] {value};
    }

    /** {@code Elm_Kernel_JsArray_singleton_Char}. */
    public static Object singleton_Char(int value) {
        return new int[] {value};
    }

    /** {@code Elm_Kernel_JsArray_length}. */
    public static long length(Object array) {
        return JsArrays.length(array);
    }

    // --- initialize (JsArrayExports.cpp:248-283): [f offset .. f (offset + size - 1)] ------------------

    /**
     * The loop of the initialize forms: {@code wantedKind} is the element suffix's kind, or -1 for the
     * closure results' own kind (the callback's {@code resultKind}, else the first result binds it). The index goes to the callback raw, through
     * the typed entry whose result is the element kind ({@code call_J_J}, {@code call_J_D},
     * {@code call_J_C}; {@code call_J_O} when the kind is boxed or unknown).
     */
    private static Object initializeImpl(long size, long offset, Object f, int wantedKind) {
        if (size <= 0) {
            return JsArrays.empty();
        }
        int n = Math.toIntExact(size);
        Closure c = (Closure) f;
        if (wantedKind < 0 && c.arity == 1 && c.resultKind != Shapes.KIND_BOXED) {
            // The callback's own result kind (Closure.resultKind) binds the element kind: no first boxed call.
            wantedKind = c.resultKind;
        }
        JsArrays.Builder out = new JsArrays.Builder(n, wantedKind);
        for (int i = 0; i < n; i++) {
            long index = offset + i;
            switch (wantedKind) {
                case Shapes.KIND_INT -> out.addLong(c.call_J_J(index));
                case Shapes.KIND_FLOAT -> out.addDouble(c.call_J_D(index));
                case Shapes.KIND_CHAR -> out.addChar(c.call_J_C(index));
                default -> out.add(c.call_J_O(index));
            }
        }
        return out.build();
    }

    /** {@code Elm_Kernel_JsArray_initialize}: size and offset boxed. */
    public static Object initialize(Object size, Object offset, Object f) {
        return initializeImpl(unboxIndex(size), unboxIndex(offset), f, -1);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int}. */
    public static Object initialize_Int(long size, long offset, Object f) {
        return initializeImpl(size, offset, f, -1);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Int}: a {@code long[]}. */
    public static Object initialize_Int_Int(long size, long offset, Object f) {
        return initializeImpl(size, offset, f, Shapes.KIND_INT);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Float}: a {@code double[]}. */
    public static Object initialize_Int_Float(long size, long offset, Object f) {
        return initializeImpl(size, offset, f, Shapes.KIND_FLOAT);
    }

    /** {@code Elm_Kernel_JsArray_initialize_Int_Char}: an {@code int[]}. */
    public static Object initialize_Int_Char(long size, long offset, Object f) {
        return initializeImpl(size, offset, f, Shapes.KIND_CHAR);
    }

    // --- initializeFromList (JsArray.cpp:6-65): (array of up to max heads, rest of the list) -----------

    /**
     * Each head is copied in the cell's own kind (a {@code ConsJ} head as a raw Int, no box); the array's
     * kind is {@code wantedKind}, or the first head's (-1), as natively.
     */
    private static Object initializeFromListImpl(long max, Object list, int wantedKind) {
        JsArrays.Builder out = new JsArrays.Builder((int) Math.max(0, Math.min(max, 32)), wantedKind);
        Object p = list;
        while (out.size() < max && p instanceof Cons c) {
            ListChunk ch = c.chunk();
            if (ch != null) {
                p = fromRun(out, max, ch);
                continue;
            }
            switch (c.headKind()) {
                case Shapes.KIND_INT -> out.addLong(c.headLong());
                case Shapes.KIND_FLOAT -> out.addDouble(c.headDouble());
                case Shapes.KIND_CHAR -> out.addChar(c.headChar());
                default -> out.add(c.head());
            }
            p = c.tail();
        }
        Object rest = p instanceof Cons ? p : Empty.INSTANCE;
        return Shapes.tuple2(out.build(), rest);
    }

    /**
     * {@link #initializeFromListImpl}'s arm for a chunk run (JVM phase 6 K7): the run's elements, read by
     * index (no view per element), up to {@code max} in all; returns the list after the elements taken
     * (one view, or cells when short, when {@code max} ends inside the run: {@link ChunkBuilder#suffix}).
     */
    private static Object fromRun(JsArrays.Builder out, long max, ListChunk ch) {
        int r = ch.run();
        int m = (int) Math.min(r, max - out.size());
        int kind = ch.headKind();
        for (int k = 0; k < m; k++) {
            switch (kind) {
                case Shapes.KIND_INT -> out.addLong(ch.longAt(k));
                case Shapes.KIND_FLOAT -> out.addDouble(ch.doubleAt(k));
                case Shapes.KIND_CHAR -> out.addChar(ch.charAt(k));
                default -> out.add(ch.headAt(k));
            }
        }
        return m < r ? ChunkBuilder.suffix(ch, m) : ch.next();
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList}: max boxed; returns a Tuple2 {@code (array, rest)}. */
    public static Object initializeFromList(Object max, Object list) {
        return initializeFromListImpl(unboxIndex(max), list, -1);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int}. */
    public static Object initializeFromList_Int(long max, Object list) {
        return initializeFromListImpl(max, list, -1);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Int}. */
    public static Object initializeFromList_Int_Int(long max, Object list) {
        return initializeFromListImpl(max, list, Shapes.KIND_INT);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Float}. */
    public static Object initializeFromList_Int_Float(long max, Object list) {
        return initializeFromListImpl(max, list, Shapes.KIND_FLOAT);
    }

    /** {@code Elm_Kernel_JsArray_initializeFromList_Int_Char}. */
    public static Object initializeFromList_Int_Char(long max, Object list) {
        return initializeFromListImpl(max, list, Shapes.KIND_CHAR);
    }

    // --- Element access ------------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_JsArray_unsafeGet_Int}: element {@code index}, boxed by the declared
     * {@code Object} result (an Int, Float or Char element is boxed here: cause K2, removed by the typed
     * readers {@link JsArrays#getLong}/{@code getDouble}/{@code getChar}, sub-plan 07). Natively an
     * index outside the array is an assertion failure (no result); here it throws
     * {@code ArrayIndexOutOfBoundsException} (the whole 64-bit index is checked, as natively). Its twins
     * {@code unsafeGet_Int$JO_J/_D/_C} read raw (closures-and-calls.md §14).
     */
    public static Object unsafeGet_Int(long index, Object array) {
        return JsArrays.boxedAt(array, index);
    }

    /** Twin of {@link #unsafeGet_Int} with an Int result (closures-and-calls.md §14): the element of a {@code long[]}, raw. */
    public static long unsafeGet_Int$JO_J(long index, Object array) {
        return JsArrays.getLong(array, index);
    }

    /** Twin of {@link #unsafeGet_Int} with a Float result: the element of a {@code double[]}, raw. */
    public static double unsafeGet_Int$JO_D(long index, Object array) {
        return JsArrays.getDouble(array, index);
    }

    /** Twin of {@link #unsafeGet_Int} with a Char result: the code point of an {@code int[]} element. */
    public static int unsafeGet_Int$JO_C(long index, Object array) {
        return JsArrays.getChar(array, index);
    }

    /** {@code Elm_Kernel_JsArray_unsafeGet}: index boxed. */
    public static Object unsafeGet(Object index, Object array) {
        return unsafeGet_Int(unboxIndex(index), array);
    }

    /** A copy of the array {@code a}, of its class and length; the shared empty array for none. */
    private static Object copy(Object a) {
        return switch (a) {
            case long[] x -> x.length == 0 ? JsArrays.empty() : x.clone();
            case double[] x -> x.length == 0 ? JsArrays.empty() : x.clone();
            case int[] x -> x.length == 0 ? JsArrays.empty() : x.clone();
            case Object[] x -> x.length == 0 ? JsArrays.empty() : x.clone();
            default -> throw new IllegalArgumentException("not a JsArray");
        };
    }

    /**
     * A copy of {@code array} with element {@code index} set to the boxed {@code value}, stored in the
     * array's kind; an index outside the array gives an unchanged copy (JsArrayExports.cpp:487-512). A
     * value of another kind than a non-empty array's (ill-typed) gives a boxed copy.
     */
    private static Object setImpl(long index, Object value, Object array) {
        int len = JsArrays.length(array);
        if (index < 0 || index >= len) {
            return copy(array);
        }
        if (!JsArrays.fits(array, value)) {
            Object[] boxed = JsArrays.toBoxedArray(array).clone();
            boxed[(int) index] = value;
            return JsArrays.checked(boxed);
        }
        Object out = copy(array);
        JsArrays.store(out, (int) index, value);
        return JsArrays.checked(out);
    }

    /**
     * {@code Elm_Kernel_JsArray_unsafeSet}: the compiler declares it {@code (i64, !eco.value, !eco.value)}
     * (census/G1-kernels.tsv), so the index arrives raw (KERN_006); the value goes in the array's kind.
     */
    public static Object unsafeSet(long index, Object value, Object array) {
        return setImpl(index, value, array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Int}: the value is a raw Int, stored raw. */
    public static Object unsafeSet_Int(long index, long value, Object array) {
        if (array instanceof long[] a) {
            long[] out = a.clone();
            if (index >= 0 && index < out.length) {
                out[(int) index] = value;
            }
            return out;
        }
        return setImpl(index, Long.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Float}. */
    public static Object unsafeSet_Float(long index, double value, Object array) {
        if (array instanceof double[] a) {
            double[] out = a.clone();
            if (index >= 0 && index < out.length) {
                out[(int) index] = value;
            }
            return out;
        }
        return setImpl(index, Double.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_unsafeSet_Char}. */
    public static Object unsafeSet_Char(long index, int value, Object array) {
        if (array instanceof int[] a) {
            int[] out = a.clone();
            if (index >= 0 && index < out.length) {
                out[(int) index] = value;
            }
            return out;
        }
        return setImpl(index, ElmChar.of(value), array);
    }

    /**
     * {@code Elm_Kernel_JsArray_push}: a copy with {@code value} appended, in the array's kind; the empty
     * array takes the value's kind (JsArrayExports.cpp:126-150, {@code arrayPushConverted}).
     */
    public static Object push(Object value, Object array) {
        int len = JsArrays.length(array);
        if (len == 0) {
            return singleton(value);
        }
        if (!JsArrays.fits(array, value)) {
            Object[] boxed = java.util.Arrays.copyOf(JsArrays.toBoxedArray(array), len + 1);
            boxed[len] = value;
            return JsArrays.checked(boxed);
        }
        Object out = JsArrays.newLike(array, len + 1);
        System.arraycopy(array, 0, out, 0, len);
        JsArrays.store(out, len, value);
        return JsArrays.checked(out);
    }

    /** {@code Elm_Kernel_JsArray_push_Int}: the value raw, onto a {@code long[]} (or the empty array). */
    public static Object push_Int(long value, Object array) {
        if (array instanceof long[] a) {
            long[] out = java.util.Arrays.copyOf(a, a.length + 1);
            out[a.length] = value;
            return out;
        }
        if (JsArrays.length(array) == 0) {
            return new long[] {value};
        }
        return push(Long.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_push_Float}. */
    public static Object push_Float(double value, Object array) {
        if (array instanceof double[] a) {
            double[] out = java.util.Arrays.copyOf(a, a.length + 1);
            out[a.length] = value;
            return out;
        }
        if (JsArrays.length(array) == 0) {
            return new double[] {value};
        }
        return push(Double.valueOf(value), array);
    }

    /** {@code Elm_Kernel_JsArray_push_Char}. */
    public static Object push_Char(int value, Object array) {
        if (array instanceof int[] a) {
            int[] out = java.util.Arrays.copyOf(a, a.length + 1);
            out[a.length] = value;
            return out;
        }
        if (JsArrays.length(array) == 0) {
            return new int[] {value};
        }
        return push(ElmChar.of(value), array);
    }

    // --- Folds (JsArrayExports.cpp:671-785): f element accumulator ----------------------------------

    /**
     * {@code Elm_Kernel_JsArray_foldl}: first to last; an empty array gives {@code acc} itself. The
     * accumulator's kind is the callback's result kind ({@code b} in {@code a -> b -> b}; a Long is only
     * ever an Int, D4), so a boxed Int, Float or Char accumulator is folded raw through the twin of its
     * kind (closures-and-calls.md §14) and boxed once at the end; the element goes to the callback in the array's
     * kind (typed entry {@code call_<element><acc>_<acc>}).
     */
    public static Object foldl(Object f, Object acc, Object array) {
        if (JsArrays.length(array) == 0) { // a non-array throws here
            return acc;
        }
        return switch (acc) {
            case Long l -> Long.valueOf(foldl$OJO_J(f, l.longValue(), array));
            case Double d -> Double.valueOf(foldl$ODO_D(f, d.doubleValue(), array));
            case ElmChar ch -> ElmChar.of(foldl$OCO_C(f, ch.code, array));
            default -> foldO(f, acc, array, false);
        };
    }

    /** {@code Elm_Kernel_JsArray_foldr}: last to first; accumulator kinds as {@link #foldl}. */
    public static Object foldr(Object f, Object acc, Object array) {
        if (JsArrays.length(array) == 0) {
            return acc;
        }
        return switch (acc) {
            case Long l -> Long.valueOf(foldr$OJO_J(f, l.longValue(), array));
            case Double d -> Double.valueOf(foldr$ODO_D(f, d.doubleValue(), array));
            case ElmChar ch -> ElmChar.of(foldr$OCO_C(f, ch.code, array));
            default -> foldO(f, acc, array, true);
        };
    }

    /** The fold with a boxed accumulator: {@code call_JO_O}, {@code call_DO_O}, {@code call_CO_O}, {@code call2}. */
    private static Object foldO(Object f, Object acc, Object array, boolean right) {
        Closure c = (Closure) f;
        Object r = acc;
        switch (array) {
            case long[] a -> {
                for (int k = 0; k < a.length; k++) {
                    r = c.call_JO_O(a[right ? a.length - 1 - k : k], r);
                }
            }
            case double[] a -> {
                for (int k = 0; k < a.length; k++) {
                    r = c.call_DO_O(a[right ? a.length - 1 - k : k], r);
                }
            }
            case int[] a -> {
                for (int k = 0; k < a.length; k++) {
                    r = c.call_CO_O(a[right ? a.length - 1 - k : k], r);
                }
            }
            case Object[] a -> {
                for (int k = 0; k < a.length; k++) {
                    r = c.call2(a[right ? a.length - 1 - k : k], r);
                }
            }
            default -> throw notArray(right);
        }
        return r;
    }

    private static IllegalArgumentException notArray(boolean right) {
        return new IllegalArgumentException("JsArray." + (right ? "foldr" : "foldl") + ": not a JsArray");
    }

    /** Twin of {@link #foldl} with an Int accumulator and result (closures-and-calls.md §14). */
    public static long foldl$OJO_J(Object f, long acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_JJ_J(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_DJ_J(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_CJ_J(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_OJ_J(a[i], acc);
                }
            }
            default -> throw notArray(false);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with an Int accumulator and result (closures-and-calls.md §14). */
    public static long foldr$OJO_J(Object f, long acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_JJ_J(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_DJ_J(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_CJ_J(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_OJ_J(a[i], acc);
                }
            }
            default -> throw notArray(true);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Float accumulator and result (closures-and-calls.md §14). */
    public static double foldl$ODO_D(Object f, double acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_JD_D(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_DD_D(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_CD_D(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_OD_D(a[i], acc);
                }
            }
            default -> throw notArray(false);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Float accumulator and result (closures-and-calls.md §14). */
    public static double foldr$ODO_D(Object f, double acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_JD_D(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_DD_D(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_CD_D(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_OD_D(a[i], acc);
                }
            }
            default -> throw notArray(true);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Char accumulator and result (closures-and-calls.md §14). */
    public static int foldl$OCO_C(Object f, int acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_JC_C(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_DC_C(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_CC_C(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = 0; i < a.length; i++) {
                    acc = c.call_OC_C(a[i], acc);
                }
            }
            default -> throw notArray(false);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Char accumulator and result (closures-and-calls.md §14). */
    public static int foldr$OCO_C(Object f, int acc, Object array) {
        Closure c = (Closure) f;
        switch (array) {
            case long[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_JC_C(a[i], acc);
                }
            }
            case double[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_DC_C(a[i], acc);
                }
            }
            case int[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_CC_C(a[i], acc);
                }
            }
            case Object[] a -> {
                for (int i = a.length - 1; i >= 0; i--) {
                    acc = c.call_OC_C(a[i], acc);
                }
            }
            default -> throw notArray(true);
        }
        return acc;
    }

    // --- map / indexedMap (JsArrayExports.cpp:285-349) --------------------------------------------------

    /**
     * The loop of the map forms: every result in {@code wantedKind} (the element suffix), or -1 for the
     * results' own kind. The element goes to the callback in the array's kind and the result comes back
     * in the wanted kind, through the typed entry of those two kinds ({@code call_J_D} for a
     * {@code long[]} mapped to Floats, ...; result O when the kind is boxed or unknown).
     */
    private static Object mapImpl(Object f, Object array, int wantedKind) {
        int n = JsArrays.length(array);
        if (n == 0) {
            return JsArrays.empty();
        }
        Closure c = (Closure) f;
        if (wantedKind < 0 && c.arity == 1 && c.resultKind != Shapes.KIND_BOXED) {
            wantedKind = c.resultKind; // the callback's own result kind binds the element kind
        }
        JsArrays.Builder out = new JsArrays.Builder(n, wantedKind);
        switch (array) {
            case long[] a -> {
                for (int i = 0; i < n; i++) {
                    mapElemJ(c, a[i], wantedKind, out);
                }
            }
            case double[] a -> {
                for (int i = 0; i < n; i++) {
                    mapElemD(c, a[i], wantedKind, out);
                }
            }
            case int[] a -> {
                for (int i = 0; i < n; i++) {
                    mapElemC(c, a[i], wantedKind, out);
                }
            }
            case Object[] a -> {
                for (int i = 0; i < n; i++) {
                    mapElemO(c, a[i], wantedKind, out);
                }
            }
            default -> throw new IllegalArgumentException("JsArray.map: not a JsArray");
        }
        return out.build();
    }

    /** {@code f x} for an Int element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void mapElemJ(Closure c, long x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
                case Shapes.KIND_INT -> out.addLong(c.call_J_J(x));
                case Shapes.KIND_FLOAT -> out.addDouble(c.call_J_D(x));
                case Shapes.KIND_CHAR -> out.addChar(c.call_J_C(x));
                default -> out.add(c.call_J_O(x));
        }
    }

    /** {@code f x} for a Float element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void mapElemD(Closure c, double x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
                case Shapes.KIND_INT -> out.addLong(c.call_D_J(x));
                case Shapes.KIND_FLOAT -> out.addDouble(c.call_D_D(x));
                case Shapes.KIND_CHAR -> out.addChar(c.call_D_C(x));
                default -> out.add(c.call_D_O(x));
        }
    }

    /** {@code f x} for a Char element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void mapElemC(Closure c, int x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
                case Shapes.KIND_INT -> out.addLong(c.call_C_J(x));
                case Shapes.KIND_FLOAT -> out.addDouble(c.call_C_D(x));
                case Shapes.KIND_CHAR -> out.addChar(c.call_C_C(x));
                default -> out.add(c.call_C_O(x));
        }
    }

    /** {@code f x} for a boxed element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void mapElemO(Closure c, Object x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
                case Shapes.KIND_INT -> out.addLong(c.call_O_J(x));
                case Shapes.KIND_FLOAT -> out.addDouble(c.call_O_D(x));
                case Shapes.KIND_CHAR -> out.addChar(c.call_O_C(x));
                default -> out.add(c.call1(x));
        }
    }

    /** {@code Elm_Kernel_JsArray_map}: each result in its own kind (the first binds the array's). */
    public static Object map(Object f, Object array) {
        return mapImpl(f, array, -1);
    }

    /** {@code Elm_Kernel_JsArray_map_Int}: a {@code long[]}. */
    public static Object map_Int(Object f, Object array) {
        return mapImpl(f, array, Shapes.KIND_INT);
    }

    /** {@code Elm_Kernel_JsArray_map_Float}: a {@code double[]}. */
    public static Object map_Float(Object f, Object array) {
        return mapImpl(f, array, Shapes.KIND_FLOAT);
    }

    /** {@code Elm_Kernel_JsArray_map_Char}: an {@code int[]}. */
    public static Object map_Char(Object f, Object array) {
        return mapImpl(f, array, Shapes.KIND_CHAR);
    }

    /**
     * The loop of the indexedMap forms: {@code f (offset + i) x}, the index raw, the element in the array's
     * kind, the result in {@code wantedKind} or -1 for the results' own kind (typed entries
     * {@code call_J<element>_<result>}).
     */
    private static Object indexedMapImpl(Object f, long offset, Object array, int wantedKind) {
        int n = JsArrays.length(array);
        if (n == 0) {
            return JsArrays.empty();
        }
        Closure c = (Closure) f;
        if (wantedKind < 0 && c.arity == 2 && c.resultKind != Shapes.KIND_BOXED) {
            wantedKind = c.resultKind; // the callback's own result kind binds the element kind
        }
        JsArrays.Builder out = new JsArrays.Builder(n, wantedKind);
        switch (array) {
            case long[] a -> {
                for (int i = 0; i < n; i++) {
                    indexedElemJ(c, offset + i, a[i], wantedKind, out);
                }
            }
            case double[] a -> {
                for (int i = 0; i < n; i++) {
                    indexedElemD(c, offset + i, a[i], wantedKind, out);
                }
            }
            case int[] a -> {
                for (int i = 0; i < n; i++) {
                    indexedElemC(c, offset + i, a[i], wantedKind, out);
                }
            }
            case Object[] a -> {
                for (int i = 0; i < n; i++) {
                    indexedElemO(c, offset + i, a[i], wantedKind, out);
                }
            }
            default -> throw new IllegalArgumentException("JsArray.indexedMap: not a JsArray");
        }
        return out.build();
    }

    /** {@code f index x} for an Int element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void indexedElemJ(Closure c, long index, long x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
            case Shapes.KIND_INT -> out.addLong(c.call_JJ_J(index, x));
            case Shapes.KIND_FLOAT -> out.addDouble(c.call_JJ_D(index, x));
            case Shapes.KIND_CHAR -> out.addChar(c.call_JJ_C(index, x));
            default -> out.add(c.call_JJ_O(index, x));
        }
    }

    /** {@code f index x} for a Float element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void indexedElemD(Closure c, long index, double x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
            case Shapes.KIND_INT -> out.addLong(c.call_JD_J(index, x));
            case Shapes.KIND_FLOAT -> out.addDouble(c.call_JD_D(index, x));
            case Shapes.KIND_CHAR -> out.addChar(c.call_JD_C(index, x));
            default -> out.add(c.call_JD_O(index, x));
        }
    }

    /** {@code f index x} for a Char element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void indexedElemC(Closure c, long index, int x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
            case Shapes.KIND_INT -> out.addLong(c.call_JC_J(index, x));
            case Shapes.KIND_FLOAT -> out.addDouble(c.call_JC_D(index, x));
            case Shapes.KIND_CHAR -> out.addChar(c.call_JC_C(index, x));
            default -> out.add(c.call_JC_O(index, x));
        }
    }

    /** {@code f index x} for a boxed element {@code x}, into {@code out} in {@code wantedKind}. */
    private static void indexedElemO(Closure c, long index, Object x, int wantedKind, JsArrays.Builder out) {
        switch (wantedKind) {
            case Shapes.KIND_INT -> out.addLong(c.call_JO_J(index, x));
            case Shapes.KIND_FLOAT -> out.addDouble(c.call_JO_D(index, x));
            case Shapes.KIND_CHAR -> out.addChar(c.call_JO_C(index, x));
            default -> out.add(c.call_JO_O(index, x));
        }
    }

    /** {@code Elm_Kernel_JsArray_indexedMap}: {@code f (offset + i) x}; offset boxed. */
    public static Object indexedMap(Object f, Object offset, Object array) {
        return indexedMapImpl(f, unboxIndex(offset), array, -1);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int}. */
    public static Object indexedMap_Int(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array, -1);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Int}: a {@code long[]}. */
    public static Object indexedMap_Int_Int(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array, Shapes.KIND_INT);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Float}: a {@code double[]}. */
    public static Object indexedMap_Int_Float(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array, Shapes.KIND_FLOAT);
    }

    /** {@code Elm_Kernel_JsArray_indexedMap_Int_Char}: an {@code int[]}. */
    public static Object indexedMap_Int_Char(Object f, long offset, Object array) {
        return indexedMapImpl(f, offset, array, Shapes.KIND_CHAR);
    }

    // --- slice / appendN ----------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_JsArray_slice_Int}: JavaScript {@code Array.slice}: a negative bound counts from
     * the end, bounds are clamped, and {@code start > end} gives an empty array (JsArrayExports.cpp:540);
     * the result keeps the array's class.
     */
    public static Object slice_Int(long start, long end, Object array) {
        long len = JsArrays.length(array);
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
            return JsArrays.empty();
        }
        Object out = JsArrays.newLike(array, (int) (e - s));
        System.arraycopy(array, (int) s, out, 0, (int) (e - s));
        return JsArrays.checked(out);
    }

    /** {@code Elm_Kernel_JsArray_slice}: bounds boxed. */
    public static Object slice(Object start, Object end, Object array) {
        return slice_Int(unboxIndex(start), unboxIndex(end), array);
    }

    /**
     * {@code Elm_Kernel_JsArray_appendN_Int}: {@code dest} followed by the first {@code n - length dest}
     * elements of {@code source} (none when {@code dest} already has {@code n}). As natively, {@code n}
     * is read as an unsigned 32-bit count (JsArrayExports.cpp:1108), and the result has the class of the
     * operand that contributes elements (dest's when both do; :610-625).
     */
    public static Object appendN_Int(long n, Object dest, Object source) {
        int dl = JsArrays.length(dest);
        int sl = JsArrays.length(source);
        long cap = n & 0xFFFFFFFFL;
        long available = dl < cap ? cap - dl : 0;
        int toCopy = (int) Math.min(available, sl);
        if (dl + toCopy == 0) {
            return JsArrays.empty();
        }
        if (toCopy == 0) {
            return copy(dest);
        }
        if (dl == 0) {
            return slice_Int(0, toCopy, source);
        }
        if (JsArrays.kind(dest) != JsArrays.kind(source)) {
            // Natively an assertion (the kinds of two non-empty operands agree); boxed here.
            Object[] out = java.util.Arrays.copyOf(JsArrays.toBoxedArray(dest), dl + toCopy);
            System.arraycopy(JsArrays.toBoxedArray(source), 0, out, dl, toCopy);
            return JsArrays.checked(out);
        }
        Object out = JsArrays.newLike(dest, dl + toCopy);
        System.arraycopy(dest, 0, out, 0, dl);
        System.arraycopy(source, 0, out, dl, toCopy);
        return JsArrays.checked(out);
    }

    /** {@code Elm_Kernel_JsArray_appendN}: {@code n} boxed. */
    public static Object appendN(Object n, Object dest, Object source) {
        return appendN_Int(unboxIndex(n), dest, source);
    }

    // --- eco extras (JsArrayExports.cpp:1020-1053), not referenced by elm/core ----------------------

    /**
     * {@code Elm_Kernel_JsArray_unsafeInsert}: a copy with {@code value} inserted so it is element
     * {@code index}; an index below 0 inserts at the front, one beyond the length at the end. The value
     * goes in the array's kind; an empty array takes the value's kind (JsArrayExports.cpp:1019).
     */
    public static Object unsafeInsert(long index, Object value, Object array) {
        int len = JsArrays.length(array);
        if (len == 0) {
            return singleton(value);
        }
        int at = index < 0 ? 0 : (int) Math.min(index, len);
        if (!JsArrays.fits(array, value)) {
            Object[] a = JsArrays.toBoxedArray(array);
            Object[] out = new Object[len + 1];
            System.arraycopy(a, 0, out, 0, at);
            out[at] = value;
            System.arraycopy(a, at, out, at + 1, len - at);
            return JsArrays.checked(out);
        }
        Object out = JsArrays.newLike(array, len + 1);
        System.arraycopy(array, 0, out, 0, at);
        JsArrays.store(out, at, value);
        System.arraycopy(array, at, out, at + 1, len - at);
        return JsArrays.checked(out);
    }

    /** {@code Elm_Kernel_JsArray_removeIndex}: a copy without element {@code index}; outside the array, an unchanged copy. */
    public static Object removeIndex(long index, Object array) {
        int len = JsArrays.length(array);
        if (index < 0 || index >= len) {
            return copy(array);
        }
        if (len == 1) {
            return JsArrays.empty();
        }
        int at = (int) index;
        Object out = JsArrays.newLike(array, len - 1);
        System.arraycopy(array, 0, out, 0, at);
        System.arraycopy(array, at + 1, out, at, len - at - 1);
        return JsArrays.checked(out);
    }
}
