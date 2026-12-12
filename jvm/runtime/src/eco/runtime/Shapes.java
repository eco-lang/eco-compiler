package eco.runtime;

import eco.runtime.shape.ConsC;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import eco.runtime.shape.Families;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.LongAdder;

/**
 * The one way Java code builds a heap shape (record, constructor, tuple, list cell) and the registry of
 * a program's shape classes (master plan F7, F9; the contract is design_docs/jvm-backend/shapes.md).
 *
 * <p><b>Picking the class.</b> A shape's class follows from the runtime classes of its field values
 * ({@link #kindOf}: a {@link Long} is an Int slot, a {@link Double} a Float slot, an {@link ElmChar} a
 * Char slot, anything else a boxed slot), never from a static type: F7 makes the two agree (a Long,
 * Double or ElmChar only ever stands for a value whose static type is Int, Float or Char).
 * <ul>
 *   <li>Records and constructors: the class the program registered for the layout key
 *       ({@link #register}), unboxing into its typed constructor; else (no class registered, or a
 *       layout wider than {@link #MAX_TYPED_ARITY} slots) the generic {@link GenericRecord} /
 *       {@link GenericCustom}. A program registers every narrow layout it constructs or projects from its
 *       main class's static initialiser.
 *   <li>Tuples and list cells: always the fixed families {@code eco.runtime.shape.*}.
 * </ul>
 * Generated code constructs its typed classes and the families directly (shapes.md §3.2); it calls
 * {@link Rt#record} and {@link Rt#custom}, which delegate here, only for wide layouts.
 *
 * <p>The varargs factories keep the array they are given when they build a generic object: a caller
 * never writes it afterwards. A caller with a single field whose static type is {@code Object[]} (a
 * JsArray) must wrap it, {@code custom(tag, new Object[] {array})}, or Java passes the array itself as
 * the field array.
 *
 * <p>Typed factories take an Int, Float or Char that the caller holds unboxed already.
 *
 * <p><b>Threads.</b> A program registers its classes from its main class's static initialiser, before
 * any Elm code runs; registration is synchronized and publishes an immutable table (final fields only,
 * JLS 17.5), so lookups are safe from any thread (kernels build shapes on the eco thread and, for some
 * I/O completions, on helper threads).
 */
public final class Shapes {
    private Shapes() {}

    /** Slot kind of a boxed value (any value that is not an Int, Float or Char). */
    public static final int KIND_BOXED = 0;
    /** Slot kind of an Int ({@code long}, boxed {@link Long}). */
    public static final int KIND_INT = 1;
    /** Slot kind of a Float ({@code double}, boxed {@link Double}). */
    public static final int KIND_FLOAT = 2;
    /** Slot kind of a Char ({@code int} code point, boxed {@link ElmChar}). */
    public static final int KIND_CHAR = 3;

    /** The layout-key letter of each kind: O boxed, J Int, D Float, C Char (shapes.md "Layout keys"). */
    static final String KIND_LETTERS = "OJDC";

    /**
     * The widest record or constructor layout that has a typed class: a typed constructor takes
     * {@code this}, the tag and up to 125 two-word slots, within the JVM's 255 parameter slots (JVMS
     * 4.3.3). Wider layouts always use the generic classes (shapes.md "Wide layouts").
     */
    public static final int MAX_TYPED_ARITY = 125;


    /**
     * Whether the factory counts generic records and constructors built while a program has registered
     * classes ({@code -Deco.shapes.stats=true}; {@link #fallbackCounts}).
     */
    static final boolean STATS = Boolean.getBoolean("eco.shapes.stats");

    /**
     * The slot kind a value has when stored in a shape: Long Int, Double Float, ElmChar Char, anything
     * else boxed (a Long, Double or ElmChar only ever stands for an Int, Float or Char, F7).
     */
    public static int kindOf(Object v) {
        if (v instanceof Long) {
            return KIND_INT;
        }
        if (v instanceof Double) {
            return KIND_FLOAT;
        }
        if (v instanceof ElmChar) {
            return KIND_CHAR;
        }
        return KIND_BOXED;
    }

    // --- Records and constructors ----------------------------------------------------------------------

