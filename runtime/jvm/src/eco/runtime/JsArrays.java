package eco.runtime;

/**
 * The one place that knows how a {@code JsArray} is stored on the JVM (phase 4 G10;
 * design_docs/jvm-backend/values-and-shapes.md §7). Named {@code JsArrays}, not {@code Arrays}, so that files which
 * also use {@code java.util.Arrays} need no qualified names, and distinct from the Json kernel's
 * {@code eco.kernel.elm.json.ElmArrays} (which builds elm/core {@code Array} trees).
 *
 * <p><b>Representation.</b> A JsArray is a raw Java array, its kind told apart by its class, as the
 * native header's {@code unboxed} kind bits tell an {@code ElmArray}'s (HEAP_046):
 * <ul>
 *   <li>{@code long[]}: Int elements ({@link Shapes#KIND_INT});
 *   <li>{@code double[]}: Float elements ({@link Shapes#KIND_FLOAT});
 *   <li>{@code int[]}: Char elements, as code points ({@link Shapes#KIND_CHAR});
 *   <li>{@code Object[]}: every other element type (Bool as {@code Boolean}, strings, records,
 *       constructors, closures, nested arrays such as elm/core {@code Array}'s tree nodes, Empty...).
 * </ul>
 * The kind is canonical, as natively: an array whose elements are Ints is always a {@code long[]},
 * whoever built it; an {@code Object[]} JsArray never holds a {@code Long}, {@code Double} or
 * {@link ElmChar} (a Long, Double or ElmChar only ever stands for an Int, Float or Char, F7), nor
 * {@code null}. Every producer decides the class from a typed kernel variant or from the class of the
 * first element ({@link Builder}); a value of another class arriving later (impossible in a well-typed
 * program) turns the array into a boxed {@code Object[]} rather than failing, and
 * {@code -Deco.arrays.check=true} ({@link #CHECK}) reports it.
 *
 * <p><b>The empty array.</b> Every producer returns the one shared zero-length {@code Object[]} for an
 * array with no elements ({@link #empty}), so an array born empty has no kind until its first element
 * (native {@code JsArray.empty} is likewise an {@code allocArray(0)} with no bound kind,
 * JsArrayExports.cpp:463, and the first push binds it, :126-150). Readers treat any zero-length array of
 * any class as that same value (equality, printing and hashing see no elements), so a zero-length array
 * from elsewhere (a Json form's {@code NO_ELEMENTS}) is equal to it.
 *
 * <p><b>Internal arrays.</b> Shape field arrays (GenericRecord/GenericCustom), closure argument arrays and
 * kernels' private {@code Object[]}s are also {@code Object[]}s; none is ever an Elm value, so a value that
 * {@link #isArray} accepts is a JsArray (or an elm/json form's element array, read through the same
 * accessors). Code outside this class and the {@code JsArray} kernel never casts an Elm value to an array
 * class: it uses the accessors below ({@code test/scripts/check-jvm-array-access.sh}). Producers return
 * {@code Object}, never {@code Object[]}, so no JsArray reaches a varargs field list
 * ({@code Shapes.custom(int, Object...)}) as the list itself.
 */
public final class JsArrays {
    private JsArrays() {}

    /** {@code -Deco.arrays.check=true}: every array a producer returns is checked to be canonical. */
    public static final boolean CHECK = Boolean.getBoolean("eco.arrays.check");

    private static final Object[] EMPTY = new Object[0];

    /** The shared empty JsArray (a zero-length {@code Object[]}; JVM_REP_005). */
    public static Object empty() {
        return EMPTY;
    }

    // --- Kind and size --------------------------------------------------------------------------------

    /** Whether {@code v} is a JsArray (an array of one of the four element classes). */
    public static boolean isArray(Object v) {
        return v instanceof Object[] || v instanceof long[] || v instanceof double[] || v instanceof int[];
    }

    /**
     * The element kind of the JsArray {@code arr} ({@link Shapes#KIND_BOXED}, {@code KIND_INT},
     * {@code KIND_FLOAT}, {@code KIND_CHAR}), from its class; -1 for a value that is not a JsArray. A
     * zero-length array has the kind of its class, which says nothing about elements it does not have.
     */
    public static int kind(Object arr) {
        if (arr instanceof Object[]) {
            return Shapes.KIND_BOXED;
        }
        if (arr instanceof long[]) {
            return Shapes.KIND_INT;
        }
        if (arr instanceof double[]) {
            return Shapes.KIND_FLOAT;
        }
        if (arr instanceof int[]) {
            return Shapes.KIND_CHAR;
        }
        return -1;
    }

