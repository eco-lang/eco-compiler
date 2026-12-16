package eco.kernel.elm.json;

import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.NullCons;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.function.BiPredicate;

/**
 * The one representation of an elm/json {@code Json.Value}, a port of runtime/src/allocator/JsonValue.hpp
 * (HEAP_093) onto the JVM's value model (D4). Every producer (Json.Encode's {@code wrap}, the parser, the
 * decoder) builds these forms, and every reader (the decoder interpreter, the writer, {@code ==}) reads them:
 *
 * <ul>
 *   <li>null: {@code NullCons.of(100)}, the null-cons constant of {@code json::kNull} (JsonValue.hpp:47);
 *   <li>true, false: {@code Boolean.TRUE}/{@code FALSE};
 *   <li>a number: {@code Custom(0xFFF0, [Long])} for an integer that fits i64 (not -0), otherwise
 *       {@code Custom(0xFFF1, [Double])} (-0, fractions, the infinities). NaN is never a Value: every
 *       Float-to-Value path gives null ({@code json::makeFloat}, JsonMapping.cpp:27-30);
 *   <li>a string: the Elm String itself (an {@code EStr} or {@code ERope}, or {@code Empty} for ""; a
 *       {@code java.lang.String} literal is still accepted until literals are {@code EStr}s);
 *   <li>an array: {@code Custom(0xFFF2, [Object[]])} ({@code kArray} around the ElmArray of values; the
 *       JVM has no large-object threshold, so there is no {@code kArrayChunked} form);
 *   <li>an object: {@code Custom(0xFFF4, [keys, values])}, each an array form as above, members in
 *       JavaScript's order (array-index keys ascending, then insertion order), each key once;
 *   <li>a typed value (Json.Auto, eco/experimental): {@code Custom(0xFFF5, [Long typeId, value])}, a JSON view
 *       whose JSON is an array or object; read through {@link AutoSupport}, which eco.kernel.experimental.JsonAuto
 *       installs.
 * </ul>
 *
 * <p>Json.Encode's builders are the short-lived cells {@code Custom(0xFFF6, [value, rest])},
 * {@code Custom(0xFFF7, [key, value, rest])} and {@code Custom(0xFFF8 | 0xFFF9, [()])}, newest first, which
 * {@code wrap} finishes ({@link JsonBuild}); they never escape it.
 *
 * <p>The constructor tags are native's reserved tags, so the typed and untyped debug printers show a Value
 * exactly as natively ({@code <internals>} under its type, RuntimeExports.cpp:4480-4560) and structural
 * equality sees the same shapes. Two Values compare as JSON (an Int equals the Float of the same number, an
 * object's members in any order) through {@link #equal}, which {@code eco.runtime.Structural} calls for two
 * Customs with these tags, as elm-kernel/src/core/Utils.cpp:745-749 calls {@code json::equal}.
 */
public final class JsonValue {
    private JsonValue() {}

    /** {@code json::kNull}: the null-cons tag of JSON null. */
    public static final int K_NULL = 100;
    public static final int K_INT = 0xFFF0;
    public static final int K_FLOAT = 0xFFF1;
    public static final int K_ARRAY = 0xFFF2;
    /** Never built on the JVM (no large-object threshold); recognised as an array form for completeness. */
    public static final int K_ARRAY_CHUNKED = 0xFFF3;
    public static final int K_OBJECT = 0xFFF4;
    /** Json.Auto's typed view (eco/system); not built by elm/json. */
    public static final int K_VIEW = 0xFFF5;
    public static final int K_ENC_ARRAY_CELL = 0xFFF6;
    public static final int K_ENC_OBJECT_CELL = 0xFFF7;
    public static final int K_ENC_ARRAY_END = 0xFFF8;
    public static final int K_ENC_OBJECT_END = 0xFFF9;

    /** JSON null. */
    public static final Object NULL = NullCons.of(K_NULL);

