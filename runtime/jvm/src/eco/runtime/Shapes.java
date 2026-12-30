package eco.runtime;

import eco.runtime.shape.Chunks;
import eco.runtime.shape.ConsC;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import eco.runtime.shape.CustomC;
import eco.runtime.shape.CustomD;
import eco.runtime.shape.CustomDO;
import eco.runtime.shape.CustomJ;
import eco.runtime.shape.CustomJ2;
import eco.runtime.shape.CustomJ2O2;
import eco.runtime.shape.CustomJC;
import eco.runtime.shape.CustomJD;
import eco.runtime.shape.CustomJ3;
import eco.runtime.shape.CustomJO;
import eco.runtime.shape.CustomOC;
import eco.runtime.shape.CustomOD;
import eco.runtime.shape.CustomOJ;
import eco.runtime.shape.Families;
import eco.runtime.shape.RecordJ2;
import eco.runtime.shape.RecordJ2O2;
import eco.runtime.shape.RecordJO;
import eco.runtime.shape.RecordJO3;
import eco.runtime.shape.Tuple2CO;
import eco.runtime.shape.Tuple2DO;
import eco.runtime.shape.Tuple2JD;
import eco.runtime.shape.Tuple2JJ;
import eco.runtime.shape.Tuple2JO;
import eco.runtime.shape.Tuple2OD;
import eco.runtime.shape.Tuple2OJ;
import eco.runtime.shape.Tuple3JJJ;
import eco.runtime.shape.Tuple3JJO;
import eco.runtime.shape.Tuple3JOJ;
import eco.runtime.shape.Tuple3JOO;
import eco.runtime.shape.Tuple3OOJ;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandleInfo;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.List;
import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.LongAdder;