    /** The number of elements of the JsArray {@code arr}. */
    public static int length(Object arr) {
        return switch (arr) {
            case Object[] a -> a.length;
            case long[] a -> a.length;
            case double[] a -> a.length;
            case int[] a -> a.length;
            default -> throw notArray(arr);
        };
    }

    // --- Element access -------------------------------------------------------------------------------

    /**
     * Element {@code i} of {@code arr} boxed: the generic walkers' view (printer, Json, Dynamic, ports).
     * A primitive element is boxed here (Long, Double, ElmChar); hot paths read in the array's kind.
     */
    public static Object get(Object arr, int i) {
        return switch (arr) {
            case Object[] a -> a[i];
            case long[] a -> Long.valueOf(a[i]);
            case double[] a -> Double.valueOf(a[i]);
            case int[] a -> ElmChar.of(a[i]);
            default -> throw notArray(arr);
        };
    }

    /**
     * Element {@code index} of the Int array {@code arr}, raw: {@code JsArray.unsafeGet} with an Int result
     * (kernel twin, phase 4 G11). An index outside the array throws ArrayIndexOutOfBoundsException (the
     * whole 64-bit index is checked, as natively); a boxed array holding a Long (not canonical) is read
     * through its box.
     */
    public static long getLong(Object arr, long index) {
        if (arr instanceof long[] a) {
            return a[checkIndex(index, a.length)];
        }
        return ((Long) boxedAt(arr, index)).longValue();
    }

    /** Element {@code index} of the Float array {@code arr}, raw (see {@link #getLong}). */
    public static double getDouble(Object arr, long index) {
        if (arr instanceof double[] a) {
            return a[checkIndex(index, a.length)];
        }
        return ((Double) boxedAt(arr, index)).doubleValue();
    }

    /** Element {@code index} of the Char array {@code arr}, raw, as a code point (see {@link #getLong}). */
    public static int getChar(Object arr, long index) {
        if (arr instanceof int[] a) {
            return a[checkIndex(index, a.length)];
        }
        return ((ElmChar) boxedAt(arr, index)).code;
    }

    /** Element {@code index} boxed, the index checked as {@code JsArray.unsafeGet} checks it. */
    public static Object boxedAt(Object arr, long index) {
        return get(arr, checkIndex(index, length(arr)));
    }

    private static int checkIndex(long index, int length) {
        if (index < 0 || index >= length) {
            throw new ArrayIndexOutOfBoundsException("JsArray.unsafeGet: index " + index + " of length " + length);
        }
        return (int) index;
    }

    /**
     * The {@code Object[]} of the boxed-kind JsArray {@code arr} (any zero-length array gives the shared
     * empty one), for code that walks elements it knows are boxed (tree nodes, trie slots, Json forms).
     * The caller must not write it. A primitive array throws ClassCastException.
     */
    public static Object[] objects(Object arr) {
        if (arr instanceof Object[] a) {
            return a;
        }
        if (length(arr) == 0) {
            return EMPTY;
        }
        throw new ClassCastException("JsArray of kind " + kind(arr) + " read as boxed elements");
    }

    /**
     * The elements of {@code arr} boxed, in order: the {@code Object[]} itself for a boxed-kind array (do not
     * write it), else a boxed copy. For cold generic walkers only (it boxes every primitive element).
     */
    public static Object[] toBoxedArray(Object arr) {
        if (arr instanceof Object[] a) {
            return a;
        }
        int n = length(arr);
        Object[] out = new Object[n];
        for (int i = 0; i < n; i++) {
            out[i] = get(arr, i);
        }
        return out;
    }

    // --- Equality and hashing support -------------------------------------------------------------------

    /**
     * Whether the JsArrays {@code x} and {@code y}, both primitive of the same kind and of equal length,
     * hold equal elements: Ints and Chars by value, Floats by IEEE {@code ==} (NaN unequal to itself, 0.0
     * equal to -0.0), as {@code Structural.equal} compares their boxes.
     */
    public static boolean primitiveElementsEqual(Object x, Object y) {
        switch (x) {
            case long[] a -> {
                return java.util.Arrays.equals(a, (long[]) y);
            }
            case int[] a -> {
                return java.util.Arrays.equals(a, (int[]) y);
            }
            case double[] a -> {
                double[] b = (double[]) y;
                for (int i = 0; i < a.length; i++) {
                    if (a[i] != b[i]) {
                        return false;
                    }
                }
                return true;
            }
            default -> throw new IllegalArgumentException("not a primitive JsArray");
        }
    }