    /**
     * A record with {@code boxed} as its fields in the compiler's layout order; zero fields give
     * {@link Empty#INSTANCE} (the empty record, D4), as {@link Rt#record} does. The registered class of
     * the values' layout, else a {@link GenericRecord} that keeps the array.
     */
    public static Object record(Object... boxed) {
        if (boxed.length == 0) {
            return Empty.INSTANCE;
        }
        Registry r = records;
        if (r != null) {
            Object o = r.make(0, boxed);
            if (o != null) {
                return o;
            }
            if (STATS) {
                countFallback('R', boxed);
            }
        }
        return new GenericRecord(boxed);
    }

    /**
     * A constructor with tag {@code tag} and {@code boxed} as its fields (at least one: nullary
     * constructors are {@link NullCons} or {@link Empty#INSTANCE}). The registered class of the values'
     * layout, else a {@link GenericCustom} that keeps the array.
     */
    public static Custom custom(int tag, Object... boxed) {
        Registry r = customs;
        if (r != null) {
            Object o = r.make(tag, boxed);
            if (o != null) {
                return (Custom) o;
            }
            if (STATS) {
                countFallback('C', boxed);
            }
        }
        return new GenericCustom(tag, boxed);
    }

    // --- Tuples ----------------------------------------------------------------------------------------

    /** The pair {@code (a, b)}. */
    public static Tuple2 tuple2(Object a, Object b) {
        return Families.tuple2(a, b);
    }

    /** The triple {@code (a, b, c)}. */
    public static Tuple3 tuple3(Object a, Object b, Object c) {
        return Families.tuple3(a, b, c);
    }

    // --- List cells ------------------------------------------------------------------------------------

    /** The list cell {@code head :: tail} ({@code tail} a Cons or {@link Empty#INSTANCE}). */
    public static Cons cons(Object head, Object tail) {
        return Families.cons(head, tail);
    }

    /** The list cell {@code head :: tail} of an Int head. */
    public static Cons cons(long head, Object tail) {
        return new ConsJ(head, tail);
    }

    /** The list cell {@code head :: tail} of a Float head. */
    public static Cons cons(double head, Object tail) {
        return new ConsD(head, tail);
    }

    /** The list cell {@code head :: tail} of a Char head (a code point). */
    public static Cons consChar(int head, Object tail) {
        return new ConsC(head, tail);
    }

    // --- Layout keys -----------------------------------------------------------------------------------

    /**
     * The layout key of a record ({@code R:}) or constructor ({@code C:}) shape, or of a tuple
     * ({@code T2:}, {@code T3:}) or list cell ({@code L:}): the family prefix and one letter per slot,
     * O J D C ({@link #kind} of each slot; shapes.md "Layout keys"). For tests and diagnostics.
     */
    public static String layoutKeyOf(Object shape) {
        StringBuilder sb = new StringBuilder();
        switch (shape) {
            case Record r -> {
                sb.append("R:");
                for (int i = 0; i < r.arity(); i++) {
                    sb.append(KIND_LETTERS.charAt(r.kind(i)));
                }
            }
            case Custom c -> {
                sb.append("C:");
                for (int i = 0; i < c.arity(); i++) {
                    sb.append(KIND_LETTERS.charAt(c.kind(i)));
                }
            }
            case Tuple2 t -> sb.append("T2:").append(KIND_LETTERS.charAt(t.kind(0))).append(KIND_LETTERS.charAt(t.kind(1)));
            case Tuple3 t -> sb.append("T3:").append(KIND_LETTERS.charAt(t.kind(0)))
                    .append(KIND_LETTERS.charAt(t.kind(1))).append(KIND_LETTERS.charAt(t.kind(2)));
            case Cons c -> sb.append("L:").append(KIND_LETTERS.charAt(c.headKind()));
            default -> throw new IllegalArgumentException("not a shape: " + shape);
        }
        return sb.toString();
    }

    /** The layout key ({@code prefix} R or C) of the values' runtime classes. */
    static String layoutKey(char prefix, Object[] boxed) {
        StringBuilder sb = new StringBuilder(boxed.length + 2).append(prefix).append(':');
        for (Object v : boxed) {
            sb.append(KIND_LETTERS.charAt(kindOf(v)));
        }
        return sb.toString();
    }

    // --- The registry (F9) -----------------------------------------------------------------------------

    private static final MethodType RECORD_CREATE = MethodType.methodType(Object.class, Object[].class);
    private static final MethodType CUSTOM_CREATE = MethodType.methodType(Object.class, int.class, Object[].class);