    /** The empty JsArray (JVM_REP_005: a zero-length array, not Empty). */
    static final Object[] NO_ELEMENTS = new Object[0];

    static {
        registerEquality();
    }

    /**
     * Installs {@link #equal} as the equality of two Values in {@code eco.runtime.Structural}, when the
     * runtime offers the hook ({@code Structural.setJsonEquality(BiPredicate)}). Until that hook exists
     * two Values compare structurally, which is JSON equality except across Int/Float and member order.
     */
    private static void registerEquality() {
        BiPredicate<Object, Object> eq = JsonValue::equal;
        try {
            Structural.class.getMethod("setJsonEquality", BiPredicate.class).invoke(null, eq);
        } catch (ReflectiveOperationException e) {
            // The runtime predates the hook: nothing to install.
        }
    }

    // --- Json.Auto's views and decoder (eco/experimental) -----------------------------------------------

    /**
     * What elm/json needs from eco/experimental's Json.Auto (eco.kernel.experimental.JsonAuto installs it when its kernel
     * class is first used, before any view or auto decoder exists): the mapping's reading of a JSON view
     * ({@link #K_VIEW}, runtime/src/allocator/JsonMapping.hpp) and the {@code kDecAuto} decoder
     * (elm-kernel/src/json/JsonExports.cpp:1033-1666).
     */
    public interface AutoSupport {
        /** {@code json::expandView}: one level of the view as a plain array or object form of Values. */
        Object expandView(Object view);

        /** {@code writeNodeTree} (JsonWrite.cpp:135-188): the view's text, {@code depth0} levels deep. */
        void writeView(Object view, int indent, int depth0, StringBuilder out);

        /** {@code json::equal} on two Values of which at least one is a view. */
        boolean equal(Object a, Object b);

        /** {@code decodeAuto}: the Json.Auto decoder at the type {@code typeId} on {@code value}, a Result. */
        Object decodeAuto(long typeId, Object value);
    }

    private static volatile AutoSupport autoSupport;

    /** Installs Json.Auto's support (eco.kernel.experimental.JsonAuto). */
    public static void setAutoSupport(AutoSupport support) {
        autoSupport = support;
    }

    /** The installed Json.Auto support, or null when no Json.Auto kernel has run (then no view exists). */
    public static AutoSupport autoSupport() {
        return autoSupport;
    }

    /** {@code json::expandView}: one level of the view {@code v} as a plain form; any other value as itself. */
    public static Object expandView(Object v) {
        AutoSupport s = autoSupport;
        return s != null && classify(v) == Kind.VIEW ? s.expandView(v) : v;
    }

    /** What a Value is ({@code json::Kind}, JsonValue.hpp:59). */
    public enum Kind { NULL, BOOL, INT, FLOAT, STRING, ARRAY, OBJECT, VIEW, BUILDER, OTHER }

    /** Returns whether {@code tag} is one of the Json block's constructor tags ({@code json::isJsonCtor}). */
    public static boolean isJsonCtor(int tag) {
        return tag >= K_INT && tag <= K_ENC_OBJECT_END;
    }

    /**
     * {@code json::classify} (JsonValue.hpp:64-101): Empty is the String ""; a boxed Int or Float (a value
     * that reached a reader without {@code wrap}) is a number; a Char box and anything unknown are Other.
     */
    public static Kind classify(Object v) {
        if (v == null) {
            return Kind.OTHER;
        }
        if (v == Empty.INSTANCE || Rt.isStr(v)) {
            return Kind.STRING;

        }
        if (v instanceof Boolean) {
            return Kind.BOOL;
        }
        if (v instanceof NullCons n) {
            return n.tag == K_NULL ? Kind.NULL : Kind.OTHER;
        }
        if (v instanceof Custom c) {
            return switch (c.tag()) {
                case K_INT -> Kind.INT;
                case K_FLOAT -> Kind.FLOAT;
                case K_ARRAY, K_ARRAY_CHUNKED -> Kind.ARRAY;
                case K_OBJECT -> Kind.OBJECT;
                case K_VIEW -> Kind.VIEW;
                case K_ENC_ARRAY_CELL, K_ENC_OBJECT_CELL, K_ENC_ARRAY_END, K_ENC_OBJECT_END -> Kind.BUILDER;
                default -> Kind.OTHER;
            };
        }
        if (v instanceof Long) {
            return Kind.INT;
        }
        if (v instanceof Double) {
            return Kind.FLOAT;
        }
        return Kind.OTHER;
    }