    /** The raw Int elements of a {@code KIND_INT} JsArray, for readers that loop in its kind; do not write. */
    public static long[] longs(Object arr) {
        return arr instanceof long[] a ? a : EMPTY_LONGS;
    }

    /** The raw Float elements of a {@code KIND_FLOAT} JsArray (see {@link #longs}). */
    public static double[] doubles(Object arr) {
        return arr instanceof double[] a ? a : EMPTY_DOUBLES;
    }

    /** The raw Char code points of a {@code KIND_CHAR} JsArray (see {@link #longs}). */
    public static int[] chars(Object arr) {
        return arr instanceof int[] a ? a : EMPTY_CHARS;
    }

    // --- Typed views for the array templates (JVM phase 5 H11) --------------------------------------
    //
    // The operand of an eco.array.* template expanded at its call site (EcoToJvmArray.cpp) is read
    // through one of these: the array in its element class, the zero-length array of that class for any
    // zero-length array (the shared empty JsArray is an Object[], so a typed cast must never meet it),
    // and a ClassCastException for a non-empty array of another class (a kind mismatch, which
    // longs/doubles/chars would silently answer as empty). Small, so that they inline at the call site.

    /** The Int elements of {@code arr} (an Int JsArray, or any empty one); do not write. */
    public static long[] longsOf(Object arr) {
        if (arr instanceof long[] a) {
            return a;
        }
        return emptyOr(arr, EMPTY_LONGS);
    }

    /** The Float elements of {@code arr} (a Float JsArray, or any empty one); do not write. */
    public static double[] doublesOf(Object arr) {
        if (arr instanceof double[] a) {
            return a;
        }
        return emptyOr(arr, EMPTY_DOUBLES);
    }

    /** The Char code points of {@code arr} (a Char JsArray, or any empty one); do not write. */
    public static int[] charsOf(Object arr) {
        if (arr instanceof int[] a) {
            return a;
        }
        return emptyOr(arr, EMPTY_CHARS);
    }

    /** The boxed elements of {@code arr} (a boxed-kind JsArray, or any empty one); do not write. */
    public static Object[] objectsOf(Object arr) {
        if (arr instanceof Object[] a) {
            return a;
        }
        return emptyOr(arr, EMPTY);
    }

    /**
     * The element count of {@code eco.array.initialize} (JsArray.initialize) of {@code size}: 0 for a size
     * at most 0; an ArithmeticException beyond an int, as the kernel's {@code Math.toIntExact}.
     */
    public static int templateSize(long size) {
        return size <= 0 ? 0 : Math.toIntExact(size);
    }

    /** {@code empty} when {@code arr} is a zero-length JsArray; otherwise a kind mismatch (out of line). */
    private static <T> T emptyOr(Object arr, T empty) {
        if (length(arr) == 0) {
            return empty;
        }
        throw new ClassCastException("JsArray of kind " + kind(arr) + " read as "
                + empty.getClass().getComponentType() + " elements by an array template");
    }

    private static final long[] EMPTY_LONGS = new long[0];
    private static final double[] EMPTY_DOUBLES = new double[0];
    private static final int[] EMPTY_CHARS = new int[0];

    // --- Producers ------------------------------------------------------------------------------------

    /** The JsArray of the Ints {@code a}, adopted (the caller must not write it again). */
    public static Object ofLongs(long[] a) {
        return a.length == 0 ? EMPTY : checked(a);
    }

    /** The JsArray of the Floats {@code a}, adopted. */
    public static Object ofDoubles(double[] a) {
        return a.length == 0 ? EMPTY : checked(a);
    }

    /** The JsArray of the Chars (code points) {@code a}, adopted. */
    public static Object ofChars(int[] a) {
        return a.length == 0 ? EMPTY : checked(a);
    }

    /**
     * The JsArray of the boxed-kind values {@code a} (records, constructors, strings, tree nodes...),
     * adopted. The caller knows no element is an Int, Float or Char; {@link #CHECK} verifies it. Use
     * {@link #fromBoxed} when the elements may be primitives.
     */
    public static Object ofObjects(Object[] a) {
        return a.length == 0 ? EMPTY : checked(a);
    }

