package eco.kernel.elm.html;

import eco.kernel.elm.json.JsonValue;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.JsNumber;
import eco.runtime.Rt;

import eco.runtime.Shapes;

/**
 * A read-only view of {@code Json.Value}s for the VirtualDom kernel and the HTML writer, a port of the parts of
 * elm-kernel-cpp/src/json/JsonRead.cpp they use ({@code view} and {@code jsToString}).
 *
 * <p>It reads the JVM forms of a Value that elm/json's kernel builds (eco.kernel.elm.json.JsonValue, the port
 * of runtime/src/allocator/JsonValue.hpp, HEAP_093): null is {@code NullCons.of(100)}; a Bool is
 * {@code Boolean}; a String is the Elm String (Empty for ""); an Int is {@code Custom(0xFFF0, [Long])} or a bare
 * {@code Long}; a Float {@code Custom(0xFFF1, [Double])} or a bare {@code Double}; an array is
 * {@code Custom(0xFFF2 | 0xFFF3, [Object[]])}; an object {@code Custom(0xFFF4, [keys, values])}. The tags are
 * repeated here, not imported, so the VirtualDom kernel does not depend on the Json kernel's classes; only a
 * Json.Auto view ({@code Custom(0xFFF5, [typeId, value])}, eco/experimental) is read through
 * {@link JsonValue#expandView}, which a program reaches only after Json.Auto has loaded that class.
 */
public final class JsonRead {
    private JsonRead() {}

    private static final int K_NULL = 100;
    private static final int K_INT = 0xFFF0;
    private static final int K_FLOAT = 0xFFF1;
    private static final int K_ARRAY = 0xFFF2;
    private static final int K_ARRAY_CHUNKED = 0xFFF3;
    private static final int K_OBJECT = 0xFFF4;
    private static final int K_VIEW = 0xFFF5;

    /** An array nested deeper than this renders as nothing in {@link #jsToString} (JsonRead.hpp:75-76). */
    private static final int MAX_JOIN_DEPTH = 256;

    /** What JavaScript would see in a Value ({@code JsonRead::Kind}); anything unrecognised is NULL. */
    public enum Kind { NULL, BOOL, NUMBER, STRING, ARRAY, OBJECT }

    /** The kind of {@code v} ({@code JsonRead::view}, JsonRead.cpp:69-106). */
    public static Kind kind(Object v) {
        if (v == Empty.INSTANCE || Rt.isStr(v)) {
            return Kind.STRING;
        }
        if (v instanceof Boolean) {
            return Kind.BOOL;
        }
        if (v instanceof Long || v instanceof Double) {
            return Kind.NUMBER;
        }
        if (v instanceof Custom c) {
            return switch (c.tag()) {
                case K_INT, K_FLOAT -> Kind.NUMBER;
                case K_ARRAY, K_ARRAY_CHUNKED -> Kind.ARRAY;
                case K_OBJECT -> Kind.OBJECT;
                // A Json.Auto view is an array or object, as its mapping says (JsonRead.cpp:96-98).
                case K_VIEW -> kind(JsonValue.expandView(v)) == Kind.ARRAY ? Kind.ARRAY : Kind.OBJECT;
                default -> Kind.NULL;
            };
        }
        return Kind.NULL; // null (NullCons 100), builders and anything else
    }

    /** The Bool of a BOOL Value. */
    public static boolean bool(Object v) {
        return v == Boolean.TRUE;
    }

    /** The number of a NUMBER Value; an Int is converted to a double, as JsonRead.cpp:80 does. */
    public static double number(Object v) {
        if (v instanceof Custom c) {
            // A Json number Value: kInt holds an Int, kFloat a Float (read typed: no box).
            return c.kind(0) == Shapes.KIND_INT ? (double) c.getLong(0) : c.getDouble(0);
        }
        return v instanceof Long l ? (double) l.longValue() : ((Double) v).doubleValue();
    }

    /** The text of a STRING Value. */
    public static String string(Object v) {
        return Rt.isStr(v) ? Rt.str(v) : "";

    }

    /**
     * What JavaScript's {@code String(value)} gives for a String or an array, or null for any other value, a
     * number included ({@code JsonRead::jsToString}, JsonRead.cpp:117-130).
     */
    public static String jsToString(Object v) {
        Kind k = kind(v);
        if (k == Kind.STRING) {
            return string(v);
        }
        if (k == Kind.ARRAY) {
            StringBuilder out = new StringBuilder();
            appendJs(v, out, 1);
            return out.toString();
        }
        return null;
    }

    /**
     * Appends {@code v} as {@code Array.prototype.join} renders an element ({@code appendJs}, JsonRead.cpp:28-63).
     * The recursion is bounded by {@link #MAX_JOIN_DEPTH}, not by the input's size.
     */
    private static void appendJs(Object v, StringBuilder out, int depth) {
        switch (kind(v)) {
            case NULL -> { }
            case BOOL -> out.append(bool(v) ? "true" : "false");
            case NUMBER -> out.append(JsNumber.toString(number(v)));
            case STRING -> out.append(string(v));
            case ARRAY -> {
                if (depth > MAX_JOIN_DEPTH) {
                    return;
                }
                Object[] elements = arrayElements(v);
                for (int i = 0; i < elements.length; i++) {
                    if (i > 0) {
                        out.append(',');
                    }
                    appendJs(elements[i], out, depth + 1);
                }
            }
            case OBJECT -> out.append("[object Object]");
        }
    }

    /** The elements of an array Value, or none for a form this reader does not know. */
    private static Object[] arrayElements(Object v) {
        if (v instanceof Custom view && view.tag() == K_VIEW) {
            v = JsonValue.expandView(v); // a Json.Auto view's elements, one level (JsonRead.cpp:28-63 reads its nodes)
        }
        if (v instanceof Custom c && c.arity() > 0 && JsArrays.isArray(c.get(0))) {
            return JsArrays.objects(c.get(0));
        }
        return new Object[0];
    }
}
