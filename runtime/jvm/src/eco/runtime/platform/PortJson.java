package eco.runtime.platform;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.ListCursor;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.TypeTable;
import java.math.BigDecimal;
import java.math.MathContext;
import java.math.RoundingMode;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * JSON conversion of port payloads driven by the program's type table: a port of the test JSON
 * driver test/support/EcoJsonDriver.hpp ({@code ecojson::toJson} / {@code fromJson}), which the E2E
 * echo bounce uses when the two ports' types differ (elm-bugs/CoreIssue1043), with its rules and
 * refusal texts byte for byte:
 *
 * <pre>
 *   Int           an integer, or an integral number within the i64 range ("an INT")
 *   Float         any number ("a FLOAT")
 *   Bool, String  themselves ("a BOOL", "a STRING")
 *   ()            null (as the whole of the flags, anything)
 *   Maybe         null is Nothing, anything else Just
 *   List          an array ("a LIST")
 *   tuple         an array of at least its arity ("an ARRAY", "a LONGER array. Need index ...")
 *   record        an object with every field, others ignored ("an OBJECT with a field named `f`")
 *   Json.Value    any JSON (through the {@link JsonBridge} the elm/json kernel installs)
 *   Char          a string of one character
 *   custom type   {"$": "Ctor", "a": [arguments]}
 *   Dict, Set, Array   rendered by toJson; refused by fromJson on the JVM (not yet supported)
 *   Bytes         refused: JSON cannot carry Bytes
 * </pre>
 *
 * The type kinds follow {@code embedapi::typeKind} (runtime/src/embed/EcoValue.cpp:299-325), the
 * printed types {@code tg::appendTypeName} (runtime/src/allocator/TypeGraph.cpp:519-605).
 */
public final class PortJson {
    private PortJson() {}

    /** A JSON value that does not decode as the port's type; the message is the whole refusal text. */
    public static final class DecodeError extends Exception {
        private static final long serialVersionUID = 1L;

        public DecodeError(String message) {
            super(message);
        }
    }

    /**
     * How Json.Encode.Value crosses (owned by the elm/json kernel, which installs it with
     * {@link #setJsonBridge}): its compact JSON text, and the value a JSON text decodes to.
     */
    public interface JsonBridge {
        /** The compact JSON text of the Json.Value {@code value}. */
        String encode(Object value);

        /** The Json.Value of the JSON text {@code json} (well-formed, as this class wrote it). */
        Object decode(String json);
    }

    private static volatile JsonBridge jsonBridge;
    private static volatile boolean jsonLoadTried;

    /**
     * The installed bridge, first initialising {@code eco.kernel.elm.Json} (whose static initialiser
     * installs it) if nothing has yet: a port program may send or receive a Json.Value before it has
     * run any Json kernel. Null if elm/json is not on the classpath.
     */
    static JsonBridge bridge() {
        JsonBridge b = jsonBridge;
        if (b == null && !jsonLoadTried) {
            jsonLoadTried = true;
            try {
                Class.forName("eco.kernel.elm.Json", true, PortJson.class.getClassLoader());
            } catch (ClassNotFoundException e) {
                // elm/json not linked: Json.Value payloads stay unavailable
            }
            b = jsonBridge;
        }
        return b;
    }

    /** Whether {@code typeId} is Json.Encode.Value (builtin 5). */
    public static boolean isJsonValue(long typeId) {
        TypeTable t = TypeTable.current();
        return t != null && kind(t, (int) typeId) == K_JSON;
    }

    /** Installs the Json.Value bridge (the elm/json kernel, once, at class initialisation). */
    public static void setJsonBridge(JsonBridge bridge) {
        jsonBridge = bridge;
    }

    // eco_embed.h ECO_* kinds (only what is used here)
    static final int K_NONE = 0;
    static final int K_INT = 1;
    static final int K_FLOAT = 2;
    static final int K_CHAR = 3;
    static final int K_BOOL = 4;
    static final int K_STRING = 5;
    static final int K_UNIT = 6;
    static final int K_LIST = 7;
    static final int K_TUPLE = 8;
    static final int K_RECORD = 9;
    static final int K_CUSTOM = 10;
    static final int K_MAYBE = 11;
    static final int K_DICT = 12;
    static final int K_SET = 13;
    static final int K_ARRAY = 14;
    static final int K_JSON = 15;
    static final int K_DYNAMIC = 16;
    static final int K_BYTES = 17;
    static final int K_OPAQUE = 18;

    // EcoBuiltin values beyond TypeTable's constants (TypeInfo.hpp:97-109)
    static final int BUILTIN_JSON = 5;
    static final int BUILTIN_DYNAMIC = 6;
    static final int BUILTIN_WITNESS = 7;
    static final int BUILTIN_TYPE = 8;
    static final int BUILTIN_BYTES = 9;

    // --- The type table ----------------------------------------------------------------------------

    private static TypeTable tt() {
        TypeTable t = TypeTable.current();
        if (t == null) {
            throw new IllegalStateException("PortJson: the program registered no type table");
        }
        return t;
    }

    private static String typeName(TypeTable t, int id) {
        return t.typeName(id);
    }