    /** The JsArray of {@code elements} (any kinds, boxed), in the canonical class of its elements; copies. */
    public static Object fromBoxed(Object[] elements) {
        return fromBoxed(elements, 0, elements.length);
    }

    /** The JsArray of {@code elements[from..to)}, in the canonical class of its elements; copies. */
    public static Object fromBoxed(Object[] elements, int from, int to) {
        Builder b = new Builder(to - from);
        for (int i = from; i < to; i++) {
            b.add(elements[i]);
        }
        return b.build();
    }

    /**
     * A fresh array of the class of {@code arr} and length {@code n}, for copying kernels
     * ({@code System.arraycopy} then copies between arrays of one class). Not itself a JsArray until filled.
     */
    public static Object newLike(Object arr, int n) {
        return switch (arr) {
            case Object[] a -> new Object[n];
            case long[] a -> new long[n];
            case double[] a -> new double[n];
            case int[] a -> new int[n];
            default -> throw notArray(arr);
        };
    }

    /**
     * Whether the boxed value {@code v} can be stored in the JsArray {@code arr}'s kind without changing
     * it: a Long into a {@code long[]}, a Double into a {@code double[]}, an ElmChar into an {@code int[]},
     * any other value into an {@code Object[]}.
     */
    public static boolean fits(Object arr, Object v) {
        return kind(arr) == Shapes.kindOf(v);
    }

    /** Stores the boxed {@code v} at {@code i} of {@code arr} in the array's kind; {@code v} must {@link #fits}. */
    public static void store(Object arr, int i, Object v) {
        switch (arr) {
            case Object[] a -> a[i] = v;
            case long[] a -> a[i] = ((Long) v).longValue();
            case double[] a -> a[i] = ((Double) v).doubleValue();
            case int[] a -> a[i] = ((ElmChar) v).code;
            default -> throw notArray(arr);
        }
    }

    /** {@code arr} itself after checking it is canonical when {@link #CHECK} is on. */
    public static Object checked(Object arr) {
        if (CHECK) {
            verify(arr);
        }
        return arr;
    }

    /**
     * Throws IllegalStateException unless {@code arr} is a canonical JsArray: an array of one of the four
     * classes; zero-length only as the shared empty array; an {@code Object[]} with no null and no Long,
     * Double or ElmChar element.
     */
    public static void verify(Object arr) {
        if (!isArray(arr)) {
            throw new IllegalStateException("eco.arrays.check: not a JsArray: " + describe(arr));
        }
        if (length(arr) == 0 && arr != EMPTY) {
            throw new IllegalStateException("eco.arrays.check: a zero-length " + arr.getClass().getSimpleName()
                    + " that is not the shared empty JsArray");
        }
        if (arr instanceof Object[] a) {
            for (int i = 0; i < a.length; i++) {
                Object e = a[i];
                if (e == null || Shapes.kindOf(e) != Shapes.KIND_BOXED) {
                    throw new IllegalStateException("eco.arrays.check: Object[] JsArray of length " + a.length
                            + " holds " + describe(e) + " at " + i + " (an Int, Float or Char array must be"
                            + " long[], double[] or int[])");
                }
            }
        }
    }

    private static String describe(Object v) {
        return v == null ? "null" : v.getClass().getName();
    }

    private static IllegalArgumentException notArray(Object v) {
        return new IllegalArgumentException("not a JsArray: " + describe(v));
    }

    // --- Builder ----------------------------------------------------------------------------------------

    /**
     * Builds a JsArray element by element, in the canonical class: the kind is the one given to the
     * constructor (a typed kernel variant), else the kind of the first element added; raw elements
     * ({@link #addLong}, {@link #addDouble}, {@link #addChar}) are stored without a box. An element of
     * another kind (an ill-typed caller) turns the array into a boxed {@code Object[]} ({@link #CHECK}
     * reports it at {@link #build}); natively the same is a canonical-kind defect.
     */
    public static final class Builder {
        private int kind; // -1 unbound
        private long[] js;
        private double[] ds;
        private int[] cs;
        private Object[] os;
        private int n;

        /** A builder for about {@code capacity} elements whose kind the first element decides. */
        public Builder(int capacity) {
            this(capacity, -1);
        }