    // --- Construction (JsonMapping.cpp:25-81) ---------------------------------------------------------

    /** {@code json::makeInt}: an Int Value. */
    public static Object makeInt(long v) {
        return Shapes.customJ(K_INT, v);
    }

    /** {@code json::makeFloat}: a Float Value, or null for NaN, which JSON cannot hold. */
    public static Object makeFloat(double v) {
        if (Double.isNaN(v)) {
            return NULL;
        }
        return Shapes.customD(K_FLOAT, v);
    }

    /** The array form of {@code elements} ({@code buildArrayForm}); the array is kept. */
    public static Object arrayForm(Object[] elements) {
        return Shapes.custom(K_ARRAY, new Object[] {elements});
    }

    /** The object form of the members {@code keys[i]: values[i]}, already in JavaScript's order. */
    public static Object objectForm(Object[] keys, Object[] values) {
        return Shapes.custom(K_OBJECT, arrayForm(keys), arrayForm(values));
    }

    // --- Reading --------------------------------------------------------------------------------------

    /** The Int of an Int Value ({@code json::intOf}): a {@code kInt} Custom or a boxed Int. */
    public static long intOf(Object v) {
        return v instanceof Custom c ? c.getLong(0) : (Long) v;
    }

    /** The Float of a Float Value ({@code json::floatOf}). */
    public static double floatOf(Object v) {
        return v instanceof Custom c ? c.getDouble(0) : (Double) v;
    }

    /** The elements of an array form. */
    public static Object[] elements(Object arrayForm) {
        return JsArrays.objects(((Custom) arrayForm).get(0));
    }

    /** The keys of an object form, in member order. */
    public static Object[] keys(Object object) {
        return elements(((Custom) object).get(0));
    }

    /** The values of an object form, in member order. */
    public static Object[] values(Object object) {
        return elements(((Custom) object).get(1));
    }