    private static int typeArgCount(TypeTable t, int id) {
        if (!t.valid(id)) {
            return 0;
        }
        int k = t.kind(id);
        if (k == TypeTable.KIND_LIST) {
            return 1;
        }
        if (k == TypeTable.KIND_TUPLE) {
            return t.tupleArity(id);
        }
        return t.typeArgCount(id);
    }

    private static int typeArg(TypeTable t, int id, int i) {
        int k = t.kind(id);
        if (k == TypeTable.KIND_LIST) {
            return t.listElem(id);
        }
        if (k == TypeTable.KIND_TUPLE) {
            return t.fieldType(t.tupleFirstField(id) + i);
        }
        return t.typeArg(id, i);
    }

    /** {@code recordSlotInNameOrder}: the slot of the record's {@code k}-th field in name order. */
    private static int slotInNameOrder(TypeTable t, int id, int k) {
        return t.recordSlotInNameOrder(id, k);
    }

    /** {@code embedapi::typeKind}. */
    static int kind(TypeTable t, int id) {
        if (!t.valid(id)) {
            return K_NONE;
        }
        switch (t.kind(id)) {
            case TypeTable.KIND_PRIMITIVE -> {
                return switch (t.primKind(id)) {
                    case TypeTable.PRIM_INT -> K_INT;
                    case TypeTable.PRIM_FLOAT -> K_FLOAT;
                    case TypeTable.PRIM_CHAR -> K_CHAR;
                    case TypeTable.PRIM_BOOL -> K_BOOL;
                    case TypeTable.PRIM_STRING -> K_STRING;
                    case TypeTable.PRIM_UNIT -> K_UNIT;
                    default -> K_OPAQUE;
                };
            }
            case TypeTable.KIND_LIST -> {
                return K_LIST;
            }
            case TypeTable.KIND_TUPLE -> {
                return K_TUPLE;
            }
            case TypeTable.KIND_RECORD -> {
                return K_RECORD;
            }
            case TypeTable.KIND_FUNCTION, TypeTable.KIND_POLYMORPHIC -> {
                return K_OPAQUE;
            }
            default -> {
                // the custom kinds, below
            }
        }
        switch (t.builtinOf(id)) {
            case TypeTable.BUILTIN_MAYBE -> {
                return K_MAYBE;
            }
            case TypeTable.BUILTIN_DICT -> {
                return K_DICT;
            }
            case TypeTable.BUILTIN_SET -> {
                return K_SET;
            }
            case TypeTable.BUILTIN_ARRAY -> {
                return K_ARRAY;
            }
            case BUILTIN_JSON -> {
                return K_JSON;
            }
            case BUILTIN_DYNAMIC -> {
                return K_DYNAMIC;
            }
            case BUILTIN_BYTES -> {
                return K_BYTES;
            }
            case BUILTIN_WITNESS, BUILTIN_TYPE -> {
                return K_OPAQUE;
            }
            default -> {
                // a plain custom type
            }
        }
        return t.ctorCount(id) == 0 ? K_OPAQUE : K_CUSTOM;
    }

    /** The printed type {@code typeId} ({@code embedapi::typePrint}; "a value" when unknown, as PortRuntime's {@code typeText}). */
    public static String typeText(long typeId) {
        TypeTable t = TypeTable.current();
        if (t == null || !t.valid((int) typeId)) {
            return "a value";
        }
        StringBuilder sb = new StringBuilder();
        appendTypeName(t, (int) typeId, sb, false, 0);
        return sb.length() == 0 ? "a value" : sb.toString();
    }

    /** {@code tg::appendTypeName} (TypeGraph.cpp:519-605). */
    static void appendTypeName(TypeTable t, int id, StringBuilder out, boolean nested, int depth) {
        if (depth > 32) {
            out.append("...");
            return;
        }
        if (!t.valid(id)) {
            out.append('a');
            return;
        }
        switch (t.kind(id)) {
            case TypeTable.KIND_PRIMITIVE -> out.append(switch (t.primKind(id)) {
                case TypeTable.PRIM_INT -> "Int";
                case TypeTable.PRIM_FLOAT -> "Float";
                case TypeTable.PRIM_CHAR -> "Char";
                case TypeTable.PRIM_BOOL -> "Bool";
                case TypeTable.PRIM_STRING -> "String";
                case TypeTable.PRIM_UNIT -> "()";
                default -> "";
            });
            case TypeTable.KIND_POLYMORPHIC -> out.append('a');
            case TypeTable.KIND_LIST -> {
                if (nested) {
                    out.append('(');
                }
                out.append("List ");
                appendTypeName(t, t.listElem(id), out, true, depth + 1);
                if (nested) {
                    out.append(')');
                }
            }
            case TypeTable.KIND_TUPLE -> {
                out.append("( ");
                for (int i = 0; i < t.tupleArity(id); i++) {
                    if (i > 0) {
                        out.append(", ");
                    }
                    appendTypeName(t, t.fieldType(t.tupleFirstField(id) + i), out, false, depth + 1);
                }
                out.append(" )");
            }
            case TypeTable.KIND_RECORD -> {
                int n = t.recordFieldCount(id);
                if (n == 0) {
                    out.append("{}");
                    return;
                }
                out.append("{ ");
                for (int k = 0; k < n; k++) {
                    if (k > 0) {
                        out.append(", ");
                    }
                    int slot = slotInNameOrder(t, id, k);
                    String name = t.fieldName(t.recordFirstField(id) + slot);
                    out.append(name != null ? name : "?").append(" : ");
                    appendTypeName(t, t.fieldType(t.recordFirstField(id) + slot), out, false, depth + 1);
                }
                out.append(" }");
            }
            case TypeTable.KIND_FUNCTION -> out.append("<function>");
            default -> {
                String n = typeName(t, id);
                int nargs = typeArgCount(t, id);
                boolean parens = nested && nargs > 0;
                if (parens) {
                    out.append('(');
                }
                out.append(n != null ? n : "<unknown>");
                for (int i = 0; i < nargs; i++) {
                    out.append(' ');
                    appendTypeName(t, typeArg(t, id, i), out, true, depth + 1);
                }
                if (parens) {
                    out.append(')');
                }
            }
        }
    }