        /** A builder for about {@code capacity} elements of kind {@code kind} (-1: the first element's). */
        public Builder(int capacity, int kind) {
            this.capacity = Math.max(capacity, 0);
            this.kind = -1;
            if (kind >= 0) {
                bind(kind, this.capacity);
            }
        }

        private final int capacity;

        private void bind(int k, int cap) {
            kind = k;
            int c = Math.max(cap, 1);
            switch (k) {
                case Shapes.KIND_INT -> js = new long[c];
                case Shapes.KIND_FLOAT -> ds = new double[c];
                case Shapes.KIND_CHAR -> cs = new int[c];
                default -> os = new Object[c];
            }
        }

        /** The number of elements added. */
        public int size() {
            return n;
        }

        /** Adds the boxed value {@code v} (a Long, Double or ElmChar is stored raw in a primitive array). */
        public void add(Object v) {
            if (kind < 0) {
                bind(Shapes.kindOf(v), capacity);
            }
            switch (kind) {
                case Shapes.KIND_INT -> {
                    if (v instanceof Long l) {
                        growJ();
                        js[n++] = l.longValue();
                        return;
                    }
                }
                case Shapes.KIND_FLOAT -> {
                    if (v instanceof Double d) {
                        growD();
                        ds[n++] = d.doubleValue();
                        return;
                    }
                }
                case Shapes.KIND_CHAR -> {
                    if (v instanceof ElmChar c) {
                        growC();
                        cs[n++] = c.code;
                        return;
                    }
                }
                default -> {
                    growO();
                    os[n++] = v;
                    return;
                }
            }
            demote();
            growO();
            os[n++] = v;
        }

        /** Adds the raw Int {@code v}. */
        public void addLong(long v) {
            if (kind < 0) {
                bind(Shapes.KIND_INT, capacity);
            }
            if (kind == Shapes.KIND_INT) {
                growJ();
                js[n++] = v;
            } else {
                add(Long.valueOf(v));
            }
        }

        /** Adds the raw Float {@code v}. */
        public void addDouble(double v) {
            if (kind < 0) {
                bind(Shapes.KIND_FLOAT, capacity);
            }
            if (kind == Shapes.KIND_FLOAT) {
                growD();
                ds[n++] = v;
            } else {
                add(Double.valueOf(v));
            }
        }

        /** Adds the raw Char (code point) {@code v}. */
        public void addChar(int v) {
            if (kind < 0) {
                bind(Shapes.KIND_CHAR, capacity);
            }
            if (kind == Shapes.KIND_CHAR) {
                growC();
                cs[n++] = v;
            } else {
                add(ElmChar.of(v));
            }
        }

        /** The JsArray of the elements added (the shared empty array when none was); the builder is spent. */
        public Object build() {
            if (n == 0) {
                return EMPTY;
            }
            Object out = switch (kind) {
                case Shapes.KIND_INT -> js.length == n ? js : java.util.Arrays.copyOf(js, n);
                case Shapes.KIND_FLOAT -> ds.length == n ? ds : java.util.Arrays.copyOf(ds, n);
                case Shapes.KIND_CHAR -> cs.length == n ? cs : java.util.Arrays.copyOf(cs, n);
                default -> os.length == n ? os : java.util.Arrays.copyOf(os, n);
            };
            return checked(out);
        }

        /** Re-stores the elements so far boxed, in an Object[] (an element of another kind arrived). */
        private void demote() {
            Object[] o = new Object[Math.max(n * 2, 4)];
            for (int i = 0; i < n; i++) {
                o[i] = switch (kind) {
                    case Shapes.KIND_INT -> Long.valueOf(js[i]);
                    case Shapes.KIND_FLOAT -> Double.valueOf(ds[i]);
                    default -> ElmChar.of(cs[i]);
                };
            }
            os = o;
            js = null;
            ds = null;
            cs = null;
            kind = Shapes.KIND_BOXED;
        }

        private void growJ() {
            if (n == js.length) {
                js = java.util.Arrays.copyOf(js, n * 2);
            }
        }

        private void growD() {
            if (n == ds.length) {
                ds = java.util.Arrays.copyOf(ds, n * 2);
            }
        }

        private void growC() {
            if (n == cs.length) {
                cs = java.util.Arrays.copyOf(cs, n * 2);
            }
        }

        private void growO() {
            if (n == os.length) {
                os = java.util.Arrays.copyOf(os, n * 2);
            }
        }
    }
}