    // The registries are immutable objects with final fields, so a plain (non-volatile) read sees either
    // null or a fully built table even without a happens-before edge (JLS 17.5); programs register from
    // their main class's static initialiser, before any other thread exists. Not volatile, so the
    // factory's hot path is a plain load the JIT can hoist.
    /** The registered record classes; null while none is registered (the factory then never looks). */
    private static Registry records;
    /** The registered constructor classes; null while none is registered. */
    private static Registry customs;

    /**
     * Registers a program's shape class for a layout (shapes.md "Registration"): {@code layoutKey} is
     * {@code R:} or {@code C:} and one letter O, J, D or C per slot (1 to {@link #MAX_TYPED_ARITY}
     * slots), and {@code create} the class's static {@code create} method: for a record
     * {@code (Object[]) -> Object}, for a constructor {@code (int tag, Object[]) -> Object}, which
     * unboxes each slot of the array into the class's typed constructor. A later registration of the
     * same key replaces the earlier one (one program per JVM; only tests register twice). Called from the
     * program's static initialiser.
     *
     * @throws IllegalArgumentException for a malformed key or a handle of the wrong type
     */
    public static synchronized void register(String layoutKey, MethodHandle create) {
        boolean isRecord = layoutKey.startsWith("R:");
        if (!isRecord && !layoutKey.startsWith("C:")) {
            throw new IllegalArgumentException("Shapes.register: layout key must start with R: or C:: " + layoutKey);
        }
        String letters = layoutKey.substring(2);
        if (letters.isEmpty() || letters.length() > MAX_TYPED_ARITY) {
            throw new IllegalArgumentException("Shapes.register: a typed layout has 1 to " + MAX_TYPED_ARITY
                    + " slots: " + layoutKey);
        }
        for (int i = 0; i < letters.length(); i++) {
            if (KIND_LETTERS.indexOf(letters.charAt(i)) < 0) {
                throw new IllegalArgumentException("Shapes.register: slot letters are O, J, D, C: " + layoutKey);
            }
        }
        MethodHandle h;
        try {
            h = create.asType(isRecord ? RECORD_CREATE : CUSTOM_CREATE);
        } catch (RuntimeException e) {
            throw new IllegalArgumentException("Shapes.register: " + layoutKey + " needs a create handle of type "
                    + (isRecord ? RECORD_CREATE : CUSTOM_CREATE) + ", got " + create.type(), e);
        }
        Registry old = isRecord ? records : customs;
        Registry next = (old == null ? new Registry(isRecord) : old).with(layoutKey, letters, h);
        if (isRecord) {
            records = next;
        } else {
            customs = next;
        }
    }

    /** Whether a class is registered for {@code layoutKey}. */
    public static boolean isRegistered(String layoutKey) {
        Registry r = layoutKey.startsWith("R:") ? records : layoutKey.startsWith("C:") ? customs : null;
        return r != null && r.all.containsKey(layoutKey);
    }

    /** For self-tests: forgets every registration. */
    static synchronized void clearRegistry() {
        records = null;
        customs = null;
        FALLBACKS.clear();
    }

    private static final ConcurrentHashMap<String, LongAdder> FALLBACKS = new ConcurrentHashMap<>();

    private static void countFallback(char prefix, Object[] boxed) {
        FALLBACKS.computeIfAbsent(layoutKey(prefix, boxed), k -> new LongAdder()).increment();
    }

    /**
     * With {@code -Deco.shapes.stats=true}: the generic records and constructors built while the program
     * had registered classes, by layout key (a typed site never sees one: F9). Empty otherwise.
     */
    public static Map<String, Long> fallbackCounts() {
        Map<String, Long> out = new TreeMap<>();
        FALLBACKS.forEach((k, v) -> out.put(k, v.sum()));
        return out;
    }

    /**
     * With {@code -Deco.shapes.stats=true}: at exit, one line on standard error, {@code eco.shapes.stats:
     * registered=<record keys>+<constructor keys> fallbacks=<total> registeredFallbacks=<n> {key=count, ...}},
     * where registeredFallbacks counts generic objects of a layout that was registered (always 0: F9).
     */
    static {
        if (STATS) {
            // EcoMain ends a program with Runtime.halt, after its exit hooks: report from one.
            EcoMain.addExitHook(() -> {
                Map<String, Long> f = fallbackCounts();
                long total = 0;
                long registered = 0;
                for (Map.Entry<String, Long> e : f.entrySet()) {
                    total += e.getValue();
                    if (isRegistered(e.getKey())) {
                        registered += e.getValue();
                    }
                }
                Registry r = records;
                Registry c = customs;
                System.err.println("eco.shapes.stats: registered=" + (r == null ? 0 : r.all.size()) + "+"
                        + (c == null ? 0 : c.all.size()) + " fallbacks=" + total + " registeredFallbacks="
                        + registered + " " + f);
                System.err.flush();
            });
        }
    }