    // --- Value to JSON -----------------------------------------------------------------------------

    /** The compact JSON a JavaScript host would receive for {@code value} of type {@code typeId} ({@code ecojson::toJson}). */
    public static String toJson(Object value, long typeId) {
        StringBuilder out = new StringBuilder();
        toJson(tt(), value, (int) typeId, out);
        return out.toString();
    }

    /** Slot {@code i} of a shape as JSON, an Int, Float or Char read raw by its kind (no box). */
    private static void slotToJson(TypeTable t, Shape s, int i, int type, StringBuilder out) {
        switch (s.kind(i)) {
            case Shapes.KIND_INT -> out.append(s.getLong(i));
            case Shapes.KIND_FLOAT -> out.append(number(s.getDouble(i)));
            case Shapes.KIND_CHAR -> quote(new String(Character.toChars(s.getChar(i))), out);
            default -> toJson(t, s.get(i), type, out);
        }
    }

    private static void toJson(TypeTable t, Object v, int type, StringBuilder out) {
        switch (kind(t, type)) {
            case K_INT -> out.append(((Long) v).longValue());
            case K_FLOAT -> out.append(number(((Double) v).doubleValue()));
            case K_CHAR -> quote(new String(Character.toChars(((ElmChar) v).code)), out);
            case K_BOOL -> out.append(((Boolean) v) ? "true" : "false");
            case K_UNIT -> out.append("null");
            case K_STRING -> quote(units(v), out);
            case K_MAYBE -> {
                if (v instanceof Custom c && c.arity() == 1) {
                    slotToJson(t, c, 0, ctorArgType(t, type, c.tag(), 0), out);
                } else {
                    out.append("null");
                }
            }
            case K_LIST -> {
                out.append('[');
                int elem = t.listElem(type);
                boolean first = true;
                // A ListCursor walks cells and chunk runs alike (JVM phase 6 K7): no view per element.
                for (ListCursor c = new ListCursor(v); c.more(); c.advance()) {
                    if (!first) {
                        out.append(',');
                    }
                    first = false;
                    switch (c.headKind()) {
                        case Shapes.KIND_INT -> out.append(c.headLong());
                        case Shapes.KIND_FLOAT -> out.append(number(c.headDouble()));
                        case Shapes.KIND_CHAR -> quote(new String(Character.toChars(c.headChar())), out);
                        default -> toJson(t, c.head(), elem, out);
                    }
                }
                out.append(']');
            }
            case K_ARRAY, K_SET, K_DICT -> containerToJson(t, v, type, out);
            case K_TUPLE -> {
                Shape items = v instanceof Shape sh && (v instanceof Tuple2 || v instanceof Tuple3) ? sh : null;
                int n = items == null ? 0 : items.arity();
                out.append('[');
                for (int i = 0; i < n; i++) {
                    if (i > 0) {
                        out.append(',');
                    }
                    slotToJson(t, items, i, t.fieldType(t.tupleFirstField(type) + i), out);
                }
                out.append(']');
            }
            case K_RECORD -> {
                Record f = v instanceof Record r ? r : null;
                int fn = f == null ? 0 : f.arity();
                out.append('{');
                int n = t.recordFieldCount(type);
                for (int k = 0; k < n; k++) {
                    if (k > 0) {
                        out.append(',');
                    }
                    int slot = slotInNameOrder(t, type, k);
                    int fi = t.recordFirstField(type) + slot;
                    String name = t.fieldName(fi);
                    quote(name == null ? "" : name, out);
                    out.append(':');
                    if (slot < fn) {
                        slotToJson(t, f, slot, t.fieldType(fi), out);
                    } else {
                        toJson(t, Empty.INSTANCE, t.fieldType(fi), out);
                    }
                }
                out.append('}');
            }
            case K_CUSTOM -> {
                int tag = v instanceof Custom c ? c.tag() : v instanceof NullCons nc ? nc.tag : firstNullaryTag(t, type);
                int ci = t.findCtor(type, tag);
                out.append("{\"$\":");
                String cname = ci >= 0 ? t.ctorName(ci) : null;
                quote(cname == null ? "" : cname, out);
                if (v instanceof Custom c && c.arity() > 0) {
                    out.append(",\"a\":[");
                    for (int i = 0; i < c.arity(); i++) {
                        if (i > 0) {
                            out.append(',');
                        }
                        slotToJson(t, c, i, ci >= 0 ? t.fieldType(t.ctorFirstField(ci) + i) : -1, out);
                    }
                    out.append(']');
                }
                out.append('}');
            }
            case K_JSON -> {
                JsonBridge b = bridge();
                out.append(b == null ? "null" : b.encode(v));
            }
            default -> out.append("null");
        }
    }