/**
 * The one way Java code builds a heap shape (record, constructor, tuple, list cell) and the registry of
 * a program's shape classes (master plan F7, F9; the contract is design_docs/jvm-backend/values-and-shapes.md §2).
 *
 * <p><b>Picking the class.</b> A shape's class follows from the runtime classes of its field values
 * ({@link #kindOf}: a {@link Long} is an Int slot, a {@link Double} a Float slot, an {@link ElmChar} a
 * Char slot, anything else a boxed slot), never from a static type: F7 makes the two agree (a Long,
 * Double or ElmChar only ever stands for a value whose static type is Int, Float or Char).
 * <ul>
 *   <li>Records and constructors: the class the program registered for the layout key
 *       ({@link #register}), unboxing into its typed constructor; else, for a layout of 1 to
 *       {@link #SMALL_SLOTS} slots, the fixed class {@code eco.runtime.shape.Record<RLE>} /
 *       {@code Custom<RLE>} (master plan G9; generated code names these classes too, so a program
 *       registers only its wider layouts); else (no class registered, or a layout wider than
 *       {@link #MAX_TYPED_ARITY} slots) the generic {@link GenericRecord} / {@link GenericCustom}. A
 *       program registers every other narrow layout it constructs or projects from its main class's
 *       static initialiser. A registration of a small layout (a program compiled before the fixed
 *       classes) still wins over the fixed class, so both kinds of program run.
 *   <li>Tuples and list cells: always the fixed families {@code eco.runtime.shape.*}.
 * </ul>
 * Generated code constructs its typed classes and the families directly (values-and-shapes.md §3.1); it calls
 * {@link Rt#record} and {@link Rt#custom}, which delegate here, only for wide layouts.
 *
 * <p>The varargs factories keep the array they are given when they build a generic object: a caller
 * never writes it afterwards. A caller with a single field whose static type is {@code Object[]} must
 * wrap it, {@code custom(tag, new Object[] {array})}, or Java passes the array itself as the field
 * array. A JsArray is never held at that static type outside {@link JsArrays} and the JsArray kernel:
 * JsArrays' producers return {@code Object} (design_docs/jvm-backend/values-and-shapes.md §7), so a JsArray passed
 * alone is always one field.
 *
 * <p>Typed factories take an Int, Float or Char that the caller holds unboxed already, and box
 * nothing: {@code tuple2JO(long, Object)}, {@code customJ(int, long)}, {@code recordJJOO(long, long,
 * Object, Object)}…; the letters name the layout (values-and-shapes.md §2 "Layout keys"), so no overload resolution
 * between {@code long}, {@code int} and {@code Object} can pick the wrong one. A typed record or
 * constructor factory honours a registration of its layout exactly like the varargs factory (through
 * the registered class's typed constructor), so its result is the class compiled code casts to.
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

    /** The layout-key letter of each kind: O boxed, J Int, D Float, C Char (values-and-shapes.md §2 "Layout keys"). */
    static final String KIND_LETTERS = "OJDC";

    /**
     * The widest record or constructor layout that has a typed class: a typed constructor takes
     * {@code this}, the tag and up to 125 two-word slots, within the JVM's 255 parameter slots (JVMS
     * 4.3.3). Wider layouts always use the generic classes (values-and-shapes.md §2 "Wide layouts").
     */
    public static final int MAX_TYPED_ARITY = 125;

    /**
     * The widest record or constructor layout with a fixed class in the runtime
     * ({@code eco.runtime.shape.Record<RLE>} / {@code Custom<RLE>}, generated by gen_shapes.py:
     * 84 + 84 classes; values-and-shapes.md §2 "Fixed families").
     */
    public static final int SMALL_SLOTS = 3;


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
        if (StrCheck.MODE != 0) {
            StrCheck.slots(boxed);
        }
        int n = boxed.length;
        if (n == 0) {
            return Empty.INSTANCE;
        }
        Registry r = records;
        if (n <= SMALL_SLOTS) {
            if (r != null && r.hasSmall) {
                Object o = r.make(0, boxed);
                if (o != null) {
                    return o;
                }
            }
            return Families.record(boxed);
        }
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
        if (StrCheck.MODE != 0) {
            StrCheck.slots(boxed);
        }
        Registry r = customs;
        int n = boxed.length;
        if (n <= SMALL_SLOTS && n > 0) {
            if (r != null && r.hasSmall) {
                Object o = r.make(tag, boxed);
                if (o != null) {
                    return (Custom) o;
                }
            }
            return Families.custom(tag, boxed);
        }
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

    // --- Typed record and constructor factories (no box; G9) -------------------------------------------
    //
    // Only the layouts kernels build while holding a primitive. Each looks for a registration of its layout
    // (the class compiled code casts to wins, JVM_SHAPE_001) and otherwise builds the runtime's fixed class:
    // the small family member, or for the three wider kernel layouts (gen_shapes.py KERNEL_LAYOUTS) a fixed
    // class only these factories build (no typed site of the program casts to it: it has none).

    private static final long CODE_J = code("J");
    private static final long CODE_D = code("D");
    private static final long CODE_C = code("C");
    private static final long CODE_JO = code("JO");
    private static final long CODE_DO = code("DO");
    private static final long CODE_OJ = code("OJ");
    private static final long CODE_OD = code("OD");
    private static final long CODE_OC = code("OC");
    private static final long CODE_JD = code("JD");
    private static final long CODE_JC = code("JC");
    private static final long CODE_JJ = code("JJ");
    private static final long CODE_JJJ = code("JJJ");
    private static final long CODE_JJOO = code("JJOO");
    private static final long CODE_JOOO = code("JOOO");

    /**
     * The one-field constructor {@code tag f0} ({@code Just x}, {@code Ok x}, ...) without the varargs
     * array and the layout dispatch of {@link #custom(int, Object...)}: when no program registered a
     * small layout (the usual case) and {@code f0} is a boxed-kind value, the fixed class
     * {@code C:O}, exactly what {@link #custom} builds then; otherwise (an Int, Float or Char box,
     * or registered small layouts, whose class must win, JVM_SHAPE_001) it is {@link #custom}.
     */
    public static Custom customO(int tag, Object f0) {
        Registry r = customs;
        if ((r != null && r.hasSmall) || kindOf(f0) != KIND_BOXED || StrCheck.MODE != 0) {
            return custom(tag, new Object[] {f0});
        }
        return new eco.runtime.shape.CustomO(tag, f0);
    }

    /** The constructor {@code tag f0} of layout {@code C:J} ({@code Just 5}, a Json Int, a {@code Posix}). */
    public static Custom customJ(int tag, long f0) {
        MethodHandle h = smallTyped(customs, CODE_J);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJ(tag, f0);
    }

    /** The constructor {@code tag f0} of layout {@code C:D} ({@code Just 2.5}, a Json Float). */
    public static Custom customD(int tag, double f0) {
        MethodHandle h = smallTyped(customs, CODE_D);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomD(tag, f0);
    }

    /** The constructor {@code tag f0} of layout {@code C:C} ({@code Just 'c'}). */
    public static Custom customC(int tag, int f0) {
        MethodHandle h = smallTyped(customs, CODE_C);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomC(tag, f0);
    }

    /**
     * The one-field constructor {@code tag v} whose field is slot {@code i} of {@code src}, copied in its
     * kind ({@code Just} of a decoded value, of a tuple's second component, …): no box for a typed slot.
     */
    public static Custom customOfSlot(int tag, Shape src, int i) {
        return switch (src.kind(i)) {
            case KIND_INT -> customJ(tag, src.getLong(i));
            case KIND_FLOAT -> customD(tag, src.getDouble(i));
            case KIND_CHAR -> customC(tag, src.getChar(i));
            default -> custom(tag, new Object[] {src.get(i)});
        };
    }

    /**
     * The two-field constructor {@code tag v f1} whose first field is slot {@code i} of {@code src}, copied
     * in its kind, and whose second is the boxed value {@code f1} (an Int slot gives {@code C:JO}, …).
     */
    public static Custom customOfSlotAnd(int tag, Shape src, int i, Object f1) {
        return switch (src.kind(i)) {
            case KIND_INT -> customJO(tag, src.getLong(i), f1);
            case KIND_FLOAT -> customDO(tag, src.getDouble(i), f1);
            default -> custom(tag, src.get(i), f1); // a Char boxes here (no kernel needs C:CO)
        };
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:JO}. */
    public static Custom customJO(int tag, long f0, Object f1) {
        MethodHandle h = smallTyped(customs, CODE_JO);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJO(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:DO}. */
    public static Custom customDO(int tag, double f0, Object f1) {
        MethodHandle h = smallTyped(customs, CODE_DO);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomDO(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:OJ}. */
    public static Custom customOJ(int tag, Object f0, long f1) {
        MethodHandle h = smallTyped(customs, CODE_OJ);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomOJ(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:OD}. */
    public static Custom customOD(int tag, Object f0, double f1) {
        MethodHandle h = smallTyped(customs, CODE_OD);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomOD(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:JJ} (a Dynamic: type id and payload, HEAP_092). */
    public static Custom customJJ(int tag, long f0, long f1) {
        MethodHandle h = smallTyped(customs, CODE_JJ);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJ2(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:JD} (a Dynamic: type id and payload, HEAP_092). */
    public static Custom customJD(int tag, long f0, double f1) {
        MethodHandle h = smallTyped(customs, CODE_JD);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJD(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:JC} (a Dynamic: type id and payload, HEAP_092). */
    public static Custom customJC(int tag, long f0, int f1) {
        MethodHandle h = smallTyped(customs, CODE_JC);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJC(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1} of layout {@code C:OC} (a port leaf of a Char). */
    public static Custom customOC(int tag, Object f0, int f1) {
        MethodHandle h = smallTyped(customs, CODE_OC);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomOC(tag, f0, f1);
    }

    /** The constructor {@code tag f0 f1 f2} of layout {@code C:JJJ} (a Regex: id and two flags). */
    public static Custom customJJJ(int tag, long f0, long f1, long f2) {
        MethodHandle h = smallTyped(customs, CODE_JJJ);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1, f2);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJ3(tag, f0, f1, f2);
    }

    /** The constructor {@code tag f0 f1 f2 f3} of layout {@code C:JJOO}. */
    public static Custom customJJOO(int tag, long f0, long f1, Object f2, Object f3) {
        Registry r = customs;
        MethodHandle h = r == null ? null : r.typed(CODE_JJOO);
        if (h != null) {
            try {
                return (Custom) h.invokeExact(tag, f0, f1, f2, f3);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new CustomJ2O2(tag, f0, f1, f2, f3); // no program class: the runtime's fixed one
    }

    /** The record {@code {f0, f1}} of layout {@code R:JJ}. */
    public static Record recordJJ(long f0, long f1) {
        MethodHandle h = smallTyped(records, CODE_JJ);
        if (h != null) {
            try {
                return (Record) h.invokeExact(f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new RecordJ2(f0, f1);
    }

    /** The record {@code {f0, f1}} of layout {@code R:JO}. */
    public static Record recordJO(long f0, Object f1) {
        MethodHandle h = smallTyped(records, CODE_JO);
        if (h != null) {
            try {
                return (Record) h.invokeExact(f0, f1);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new RecordJO(f0, f1);
    }

    /** The record of layout {@code R:JJOO} (Regex {@code Match}: index, number, match, submatches). */
    public static Object recordJJOO(long f0, long f1, Object f2, Object f3) {
        Registry r = records;
        MethodHandle h = r == null ? null : r.typed(CODE_JJOO);
        if (h != null) {
            try {
                return (Record) h.invokeExact(f0, f1, f2, f3);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new RecordJ2O2(f0, f1, f2, f3); // no program class: the runtime's fixed one
    }

    /** The record of layout {@code R:JOOO} (Http {@code Metadata}: statusCode, headers, statusText, url). */
    public static Object recordJOOO(long f0, Object f1, Object f2, Object f3) {
        Registry r = records;
        MethodHandle h = r == null ? null : r.typed(CODE_JOOO);
        if (h != null) {
            try {
                return (Record) h.invokeExact(f0, f1, f2, f3);
            } catch (Throwable e) {
                throw rethrow(e);
            }
        }
        return new RecordJO3(f0, f1, f2, f3); // no program class: the runtime's fixed one
    }

    /** The layout code of a key's letters: a 1 bit, then two bits per slot kind (Registry.code). */
    private static long code(String letters) {
        return Registry.code(letters);
    }

    /** The typed constructor handle a program registered for a small layout, or null (the usual case). */
    private static MethodHandle smallTyped(Registry r, long code) {
        return r != null && r.hasSmall ? r.typed(code) : null;
    }

    private static RuntimeException rethrow(Throwable e) {
        if (e instanceof RuntimeException re) {
            throw re;
        }
        if (e instanceof Error er) {
            throw er;
        }
        return new IllegalStateException(e);
    }

    // --- Building from slots (SlotRow) ---------------------------------------------------------------
    //
    // A walker that builds an Elm value from a description holds each slot in its kind; these build the
    // layout's class through its typed constructor, adapted once per layout to (int tag, Object[] refs,
    // long[] bits), so nothing is boxed (HEAP_046). The class is the one a program registered for the
    // layout, else the runtime's fixed class (1 to 3 slots, tuples); a layout with neither (no typed site of
    // the program reads it, F9) falls back to the boxed factory.

    private static final ConcurrentHashMap<String, MethodHandle> ROW_BUILDERS = new ConcurrentHashMap<>();
    private static final MethodType ROW_BUILD = MethodType.methodType(Object.class, int.class, Object[].class,
            long[].class);
    private static final MethodHandle NO_BUILDER = MethodHandles.constant(Object.class, null);

    /** A record of the row's slots in layout order; zero slots give {@link Empty#INSTANCE}. */
    public static Object record(SlotRow row) {
        if (row.size() == 0) {
            return Empty.INSTANCE;
        }
        Object o = buildRow('R', 0, row);
        if (o != null) {
            return o;
        }
        Object[] boxed = new Object[row.size()];
        for (int i = 0; i < boxed.length; i++) {
            boxed[i] = row.boxed(i);
        }
        return record(boxed);
    }

    /** The constructor {@code tag} with the row's slots (at least one). */
    public static Custom custom(int tag, SlotRow row) {
        Object o = buildRow('C', tag, row);
        if (o != null) {
            return (Custom) o;
        }
        Object[] boxed = new Object[row.size()];
        for (int i = 0; i < boxed.length; i++) {
            boxed[i] = row.boxed(i);
        }
        return custom(tag, boxed);
    }

    /** The pair or triple of the row's two or three slots. */
    public static Object tuple(SlotRow row) {
        if (row.size() != 2 && row.size() != 3) {
            throw new IllegalArgumentException("Shapes.tuple: a tuple has 2 or 3 slots, not " + row.size());
        }
        return buildRow('T', 0, row);
    }

    private static Object buildRow(char prefix, int tag, SlotRow row) {
        String key = prefix + ":" + row.letters();
        MethodHandle h = ROW_BUILDERS.get(key);
        if (h == null) {
            h = rowBuilder(prefix, key.substring(2));
            ROW_BUILDERS.put(key, h);
        }
        if (h == NO_BUILDER) {
            return null;
        }
        try {
            return (Object) h.invokeExact(tag, row.refs, row.bits);
        } catch (Throwable e) {
            throw rethrow(e);
        }
    }

    /** The typed constructor of a layout adapted to {@link #ROW_BUILD}, or {@link #NO_BUILDER}. */
    private static MethodHandle rowBuilder(char prefix, String letters) {
        MethodHandle ctor = null;
        boolean tagged = prefix == 'C';
        Registry r = prefix == 'R' ? records : prefix == 'C' ? customs : null;
        if (r != null) {
            ctor = r.allTyped.get(prefix + ":" + letters);
        }
        if (ctor == null && (letters.length() <= SMALL_SLOTS || prefix == 'T')) {
            String name = prefix == 'T' ? "Tuple" + letters.length() + letters
                    : (prefix == 'R' ? "Record" : "Custom") + rle(letters);
            try {
                Class<?> c = Class.forName("eco.runtime.shape." + name);
                List<Class<?>> params = new ArrayList<>();
                if (tagged) {
                    params.add(int.class);
                }
                for (int i = 0; i < letters.length(); i++) {
                    params.add(slotType(letters.charAt(i)));
                }
                ctor = MethodHandles.publicLookup().findConstructor(c, MethodType.methodType(void.class, params));
            } catch (ReflectiveOperationException e) {
                ctor = null;
            }
        }
        if (ctor == null) {
            return NO_BUILDER;
        }
        int n = letters.length();
        int first = tagged ? 1 : 0;
        MethodHandle[] getters = new MethodHandle[n];
        for (int i = 0; i < n; i++) {
            getters[i] = slotGetter(letters.charAt(i), i);
        }
        // (tag?, s0..sn-1) -> ((tag?, refs, bits, refs, bits, ...)
        MethodHandle h = ctor.asType(ctor.type().changeReturnType(Object.class));
        for (int i = n - 1; i >= 0; i--) {
            h = MethodHandles.collectArguments(h, first + i, getters[i]);
        }
        int[] reorder = new int[first + 2 * n];
        if (tagged) {
            reorder[0] = 0;
        }
        for (int i = 0; i < n; i++) {
            reorder[first + 2 * i] = 1;
            reorder[first + 2 * i + 1] = 2;
        }
        if (!tagged) {
            h = MethodHandles.dropArguments(h, 0, int.class);
            int[] shifted = new int[1 + 2 * n];
            shifted[0] = 0;
            for (int i = 0; i < 2 * n; i++) {
                shifted[1 + i] = reorder[i];
            }
            reorder = shifted;
        }
        return MethodHandles.permuteArguments(h, ROW_BUILD, reorder);
    }

    private static Class<?> slotType(char letter) {
        return switch (letter) {
            case 'J' -> long.class;
            case 'D' -> double.class;
            case 'C' -> int.class;
            default -> Object.class;
        };
    }

    private static final MethodHandle LONG_BITS_TO_DOUBLE;

    static {
        try {
            LONG_BITS_TO_DOUBLE = MethodHandles.publicLookup().findStatic(Double.class, "longBitsToDouble",
                    MethodType.methodType(double.class, long.class));
        } catch (ReflectiveOperationException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    /** {@code (Object[] refs, long[] bits) -> slot i} at its JVM type. */
    private static MethodHandle slotGetter(char letter, int i) {
        if (letter == 'O') {
            MethodHandle g = MethodHandles.insertArguments(MethodHandles.arrayElementGetter(Object[].class), 1, i);
            return MethodHandles.dropArguments(g, 1, long[].class);
        }
        MethodHandle g = MethodHandles.insertArguments(MethodHandles.arrayElementGetter(long[].class), 1, i);
        if (letter == 'D') {
            g = MethodHandles.filterReturnValue(g, LONG_BITS_TO_DOUBLE);
        } else if (letter == 'C') {
            g = MethodHandles.explicitCastArguments(g, MethodType.methodType(int.class, long[].class));
        }
        return MethodHandles.dropArguments(g, 0, Object[].class);
    }

    /** Run-length letters: a letter, then its run length when above 1 (values-and-shapes.md §2). */
    static String rle(String letters) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < letters.length();) {
            int j = i;
            while (j < letters.length() && letters.charAt(j) == letters.charAt(i)) {
                j++;
            }
            sb.append(letters.charAt(i));
            if (j - i > 1) {
                sb.append(j - i);
            }
            i = j;
        }
        return sb.toString();
    }

    // --- Tuples ----------------------------------------------------------------------------------------

    /** The pair {@code (a, b)}. */
    public static Tuple2 tuple2(Object a, Object b) {
        if (StrCheck.MODE != 0) {
            StrCheck.v(a);
            StrCheck.v(b);
        }
        return Families.tuple2(a, b);
    }

    /** The triple {@code (a, b, c)}. */
    public static Tuple3 tuple3(Object a, Object b, Object c) {
        if (StrCheck.MODE != 0) {
            StrCheck.slots(new Object[] {a, b, c});
        }
        return Families.tuple3(a, b, c);
    }

    /** The pair {@code (a, b)} of two Ints. */
    public static Tuple2 tuple2JJ(long a, long b) {
        return new Tuple2JJ(a, b);
    }

    /** The pair {@code (a, b)} of an Int and a Float. */
    public static Tuple2 tuple2JD(long a, double b) {
        return new Tuple2JD(a, b);
    }

    /** The pair {@code (a, b)} of an Int and a boxed value. */
    public static Tuple2 tuple2JO(long a, Object b) {
        return new Tuple2JO(a, b);
    }

    /** The pair {@code (a, b)} of a boxed value and an Int. */
    public static Tuple2 tuple2OJ(Object a, long b) {
        return new Tuple2OJ(a, b);
    }

    /** The pair {@code (a, b)} of a boxed value and a Float. */
    public static Tuple2 tuple2OD(Object a, double b) {
        return new Tuple2OD(a, b);
    }

    /** The pair {@code (a, b)} of a Float and a boxed value. */
    public static Tuple2 tuple2DO(double a, Object b) {
        if (StrCheck.MODE != 0) {
            StrCheck.v(b);
        }
        return new Tuple2DO(a, b);
    }

    /** The pair {@code (a, b)} of a Char (code point) and a boxed value. */
    public static Tuple2 tuple2CO(int a, Object b) {
        if (StrCheck.MODE != 0) {
            StrCheck.v(b);
        }
        return new Tuple2CO(a, b);
    }

    /** The triple {@code (a, b, c)} of an Int and two boxed values. */
    public static Tuple3 tuple3JOO(long a, Object b, Object c) {
        return new Tuple3JOO(a, b, c);
    }

    /** The triple {@code (a, b, c)} of an Int, a boxed value and an Int. */
    public static Tuple3 tuple3JOJ(long a, Object b, long c) {
        return new Tuple3JOJ(a, b, c);
    }

    /** The triple {@code (a, b, c)} of two Ints and a boxed value. */
    public static Tuple3 tuple3JJO(long a, long b, Object c) {
        return new Tuple3JJO(a, b, c);
    }

    /** The triple {@code (a, b, c)} of two boxed values and an Int. */
    public static Tuple3 tuple3OOJ(Object a, Object b, long c) {
        return new Tuple3OOJ(a, b, c);
    }

    /** The triple {@code (a, b, c)} of three Ints. */
    public static Tuple3 tuple3JJJ(long a, long b, long c) {
        return new Tuple3JJJ(a, b, c);
    }

    // --- List cells ------------------------------------------------------------------------------------

    /** The list cell {@code head :: tail} ({@code tail} a Cons or {@link Empty#INSTANCE}). */
    public static Cons cons(Object head, Object tail) {
        if (StrCheck.MODE != 0) {
            StrCheck.v(head);
        }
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

    // --- Chunk views (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md; ListChunk) -----------------
    //
    // The only constructors of the views (JVM_SHAPE_001), through shape.Chunks so that the view classes
    // load only with the first view (no loaded subclass of Cons<x> before: exact checkcasts, no virtual
    // call in an inlined Cons.tail()). The caller hands over the backing: nothing may
    // write it afterwards (the views share it). The run is a[off, end), 0 <= off < end <= a.length, then
    // next (a Cons or Empty). A one-element run is a view that reads exactly as a cell.

    private static void checkRun(int length, int off, int end, Object next) {
        if (off < 0 || off >= end || end > length) {
            throw new IllegalArgumentException("chunk run [" + off + ", " + end + ") of " + length);
        }
        if (!(next instanceof Cons) && next != Empty.INSTANCE) {
            throw new IllegalArgumentException("chunk next is not a list");
        }
    }

    /** The chunk view of the Ints {@code a[off, end)} followed by {@code next}. */
    public static Cons chunkJ(long[] a, int off, int end, Object next) {
        checkRun(a.length, off, end, next);
        return Chunks.chunkJ(a, off, end, next);
    }

    /** The chunk view of the Floats {@code a[off, end)} followed by {@code next}. */
    public static Cons chunkD(double[] a, int off, int end, Object next) {
        checkRun(a.length, off, end, next);
        return Chunks.chunkD(a, off, end, next);
    }

    /** The chunk view of the Chars (code points) {@code a[off, end)} followed by {@code next}. */
    public static Cons chunkC(int[] a, int off, int end, Object next) {
        checkRun(a.length, off, end, next);
        return Chunks.chunkC(a, off, end, next);
    }

    /**
     * The chunk view of the boxed values {@code a[off, end)} followed by {@code next}. No element is an
     * Int, Float or Char box (those go in the typed views, as {@link #cons} puts them in typed cells) or
     * null.
     */
    public static Cons chunkO(Object[] a, int off, int end, Object next) {
        checkRun(a.length, off, end, next);
        for (int i = off; i < end; i++) {
            if (a[i] == null || kindOf(a[i]) != KIND_BOXED) {
                throw new IllegalArgumentException("chunkO element " + i + " is null or an Int, Float or Char box");
            }
        }
        return Chunks.chunkO(a, off, end, next);
    }

    // --- Layout keys -----------------------------------------------------------------------------------

    /**
     * The layout key of a record ({@code R:}) or constructor ({@code C:}) shape, or of a tuple
     * ({@code T2:}, {@code T3:}) or list cell ({@code L:}): the family prefix and one letter per slot,
     * O J D C ({@link #kind} of each slot; values-and-shapes.md §2 "Layout keys"). For tests and diagnostics.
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
     * Registers a program's shape class for a layout (values-and-shapes.md §2 "Registration"): {@code layoutKey} is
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
        MethodHandle typed = typedConstructor(create, h, isRecord, letters);
        Registry old = isRecord ? records : customs;
        Registry next = (old == null ? new Registry(isRecord) : old).with(layoutKey, letters, h, typed);
        if (isRecord) {
            records = next;
        } else {
            customs = next;
        }
    }

    /**
     * The typed constructor of a registered class as a handle of type
     * {@code (<slot types>)Record} / {@code (int, <slot types>)Custom}, for the typed factories: the
     * class's constructor when {@code create} is a direct handle of a class's static method (as every
     * generated registration is), else {@code create} with the slots boxed into its array.
     */
    private static MethodHandle typedConstructor(MethodHandle create, MethodHandle createExact, boolean isRecord,
            String letters) {
        List<Class<?>> params = new ArrayList<>();
        if (!isRecord) {
            params.add(int.class);
        }
        for (int i = 0; i < letters.length(); i++) {
            params.add(switch (letters.charAt(i)) {
                case 'J' -> long.class;
                case 'D' -> double.class;
                case 'C' -> int.class;
                default -> Object.class;
            });
        }
        MethodType typed = MethodType.methodType(isRecord ? Record.class : Custom.class, params);
        try {
            MethodHandleInfo info = MethodHandles.lookup().revealDirect(create);
            if (info.getReferenceKind() == MethodHandleInfo.REF_invokeStatic) {
                MethodHandle ctor = MethodHandles.publicLookup().findConstructor(info.getDeclaringClass(),
                        typed.changeReturnType(void.class));
                return ctor.asType(typed);
            }
        } catch (IllegalArgumentException | ClassCastException | ReflectiveOperationException e) {
            // Not a direct handle, or no such constructor: box through create below.
        }
        MethodHandle collect = isRecord ? createExact.asCollector(Object[].class, letters.length())
                : createExact.asCollector(1, Object[].class, letters.length());
        return collect.asType(typed);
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
        ROW_BUILDERS.clear();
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
        final MethodHandle[] typedHandles; // beside handles: the typed constructors (typedConstructor)
        final Map<String, MethodHandle> wide;
        final Map<String, MethodHandle> all;
        final Map<String, MethodHandle> allTyped;
        /** Whether a layout of at most {@link #SMALL_SLOTS} slots is registered (else the fixed classes serve). */
        final boolean hasSmall;

        Registry(boolean isRecord) {
            this(isRecord, new long[8], new MethodHandle[8], new MethodHandle[8], Map.of(), Map.of(), Map.of(), false);
        }

        private Registry(boolean isRecord, long[] codes, MethodHandle[] handles, MethodHandle[] typedHandles,
                Map<String, MethodHandle> wide, Map<String, MethodHandle> all, Map<String, MethodHandle> allTyped,
                boolean hasSmall) {
            this.isRecord = isRecord;
            this.codes = codes;
            this.handles = handles;
            this.typedHandles = typedHandles;
            this.wide = wide;
            this.all = all;
            this.allTyped = allTyped;
            this.hasSmall = hasSmall;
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

        Registry with(String key, String letters, MethodHandle h, MethodHandle typed) {
            Map<String, MethodHandle> all2 = new HashMap<>(all);
            all2.put(key, h);
            Map<String, MethodHandle> typed2 = new HashMap<>(allTyped);
            typed2.put(key, typed);
            Map<String, MethodHandle> wide2 = new HashMap<>();
            int narrow = 0;
            boolean small = false;
            for (Map.Entry<String, MethodHandle> e : all2.entrySet()) {
                int n = e.getKey().length() - 2;
                if (n > CODE_SLOTS) {
                    wide2.put(e.getKey(), e.getValue());
                } else {
                    narrow++;
                }
                small |= n <= SMALL_SLOTS;
            }
            int cap = 8;
            while (cap < narrow * 2) {
                cap <<= 1;
            }
            long[] codes2 = new long[cap];
            MethodHandle[] handles2 = new MethodHandle[cap];
            MethodHandle[] typedHandles2 = new MethodHandle[cap];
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
                typedHandles2[s] = typed2.get(e.getKey());
            }
            return new Registry(isRecord, codes2, handles2, typedHandles2, Map.copyOf(wide2), Map.copyOf(all2),
                    Map.copyOf(typed2), small);
        }

        /** The typed constructor registered for the layout code {@code c} (at most CODE_SLOTS slots), or null. */
        MethodHandle typed(long c) {
            int mask = codes.length - 1;
            int s = slot(c, mask);
            while (true) {
                long k = codes[s];
                if (k == c) {
                    return typedHandles[s];
                }
                if (k == 0) {
                    return null;
                }
                s = (s + 1) & mask;
            }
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