    /**
     * {@code json::floatIsInt} (JsonValue.hpp:146-152): whether {@code d} is integral, within i64
     * (-2^63 <= d < 2^63) and not -0. NaN fails the range test.
     */
    public static boolean floatIsInt(double d) {
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) {
            return false;
        }
        if (Math.floor(d) != d && Math.ceil(d) != d) {
            return false;
        }
        return !(d == 0.0 && Double.doubleToRawLongBits(d) != 0L);
    }

    /**
     * {@code json::numbersEqual} (JsonValue.hpp:306-315): an Int and a Float compared exactly, -0 equal
     * to 0, an infinity equal to itself.
     */
    static boolean numbersEqual(Object a, Object b) {
        boolean ai = classify(a) == Kind.INT;
        boolean bi = classify(b) == Kind.INT;
        if (ai && bi) {
            return intOf(a) == intOf(b);
        }
        if (!ai && !bi) {
            return floatOf(a) == floatOf(b);
        }
        double f = ai ? floatOf(b) : floatOf(a);
        long i = ai ? intOf(a) : intOf(b);
        if (f == 0.0) {
            return i == 0;
        }
        return floatIsInt(f) && (long) f == i;
    }

    // --- Equality (JsonMapping.cpp:552-623) -------------------------------------------------------------

    /**
     * {@code ==} on two Values, JSON's instance equality ({@code json::equal}): numbers mathematically,
     * strings by units, arrays element by element, objects as sets of members; a value that is no Value
     * form (a user value passed through {@code Json.wrap}) by elm/core's structural equality. Iterative.
     */
    public static boolean equal(Object a, Object b) {
        ArrayDeque<Object[]> todo = new ArrayDeque<>();
        todo.push(new Object[] {a, b});
        while (!todo.isEmpty()) {
            Object[] pair = todo.pop();
            Object x = pair[0];
            Object y = pair[1];
            if (x == y) {
                continue;
            }
            Kind kx = classify(x);
            Kind ky = classify(y);
            if ((kx == Kind.VIEW || ky == Kind.VIEW) && autoSupport != null) {
                // A Json.Auto view: compared through the mapping's nodes (JsonMapping.cpp:552-623).
                if (!autoSupport.equal(x, y)) {
                    return false;
                }
                continue;
            }
            boolean numX = kx == Kind.INT || kx == Kind.FLOAT;
            boolean numY = ky == Kind.INT || ky == Kind.FLOAT;
            if (numX && numY) {
                if (!numbersEqual(x, y)) {
                    return false;
                }
                continue;
            }
            if (kx == Kind.OTHER || ky == Kind.OTHER) {
                if (kx != ky || !Structural.equal(x, y)) {
                    return false;
                }
                continue;
            }
            if (kx != ky) {
                return false;
            }
            switch (kx) {
                case NULL -> {
                    // equal
                }
                case BOOL -> {
                    if (x != y) {
                        return false;
                    }
                }
                case STRING -> {
                    if (!strEq(x, y)) {
                        return false;
                    }
                }
                case ARRAY -> {
                    Object[] ex = elements(x);
                    Object[] ey = elements(y);
                    if (ex.length != ey.length) {
                        return false;
                    }
                    for (int i = ex.length - 1; i >= 0; i--) {
                        todo.push(new Object[] {ex[i], ey[i]});
                    }
                }
                case OBJECT -> {
                    if (!objectMembers(x, y, todo)) {
                        return false;
                    }
                }
                default -> {
                    return false;
                }
            }
        }
        return true;
    }

    /** Pairs the members of two objects by key (in order when the keys agree, else sorted); false if the key sets differ. */
    private static boolean objectMembers(Object x, Object y, ArrayDeque<Object[]> todo) {
        Object[] kx = keys(x);
        Object[] vx = values(x);
        Object[] ky = keys(y);
        Object[] vy = values(y);
        int n = kx.length;
        if (n != ky.length) {
            return false;
        }
        int same = 0;
        while (same < n && strEq(kx[same], ky[same])) {
            same++;
        }
        if (same == n) {
            for (int i = 0; i < n; i++) {
                todo.push(new Object[] {vx[i], vy[i]});
            }
            return true;
        }
        Integer[] ox = new Integer[n];
        Integer[] oy = new Integer[n];
        for (int i = 0; i < n; i++) {
            ox[i] = i;
            oy[i] = i;
        }
        Arrays.sort(ox, (p, q) -> strCmp(kx[p], kx[q]));
        Arrays.sort(oy, (p, q) -> strCmp(ky[p], ky[q]));
        for (int i = 0; i < n; i++) {
            if (!strEq(kx[ox[i]], ky[oy[i]])) {
                return false;
            }
            todo.push(new Object[] {vx[ox[i]], vy[oy[i]]});
        }
        return true;
    }

    /** Equality of two String values by units, whatever their forms ({@link EStrs#equal}). */
    static boolean strEq(Object x, Object y) {
        return x == y || EStrs.equal(Rt.estr(x), Rt.estr(y));
    }

    /** Ordering of two String values by unsigned units ({@link EStrs#compare}), as {@code String.compareTo}. */
    static int strCmp(Object x, Object y) {
        return EStrs.compare(Rt.estr(x), Rt.estr(y));
    }
}