    private static int firstNullaryTag(TypeTable t, int type) {
        int first = t.firstCtor(type);
        for (int i = 0; i < t.ctorCount(type); i++) {
            if (t.ctorFieldCount(first + i) == 0) {
                return t.ctorTag(first + i);
            }
        }
        return 0;
    }

    private static int ctorArgType(TypeTable t, int type, int tag, int i) {
        int ci = t.findCtor(type, tag);
        return ci < 0 ? -1 : t.fieldType(t.ctorFirstField(ci) + i);
    }

    /** Dict as [[k,v],...], Set and Array as [...], in key / index order (the iterators of eco_iter_next). */
    private static void containerToJson(TypeTable t, Object v, int type, StringBuilder out) {
        int k = kind(t, type);
        out.append('[');
        boolean[] first = {true};
        if (k == K_ARRAY) {
            if (v instanceof Custom c && c.arity() == 4) {
                int ci = t.findCtor(type, c.tag());
                int elem = -1;
                if (ci >= 0) {
                    int tail = t.fieldType(t.ctorFirstField(ci) + 3);
                    if (t.valid(tail) && t.ctorCount(tail) == 1) {
                        elem = t.fieldType(t.ctorFirstField(t.firstCtor(tail)));
                    }
                }
                List<Object> elems = new ArrayList<>();
                if (JsArrays.isArray(c.get(2)) && JsArrays.kind(c.get(2)) == 0) {
                    collectArrayTree(JsArrays.objects(c.get(2)), elems);
                }
                if (JsArrays.isArray(c.get(3))) {
                    addLeaf(c.get(3), elems);
                }
                for (Object e : elems) {
                    comma(first, out);
                    toJson(t, e, elem, out);
                }
            }
        } else {
            Object dict = v;
            int dictType = type;
            if (k == K_SET) {
                int ci = v instanceof Custom c ? t.findCtor(type, c.tag()) : -1;
                if (ci < 0) {
                    out.append(']');
                    return;
                }
                dict = ((Custom) v).get(0);
                dictType = t.fieldType(t.ctorFirstField(ci));
            }
            dictToJson(t, dict, dictType, k == K_DICT, first, out, 0);
        }
        out.append(']');
    }

    /** Depth-first over a JsArray of SubTree (tag 0) / Leaf (tag 1) nodes, left to right, without recursion. */
    private static void collectArrayTree(Object[] root, List<Object> elems) {
        ArrayDeque<Object[]> stack = new ArrayDeque<>();
        ArrayDeque<int[]> pos = new ArrayDeque<>();
        stack.push(root);
        pos.push(new int[] {0});
        while (!stack.isEmpty()) {
            Object[] arr = stack.peek();
            int[] p = pos.peek();
            if (p[0] >= arr.length) {
                stack.pop();
                pos.pop();
                continue;
            }
            Object n = arr[p[0]++];
            if (n instanceof Custom node && node.arity() == 1 && JsArrays.isArray(node.get(0))) {
                Object inner = node.get(0);
                if (node.tag() != 0) {
                    addLeaf(inner, elems);
                } else if (JsArrays.kind(inner) == 0) {
                    stack.push(JsArrays.objects(inner));
                    pos.push(new int[] {0});
                }
            }
        }
    }

    /** Appends the elements of the JsArray {@code leaf} (a leaf or the tail), boxed, in order. */
    private static void addLeaf(Object leaf, List<Object> elems) {
        for (int i = 0, n = JsArrays.length(leaf); i < n; i++) {
            elems.add(JsArrays.get(leaf, i));
        }
    }

    /** In-order over an RBNode_elm_builtin tree (recursion bounded by the tree's height, O(log n)). */
    private static void dictToJson(TypeTable t, Object node, int dictType, boolean pairs, boolean[] first,
            StringBuilder out, int depth) {
        if (!(node instanceof Custom c) || c.arity() != 5 || depth > 128) {
            return;
        }
        int ci = t.findCtor(dictType, c.tag());
        if (ci < 0) {
            return;
        }
        int ff = t.ctorFirstField(ci);
        dictToJson(t, c.get(3), t.fieldType(ff + 3), pairs, first, out, depth + 1);
        comma(first, out);
        if (pairs) {
            out.append('[');
            toJson(t, c.get(1), t.fieldType(ff + 1), out);
            out.append(',');
            toJson(t, c.get(2), t.fieldType(ff + 2), out);
            out.append(']');
        } else {
            toJson(t, c.get(1), t.fieldType(ff + 1), out);
        }
        dictToJson(t, c.get(4), t.fieldType(ff + 4), pairs, first, out, depth + 1);
    }

    private static void comma(boolean[] first, StringBuilder out) {
        if (!first[0]) {
            out.append(',');
        }
        first[0] = false;
    }