    /**
     * An immutable table from layout to create handle. Layouts of up to {@link #CODE_SLOTS} slots are
     * keyed by a {@code long}: a 1 bit, then two bits per slot kind, computed from the values without
     * allocating; wider ones (up to {@link #MAX_TYPED_ARITY}) by their key String.
     */
    private static final class Registry {
        static final int CODE_SLOTS = 31;

        final boolean isRecord;
        final long[] codes; // open addressing; 0 is empty (a code always has its leading 1 bit)
        final MethodHandle[] handles;
        final Map<String, MethodHandle> wide;
        final Map<String, MethodHandle> all;

        Registry(boolean isRecord) {
            this(isRecord, new long[8], new MethodHandle[8], Map.of(), Map.of());
        }

        private Registry(boolean isRecord, long[] codes, MethodHandle[] handles, Map<String, MethodHandle> wide,
                Map<String, MethodHandle> all) {
            this.isRecord = isRecord;
            this.codes = codes;
            this.handles = handles;
            this.wide = wide;
            this.all = all;
        }

        static long code(String letters) {
            long c = 1;
            for (int i = 0; i < letters.length(); i++) {
                c = (c << 2) | KIND_LETTERS.indexOf(letters.charAt(i));
            }
            return c;
        }

        static int slot(long code, int mask) {
            long h = code * 0x9E3779B97F4A7C15L;
            return (int) (h >>> 40) & mask;
        }

        Registry with(String key, String letters, MethodHandle h) {
            Map<String, MethodHandle> all2 = new HashMap<>(all);
            all2.put(key, h);
            Map<String, MethodHandle> wide2 = new HashMap<>();
            int narrow = 0;
            for (Map.Entry<String, MethodHandle> e : all2.entrySet()) {
                if (e.getKey().length() - 2 > CODE_SLOTS) {
                    wide2.put(e.getKey(), e.getValue());
                } else {
                    narrow++;
                }
            }
            int cap = 8;
            while (cap < narrow * 2) {
                cap <<= 1;
            }
            long[] codes2 = new long[cap];
            MethodHandle[] handles2 = new MethodHandle[cap];
            for (Map.Entry<String, MethodHandle> e : all2.entrySet()) {
                String l = e.getKey().substring(2);
                if (l.length() > CODE_SLOTS) {
                    continue;
                }
                long c = code(l);
                int s = slot(c, cap - 1);
                while (codes2[s] != 0) {
                    s = (s + 1) & (cap - 1);
                }
                codes2[s] = c;
                handles2[s] = e.getValue();
            }
            return new Registry(isRecord, codes2, handles2, Map.copyOf(wide2), Map.copyOf(all2));
        }

        /** An instance of the registered class for the values' layout, or null if there is none. */
        Object make(int tag, Object[] boxed) {
            int n = boxed.length;
            MethodHandle h;
            if (n <= CODE_SLOTS) {
                long c = 1;
                for (Object v : boxed) {
                    c = (c << 2) | kindOf(v);
                }
                int mask = codes.length - 1;
                int s = slot(c, mask);
                while (true) {
                    long k = codes[s];
                    if (k == c) {
                        h = handles[s];
                        break;
                    }
                    if (k == 0) {
                        return null;
                    }
                    s = (s + 1) & mask;
                }
            } else {
                if (n > MAX_TYPED_ARITY || wide.isEmpty()) {
                    return null;
                }
                h = wide.get(layoutKey(isRecord ? 'R' : 'C', boxed));
                if (h == null) {
                    return null;
                }
            }
            try {
                return isRecord ? (Object) h.invokeExact(boxed) : (Object) h.invokeExact(tag, boxed);
            } catch (RuntimeException | Error e) {
                throw e;
            } catch (Throwable e) {
                throw new IllegalStateException(e);
            }
        }
    }
}