    // --- JSON text ---------------------------------------------------------------------------------

    /** {@code ecojson::quote}: a JSON string literal; non-ASCII as itself, lone surrogates and controls as \\u escapes. */
    public static void quote(CharSequence s, StringBuilder out) {
        out.append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '"') {
                out.append("\\\"");
            } else if (c == '\\') {
                out.append("\\\\");
            } else if (c == '\n') {
                out.append("\\n");
            } else if (c == '\r') {
                out.append("\\r");
            } else if (c == '\t') {
                out.append("\\t");
            } else if (c < 0x20) {
                out.append(String.format("\\u%04x", (int) c));
            } else if (Character.isHighSurrogate(c) && i + 1 < s.length() && Character.isLowSurrogate(s.charAt(i + 1))) {
                out.append(c).append(s.charAt(i + 1));
                i++;
            } else if (Character.isSurrogate(c)) {
                out.append(String.format("\\u%04x", (int) c));
            } else {
                out.append(c);
            }
        }
        out.append('"');
    }

    /**
     * The units of the Elm String {@code v} for {@link #quote}, read in place (an {@code EStr} is a
     * {@code CharSequence}; a rope is read through its cached flat copy), with no Java String made.
     */
    private static CharSequence units(Object v) {
        Object s = Rt.estr(v);
        return s == Empty.INSTANCE ? "" : EStrs.flat(s);
    }

    /** {@code ecojson::number}: the shortest {@code %.<p>g} (p = 1..17) that reads back as {@code d}; null for NaN and infinities. */
    public static String number(double d) {
        if (!Double.isFinite(d)) {
            return "null";
        }
        for (int p = 1; p <= 17; p++) {
            String s = formatG(d, p);
            if (Double.parseDouble(s) == d) {
                return s;
            }
        }
        return formatG(d, 17);
    }

    /** C's {@code %.<p>g} for a finite {@code d}. */
    static String formatG(double d, int p) {
        if (d == 0) {
            return (1 / d < 0) ? "-0" : "0";
        }
        BigDecimal bd = new BigDecimal(d).round(new MathContext(p, RoundingMode.HALF_EVEN));
        int exp = bd.precision() - bd.scale() - 1;
        if (exp < -4 || exp >= p) {
            String m = stripZeros(bd.movePointLeft(exp).abs().toPlainString());
            return (bd.signum() < 0 ? "-" : "") + m + "e" + (exp < 0 ? "-" : "+")
                    + (Math.abs(exp) < 10 ? "0" : "") + Math.abs(exp);
        }
        return stripZeros(bd.toPlainString());
    }

    private static String stripZeros(String s) {
        if (s.indexOf('.') < 0) {
            return s;
        }
        int end = s.length();
        while (s.charAt(end - 1) == '0') {
            end--;
        }
        if (s.charAt(end - 1) == '.') {
            end--;
        }
        return s.substring(0, end);
    }

    /** A JSON object node: its members in order. Other nodes: JNULL, Boolean, Long, Double, String, List. */
    private record Members(List<Map.Entry<String, Object>> entries) {}

    private static final Object JNULL = new Object();

    /** {@code ecojson::Parser}. */
    private static final class Parser {
        private final String s;
        private int p;
        private String err;

        Parser(String s) {
            this.s = s;
        }

        Object parse(String[] errOut) {
            Object v = value();
            ws();
            if (v != null && p != s.length()) {
                fail("Unexpected token after the end of the value");
                v = null;
            }
            if (v == null) {
                errOut[0] = err == null ? "Unexpected end of JSON input" : err;
            }
            return v;
        }

        private void fail(String m) {
            if (err == null) {
                err = m;
            }
        }

        private void ws() {
            while (p < s.length() && " \n\r\t".indexOf(s.charAt(p)) >= 0) {
                p++;
            }
        }

        private boolean lit(String w) {
            if (s.startsWith(w, p)) {
                p += w.length();
                return true;
            }
            return false;
        }

        private String str() {
            StringBuilder out = new StringBuilder();
            p++;
            while (p < s.length() && s.charAt(p) != '"') {
                char c = s.charAt(p);
                if (c == '\\') {
                    p++;
                    if (p >= s.length()) {
                        return null;
                    }
                    char e = s.charAt(p++);
                    switch (e) {
                        case '"' -> out.append('"');
                        case '\\' -> out.append('\\');
                        case '/' -> out.append('/');
                        case 'b' -> out.append('\b');
                        case 'f' -> out.append('\f');
                        case 'n' -> out.append('\n');
                        case 'r' -> out.append('\r');
                        case 't' -> out.append('\t');
                        case 'u' -> {
                            if (p + 4 > s.length()) {
                                return null;
                            }
                            try {
                                out.append((char) Integer.parseInt(s.substring(p, p + 4), 16));
                            } catch (NumberFormatException ex) {
                                return null;
                            }
                            p += 4;
                        }
                        default -> {
                            return null;
                        }
                    }
                    continue;
                }
                out.append(c);
                p++;
            }
            if (p >= s.length()) {
                return null;
            }
            p++;
            return out.toString();
        }

        private Object value() {
            ws();
            if (p >= s.length()) {
                return null;
            }
            char c = s.charAt(p);
            if (c == '{') {
                p++;
                List<Map.Entry<String, Object>> members = new ArrayList<>();
                ws();
                if (p < s.length() && s.charAt(p) == '}') {
                    p++;
                    return new Members(members);
                }
                while (true) {
                    ws();
                    if (p >= s.length() || s.charAt(p) != '"') {
                        fail("Expected a property name");
                        return null;
                    }
                    String k = str();
                    if (k == null) {
                        fail("Bad string");
                        return null;
                    }
                    ws();
                    if (p >= s.length() || s.charAt(p++) != ':') {
                        fail("Expected ':'");
                        return null;
                    }
                    Object v = value();
                    if (v == null) {
                        return null;
                    }
                    members.add(Map.entry(k, v));
                    ws();
                    if (p < s.length() && s.charAt(p) == ',') {
                        p++;
                        continue;
                    }
                    if (p < s.length() && s.charAt(p) == '}') {
                        p++;
                        return new Members(members);
                    }
                    fail("Expected ',' or '}'");
                    return null;
                }
            }
            if (c == '[') {
                p++;
                List<Object> arr = new ArrayList<>();
                ws();
                if (p < s.length() && s.charAt(p) == ']') {
                    p++;
                    return arr;
                }
                while (true) {
                    Object v = value();
                    if (v == null) {
                        return null;
                    }
                    arr.add(v);
                    ws();
                    if (p < s.length() && s.charAt(p) == ',') {
                        p++;
                        continue;
                    }
                    if (p < s.length() && s.charAt(p) == ']') {
                        p++;
                        return arr;
                    }
                    fail("Expected ',' or ']'");
                    return null;
                }
            }
            if (c == '"') {
                String str = str();
                if (str == null) {
                    fail("Bad string");
                }
                return str;
            }
            if (lit("true")) {
                return Boolean.TRUE;
            }
            if (lit("false")) {
                return Boolean.FALSE;
            }
            if (lit("null")) {
                return JNULL;
            }
            int start = p;
            boolean isFloat = false;
            while (p < s.length() && "+-0123456789.eE".indexOf(s.charAt(p)) >= 0) {
                char d = s.charAt(p);
                if (d == '.' || d == 'e' || d == 'E') {
                    isFloat = true;
                }
                p++;
            }
            if (start == p) {
                fail("Unexpected token " + c);
                return null;
            }
            String num = s.substring(start, p);
            if (!isFloat) {
                try {
                    return JNum.ofInt(Long.parseLong(num.startsWith("+") ? "x" : num));
                } catch (NumberFormatException e) {
                    // from_chars failed: read as a double, as the C++ does
                }
            }
            try {
                return JNum.ofFloat(Double.parseDouble(num));
            } catch (NumberFormatException e) {
                return JNum.ofFloat(0.0); // strtod of something it cannot read is 0
            }
        }
    }

    /** {@code ecojson::print}: {@code JSON.stringify(n, null, indent)}. */
    private static void print(Object n, int indent, int depth, StringBuilder out) {
        if (n == JNULL) {
            out.append("null");
        } else if (n instanceof Boolean b) {
            out.append(b ? "true" : "false");
        } else if (n instanceof JNum j) {
            if (j.isFloat) {
                out.append(number(j.d));
            } else {
                out.append(j.l);
            }
        } else if (n instanceof String str) {
            quote(str, out);
        } else if (n instanceof List<?> arr) {
            if (arr.isEmpty()) {
                out.append("[]");
                return;
            }
            out.append('[');
            for (int k = 0; k < arr.size(); k++) {
                if (k > 0) {
                    out.append(',');
                }
                newline(indent, depth + 1, out);
                print(arr.get(k), indent, depth + 1, out);
            }
            newline(indent, depth, out);
            out.append(']');
        } else if (n instanceof Members m) {
            if (m.entries().isEmpty()) {
                out.append("{}");
                return;
            }
            out.append('{');
            for (int k = 0; k < m.entries().size(); k++) {
                if (k > 0) {
                    out.append(',');
                }
                newline(indent, depth + 1, out);
                quote(m.entries().get(k).getKey(), out);
                out.append(indent > 0 ? ": " : ":");
                print(m.entries().get(k).getValue(), indent, depth + 1, out);
            }
            newline(indent, depth, out);
            out.append('}');
        }
    }

    private static void newline(int indent, int depth, StringBuilder out) {
        if (indent <= 0) {
            return;
        }
        out.append('\n');
        out.append(" ".repeat(indent * depth));
    }

    // --- JSON to value -----------------------------------------------------------------------------

    /**
     * The value of type {@code typeId} that JSON text {@code json} decodes to, for port
     * {@code portName} ({@code ecojson::fromJson} with a port context). The refusal text is the whole
     * message the echo host prints: {@code Trying to send an unexpected type of value through port
     * `<name>`:} on its own line, then the problem.
     */
    public static Object fromJson(String json, long typeId, String portName) throws DecodeError {
        String head = "Trying to send an unexpected type of value through port `" + portName + "`:\n";
        return decode(json, (int) typeId, head, false);
    }

    /** As {@link #fromJson}, for the program's flags (the flags head; {@code ()} flags take anything). */
    public static Object flagsFromJson(String json, long typeId) throws DecodeError {
        return decode(json, (int) typeId, "Problem with the flags given to your Elm program on initialization.\n\n",
                true);
    }

    private static Object decode(String json, int type, String head, boolean flagsRoot) throws DecodeError {
        String[] perr = new String[1];
        Object doc = new Parser(json).parse(perr);
        if (doc == null) {
            throw new DecodeError(head + "This is not valid JSON! " + perr[0]);
        }
        FromJson fj = new FromJson(tt());
        Object v = fj.go(type, doc, flagsRoot);
        if (fj.problem != null) {
            throw new DecodeError(head + fj.problem);
        }
        return v;
    }

    /** {@code ecojson::FromJson}. */
    private static final class FromJson {
        private final TypeTable t;
        private final List<String> path = new ArrayList<>();
        String problem;

        FromJson(TypeTable t) {
            this.t = t;
        }

        private Object fail(Object v, String expecting) {
            if (problem != null) {
                return null;
            }
            StringBuilder shown = new StringBuilder();
            print(v, 4, 0, shown);
            String sh = shown.length() > 500 ? shown.substring(0, 500) + "..." : shown.toString();
            String indented = "    " + sh.replace("\n", "\n    ");
            String where = "json" + String.join("", path);
            problem = (path.isEmpty() ? "Problem with the given value:" : "Problem with the value at " + where + ":")
                    + "\n\n" + indented + "\n\nExpecting " + expecting;
            return null;
        }

        /** Whether {@code v} is a JSON number that is an Int ({@code asInt}). */
        private static boolean isInt(Object v) {
            if (!(v instanceof JNum j)) {
                return false;
            }
            if (!j.isFloat) {
                return true;
            }
            double d = j.d;
            return d == 0.0 || !(Math.rint(d) != d || d < -9223372036854775808.0 || d >= 9223372036854775808.0);
        }

        /** The Int of a number {@link #isInt} accepted. */
        private static long intOf(Object v) {
            JNum j = (JNum) v;
            return !j.isFloat ? j.l : j.d == 0.0 ? 0L : (long) j.d;
        }

        private static boolean isChar(Object v) {
            return v instanceof String s && (s.length() == 1
                    || (s.length() == 2 && Character.isHighSurrogate(s.charAt(0))));
        }

        private static int charOf(Object v) {
            String s = (String) v;
            return s.length() == 1 ? s.charAt(0) : 0x10000 + ((s.charAt(0) - 0xD800) << 10) + (s.charAt(1) - 0xDC00);
        }

        /**
         * {@link #go} into slot {@code i} of a row: an Int, Float or Char stays raw (HEAP_046). Returns false
         * on a problem.
         */
        private boolean goAt(SlotRow row, int i, int type, Object v) {
            switch (kind(t, type)) {
                case K_INT -> {
                    if (!isInt(v)) {
                        fail(v, "an INT");
                        return false;
                    }
                    row.setJ(i, intOf(v));
                    return true;
                }
                case K_FLOAT -> {
                    if (!(v instanceof JNum j)) {
                        fail(v, "a FLOAT");
                        return false;
                    }
                    row.setD(i, j.isFloat ? j.d : (double) j.l);
                    return true;
                }
                case K_CHAR -> {
                    if (!isChar(v)) {
                        fail(v, "a CHAR (a string of one character)");
                        return false;
                    }
                    row.setC(i, charOf(v));
                    return true;
                }
                default -> {
                    Object x = go(type, v, false);
                    if (problem != null) {
                        return false;
                    }
                    row.set(i, x);
                    return true;
                }
            }
        }

        private static Object member(Object v, String name) {
            if (v instanceof Members m) {
                for (Map.Entry<String, Object> e : m.entries()) {
                    if (e.getKey().equals(name)) {
                        return e.getValue();
                    }
                }
            }
            return null;
        }

        Object go(int type, Object v, boolean flagsRoot) {
            if (problem != null) {
                return null;
            }
            switch (kind(t, type)) {
                case K_INT -> {
                    // A top-level payload: the host API's value is an Object (REP_BOX_001 (2)).
                    return isInt(v) ? (Object) intOf(v) : fail(v, "an INT");
                }
                case K_FLOAT -> {
                    return v instanceof JNum j ? (Object) (j.isFloat ? j.d : (double) j.l) : fail(v, "a FLOAT");
                }
                case K_BOOL -> {
                    return v instanceof Boolean b ? b : fail(v, "a BOOL");
                }
                case K_STRING -> {
                    return v instanceof String s ? Rt.fromJavaString(s) : fail(v, "a STRING");
                }
                case K_UNIT -> {
                    return !flagsRoot && v != JNULL ? fail(v, "null") : Empty.INSTANCE;
                }
                case K_CHAR -> {
                    if (isChar(v)) {
                        return ElmChar.of(charOf(v));
                    }
                    return fail(v, "a CHAR (a string of one character)");
                }
                case K_MAYBE -> {
                    if (v == JNULL) {
                        return Empty.INSTANCE;
                    }
                    int ci = ctorByName(type, "Just");
                    if (ci < 0) {
                        return fail(v, "a Maybe");
                    }
                    SlotRow inner = new SlotRow(1);
                    return goAt(inner, 0, t.fieldType(t.ctorFirstField(ci)), v) ? Shapes.custom(t.ctorTag(ci), inner)
                            : null;
                }
                case K_LIST -> {
                    if (!(v instanceof List<?> arr)) {
                        return fail(v, "a LIST");
                    }
                    SlotRow items = new SlotRow(arr.size());
                    for (int i = 0; i < arr.size(); i++) {
                        path.add("[" + i + "]");
                        if (!goAt(items, i, t.listElem(type), arr.get(i))) {
                            return null;
                        }
                        path.remove(path.size() - 1);
                    }
                    Object list = Empty.INSTANCE;
                    for (int i = items.size() - 1; i >= 0; i--) {
                        list = items.consAt(i, list);
                    }
                    return list;
                }
                case K_ARRAY, K_SET, K_DICT -> {
                    return fail(v, "a value of a type the JVM cannot yet build from JSON");
                }
                case K_TUPLE -> {
                    int arity = t.tupleArity(type);
                    if (!(v instanceof List<?> arr)) {
                        return fail(v, "an ARRAY");
                    }
                    SlotRow items = new SlotRow(arity);
                    for (int i = 0; i < arity; i++) {
                        if (i >= arr.size()) {
                            return fail(v, "a LONGER array. Need index " + i + " but only see " + arr.size()
                                    + " entries");
                        }
                        path.add("[" + i + "]");
                        if (!goAt(items, i, t.fieldType(t.tupleFirstField(type) + i), arr.get(i))) {
                            return null;
                        }
                        path.remove(path.size() - 1);
                    }
                    return arity == 2 || arity == 3 ? Shapes.tuple(items) : Empty.INSTANCE;
                }
                case K_RECORD -> {
                    int n = t.recordFieldCount(type);
                    int ff = t.recordFirstField(type);
                    if (n == 0 && v instanceof Members) {
                        return Empty.INSTANCE;
                    }
                    for (int k = 0; k < n; k++) {
                        String name = t.fieldName(ff + slotInNameOrder(t, type, k));
                        if (!(v instanceof Members) || member(v, name) == null) {
                            return fail(v, "an OBJECT with a field named `" + name + "`");
                        }
                    }
                    SlotRow fields = new SlotRow(n);
                    for (int k = 0; k < n; k++) {
                        int slot = slotInNameOrder(t, type, k);
                        String name = t.fieldName(ff + slot);
                        path.add("." + name);
                        if (!goAt(fields, slot, t.fieldType(ff + slot), member(v, name))) {
                            return null;
                        }
                        path.remove(path.size() - 1);
                    }
                    return Shapes.record(fields);
                }
                case K_JSON -> {
                    JsonBridge b = bridge();
                    if (b == null) {
                        return fail(v, "a Json.Value (elm/json is not available)");
                    }
                    StringBuilder sb = new StringBuilder();
                    print(v, 0, 0, sb);
                    return b.decode(sb.toString());
                }
                case K_CUSTOM -> {
                    Object tag = member(v, "$");
                    if (!(tag instanceof String name)) {
                        return fail(v, "an OBJECT with a field named `$`");
                    }
                    int ci = ctorByName(type, name);
                    if (ci < 0) {
                        String tn = typeName(t, type);
                        return fail(v, "a constructor of " + (tn != null ? tn : "the type"));
                    }
                    int arity = t.ctorFieldCount(ci);
                    if (arity == 0) {
                        return NullCons.of(t.ctorTag(ci));
                    }
                    Object args = member(v, "a");
                    if (!(args instanceof List<?> arr) || arr.size() < arity) {
                        return fail(v, "an OBJECT with a field named `a`, an ARRAY of " + arity + " arguments");
                    }
                    SlotRow fields = new SlotRow(arity);
                    for (int i = 0; i < arity; i++) {
                        path.add(".a[" + i + "]");
                        if (!goAt(fields, i, t.fieldType(t.ctorFirstField(ci) + i), arr.get(i))) {
                            return null;
                        }
                        path.remove(path.size() - 1);
                    }
                    return Shapes.custom(t.ctorTag(ci), fields);
                }
                case K_BYTES -> {
                    return fail(v, "BYTES, which JSON cannot carry");
                }
                default -> {
                    return fail(v, "a value of a type JSON cannot describe");
                }
            }
        }

        private int ctorByName(int type, String name) {
            int first = t.firstCtor(type);
            for (int i = 0; i < t.ctorCount(type); i++) {
                if (name.equals(t.ctorName(first + i))) {
                    return first + i;
                }
            }
            return -1;
        }
    }

    /** A JSON number of the parsed document: an integer literal or a double, held raw (no box). */
    static final class JNum {
        final boolean isFloat;
        final long l;
        final double d;

        private JNum(boolean isFloat, long l, double d) {
            this.isFloat = isFloat;
            this.l = l;
            this.d = d;
        }

        static JNum ofInt(long l) {
            return new JNum(false, l, 0.0);
        }

        static JNum ofFloat(double d) {
            return new JNum(true, 0L, d);
        }
    }
}
