package eco.runtime.platform;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.TypeTable;
import java.io.IOException;
import java.math.BigDecimal;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * A worker's flags (PlatformRuntime::makeFlags; PORT_007). The program's {@code @__eco_register_ports}
 * preamble registers the flags type ({@code Platform.registerFlagsType}, a type id of the program's
 * {@code eco.type_table}; 0xFFFFFFFF, the default, is a program that takes no flags).
 *
 * <p>Natively a host gives the flags as a value of that type, which the test harnesses build from a
 * {@code -- FLAGS:} JSON text with the test JSON driver (test/support/EcoJsonDriver.hpp). On the JVM
 * the host is the {@code java} command line: the JSON text is the system property {@code eco.flags},
 * or the UTF-8 file named by {@code eco.flags.file}, and this class builds the value by the type
 * table with the driver's rules: Int an integral number; Float a number; Bool, String themselves;
 * {@code ()} null, and as the whole of the flags anything; Maybe null is Nothing, anything else Just;
 * List an array; a tuple an array of at least its arity; a record an object with every field (others
 * ignored); Char a one-character string; a custom value {@code {"$": "Ctor", "a": [arguments]}};
 * Dict an array of {@code [key, value]} pairs; Set an array. Array, Json.Value, Bytes and Dynamic
 * flags are refused as not supported on the JVM.
 *
 * <p>With no flags given: {@code ()} for a Unit type, Nothing for a Maybe, and otherwise the native
 * refusal. A refusal prints the native text to stderr and ends the process as natively
 * ({@code abort}, status 134).
 */
public final class Flags {
    private Flags() {}

    /** The flags type of a program that takes no flags. */
    public static final long NO_FLAGS = 0xFFFFFFFFL;

    private static long flagsType = NO_FLAGS;
    private static Object flagsInit;

    /** {@code Platform.registerFlagsType}. */
    public static void registerType(long typeId) {
        flagsType = typeId;
    }

    /** {@code Platform.registerFlagsInit}: the {@code () -> flags} closure of an eco/system program. */
    public static void registerInit(Object thunk) {
        flagsInit = thunk;
    }

    /** Forgets the registrations (self-tests). */
    public static void reset() {
        flagsType = NO_FLAGS;
        flagsInit = null;
    }

    /** {@code PlatformRuntime::makeFlags}, from the {@code eco.flags} / {@code eco.flags.file} properties. */
    public static Object make() {
        return make(givenJson());
    }

    /** {@code makeFlags} with {@code json} the given flags (null: none given), boxed (tests). */
    public static Object make(String json) {
        return makeInto(json, new KSlot()).boxed();
    }

    /**
     * {@code makeFlags} into a slot: flags of type Int, Float or Char are decoded raw, as natively the
     * flags are a slot that {@code init} receives in its own kind (plans/primitive-boxing-elimination.md
     * step 5).
     */
    public static KSlot makeSlot(KSlot out) {
        return makeInto(givenJson(), out);
    }

    private static KSlot makeInto(String json, KSlot out) {
        if (flagsInit != null) {
            return out.set(((Closure) flagsInit).call1(Empty.INSTANCE));
        }
        return makeTyped(json, out);
    }

    private static KSlot makeTyped(String json, KSlot out) {
        if (flagsType == NO_FLAGS) {
            return out.set(Empty.INSTANCE);
        }
        TypeTable tt = TypeTable.current();
        int t = (int) flagsType;
        if (tt == null || !tt.valid(t)) {
            if (json == null) {
                return out.set(Empty.INSTANCE);
            }
            throw bad("the program has no type table entry for its flags type " + flagsType);
        }
        if (PortJson.isJsonValue(t)) {
            return out.set(jsonValueFlags(json, t));
        }
        boolean unit = tt.kind(t) == TypeTable.KIND_PRIMITIVE && tt.primKind(t) == TypeTable.PRIM_UNIT;
        if (json == null) {
            if (unit) {
                return out.set(Empty.INSTANCE);
            }
            if (isMaybe(tt, t)) {
                return out.set(Empty.INSTANCE);
            }
            throw bad("Expecting " + describe(tt, t) + ", but no flags were given");
        }
        if (unit) {
            return out.set(Empty.INSTANCE);   // flags of type () ignore what was given
        }
        Object doc;
        try {
            doc = new Json(json).parseDocument();
        } catch (IllegalArgumentException e) {
            throw bad("The flags are not valid JSON: " + e.getMessage());
        }
        return new Decoder(tt).decodeInto(out, doc, t, "");
    }

    /**
     * Json.Value flags (builtin 5): any JSON, as the test JSON driver builds them
     * (EcoJsonDriver.hpp {@code FromJson::json}); none given is JSON {@code null}, as JSON's
     * {@code null} decoded ({@code makeFlags}, PlatformRuntime.cpp ECO_JSON case).
     */
    private static Object jsonValueFlags(String json, int t) {
        try {
            return PortJson.flagsFromJson(json == null ? "null" : json, t);
        } catch (PortJson.DecodeError e) {
            String m = e.getMessage();
            String head = "Problem with the flags given to your Elm program on initialization.\n\n";
            throw bad(m.startsWith(head) ? m.substring(head.length()) : m);
        }
    }

    private static String givenJson() {
        String text = System.getProperty("eco.flags");
        if (text != null) {
            return text;
        }
        String file = System.getProperty("eco.flags.file");
        if (file != null) {
            try {
                return Files.readString(Path.of(file), StandardCharsets.UTF_8);
            } catch (IOException e) {
                throw bad("cannot read the flags file " + file + ": " + e.getMessage());
            }
        }
        return null;
    }

    /** {@code badFlags}: the native refusal text, then the process ends as {@code abort} does. */
    private static Error bad(String why) {
        System.out.flush();
        DebugOutput.write("eco: Problem with the flags given to your Elm program on initialization.\n" + why + "\n");
        throw EcoMain.terminate(134);
    }

    private static boolean isMaybe(TypeTable tt, int t) {
        return tt.kind(t) == TypeTable.KIND_CUSTOM && tt.builtinOf(t) == TypeTable.BUILTIN_MAYBE;
    }

    /** A short description of type {@code t} for an error message. */
    private static String describe(TypeTable tt, int t) {
        return switch (tt.kind(t)) {
            case TypeTable.KIND_PRIMITIVE -> switch (tt.primKind(t)) {
                case TypeTable.PRIM_INT -> "an INT";
                case TypeTable.PRIM_FLOAT -> "a FLOAT";
                case TypeTable.PRIM_CHAR -> "a CHAR";
                case TypeTable.PRIM_BOOL -> "a BOOL";
                case TypeTable.PRIM_STRING -> "a STRING";
                default -> "null";
            };
            case TypeTable.KIND_LIST -> "a LIST";
            case TypeTable.KIND_TUPLE -> "an ARRAY";
            case TypeTable.KIND_RECORD -> "an OBJECT";
            default -> "a value of type " + t;
        };
    }

    // --- The value builder -------------------------------------------------------------------------

    /** JSON null. */
    private static final Object JNULL = new Object();

    /** A JSON number, kept as its text so that Int and Float read it exactly. */
    private record Num(String text) {}

    private static final class Decoder {
        private final TypeTable tt;

        Decoder(TypeTable tt) {
            this.tt = tt;
        }

        private Error fail(String path, String expecting, Object got) {
            String at = path.isEmpty() ? "" : " at json" + path;
            return bad("Problem with the given value" + at + ":\n\n    " + render(got) + "\n\nExpecting " + expecting);
        }

        /** {@link #decode} into slot {@code i} of a row: an Int, Float or Char stays raw (HEAP_046). */
        private void decodeAt(SlotRow row, int i, Object v, int t, String path) {
            if (tt.kind(t) == TypeTable.KIND_PRIMITIVE) {
                switch (tt.primKind(t)) {
                    case TypeTable.PRIM_INT -> {
                        row.setJ(i, intOf(v, path));
                        return;
                    }
                    case TypeTable.PRIM_FLOAT -> {
                        row.setD(i, floatOf(v, path));
                        return;
                    }
                    case TypeTable.PRIM_CHAR -> {
                        row.setC(i, charOf(v, path));
                        return;
                    }
                    default -> {
                        // boxed kinds below
                    }
                }
            }
            row.set(i, decode(v, t, path));
        }

        /** The list cell {@code v :: tail} of an element of type {@code t}, an Int, Float or Char head raw. */
        private Object consOf(Object v, int t, String path, Object tail) {
            if (tt.kind(t) == TypeTable.KIND_PRIMITIVE) {
                switch (tt.primKind(t)) {
                    case TypeTable.PRIM_INT -> {
                        return Shapes.cons(intOf(v, path), tail);
                    }
                    case TypeTable.PRIM_FLOAT -> {
                        return Shapes.cons(floatOf(v, path), tail);
                    }
                    case TypeTable.PRIM_CHAR -> {
                        return Shapes.consChar(charOf(v, path), tail);
                    }
                    default -> {
                        // boxed kinds below
                    }
                }
            }
            return Shapes.cons(decode(v, t, path), tail);
        }

        /** {@link #decode} into a slot: a top-level Int, Float or Char stays raw. */
        KSlot decodeInto(KSlot out, Object v, int t, String path) {
            if (tt.kind(t) == TypeTable.KIND_PRIMITIVE) {
                switch (tt.primKind(t)) {
                    case TypeTable.PRIM_INT -> {
                        return out.setJ(intOf(v, path));
                    }
                    case TypeTable.PRIM_FLOAT -> {
                        return out.setD(floatOf(v, path));
                    }
                    case TypeTable.PRIM_CHAR -> {
                        return out.setC(charOf(v, path));
                    }
                    default -> {
                        // boxed kinds below
                    }
                }
            }
            return out.set(decode(v, t, path));
        }

        private long intOf(Object v, String path) {
            if (v instanceof Num n) {
                try {
                    BigDecimal d = new BigDecimal(n.text());
                    return d.longValueExact();
                } catch (ArithmeticException | NumberFormatException e) {
                    // not integral, or outside i64
                }
            }
            throw fail(path, "an INT", v);
        }

        private double floatOf(Object v, String path) {
            if (v instanceof Num n) {
                return Double.parseDouble(n.text());
            }
            throw fail(path, "a FLOAT", v);
        }

        private int charOf(Object v, String path) {
            if (v instanceof String s && !s.isEmpty() && s.codePointCount(0, s.length()) == 1) {
                return s.codePointAt(0);
            }
            throw fail(path, "a CHAR", v);
        }

        Object decode(Object v, int t, String path) {
            switch (tt.kind(t)) {
                case TypeTable.KIND_PRIMITIVE -> {
                    return primitive(v, tt.primKind(t), path);
                }
                case TypeTable.KIND_LIST -> {
                    if (!(v instanceof List<?> a)) {
                        throw fail(path, "a LIST", v);
                    }
                    Object list = Empty.INSTANCE;
                    for (int i = a.size() - 1; i >= 0; i--) {
                        list = consOf(a.get(i), tt.listElem(t), path + "[" + i + "]", list);
                    }
                    return list;
                }
                case TypeTable.KIND_TUPLE -> {
                    int n = tt.tupleArity(t);
                    int ff = tt.tupleFirstField(t);
                    if (!(v instanceof List<?> a)) {
                        throw fail(path, "an ARRAY", v);
                    }
                    if (a.size() < n) {
                        throw fail(path, "a LONGER array. Need index " + (n - 1) + " but only see " + a.size()
                                + " entries", v);
                    }
                    SlotRow xs = new SlotRow(n);
                    for (int i = 0; i < n; i++) {
                        decodeAt(xs, i, a.get(i), tt.fieldType(ff + i), path + "[" + i + "]");
                    }
                    return Shapes.tuple(xs);
                }
                case TypeTable.KIND_RECORD -> {
                    if (!(v instanceof Map<?, ?> o)) {
                        throw fail(path, "an OBJECT", v);
                    }
                    int ff = tt.recordFirstField(t);
                    int n = tt.recordFieldCount(t);
                    if (n == 0) {
                        return Empty.INSTANCE;
                    }
                    SlotRow fields = new SlotRow(n);
                    for (int i = 0; i < n; i++) {
                        String name = tt.fieldName(ff + i);
                        if (!o.containsKey(name)) {
                            throw fail(path, "an OBJECT with a field named `" + name + "`", v);
                        }
                        decodeAt(fields, i, o.get(name), tt.fieldType(ff + i), path + "." + name);
                    }
                    return Shapes.record(fields);
                }
                case TypeTable.KIND_CUSTOM -> {
                    return custom(v, t, path);
                }
                default -> throw bad("flags of type " + t + " (kind " + tt.kind(t) + ") are not supported on the JVM");
            }
        }

        private Object primitive(Object v, int prim, String path) {
            switch (prim) {
                case TypeTable.PRIM_INT -> {
                    if (v instanceof Num n) {
                        try {
                            BigDecimal d = new BigDecimal(n.text());
                            return d.longValueExact();
                        } catch (ArithmeticException | NumberFormatException e) {
                            // not integral, or outside i64
                        }
                    }
                    throw fail(path, "an INT", v);
                }
                case TypeTable.PRIM_FLOAT -> {
                    if (v instanceof Num n) {
                        return Double.parseDouble(n.text());
                    }
                    throw fail(path, "a FLOAT", v);
                }
                case TypeTable.PRIM_BOOL -> {
                    if (v instanceof Boolean b) {
                        return b;
                    }
                    throw fail(path, "a BOOL", v);
                }
                case TypeTable.PRIM_STRING -> {
                    if (v instanceof String s) {
                        return Rt.fromJavaString(s);

                    }
                    throw fail(path, "a STRING", v);
                }
                case TypeTable.PRIM_CHAR -> {
                    if (v instanceof String s && !s.isEmpty() && s.codePointCount(0, s.length()) == 1) {
                        return ElmChar.of(s.codePointAt(0));
                    }
                    throw fail(path, "a CHAR", v);
                }
                case TypeTable.PRIM_UNIT -> {
                    if (v == JNULL) {
                        return Empty.INSTANCE;
                    }
                    throw fail(path, "null", v);
                }
                default -> throw bad("flags of primitive kind " + prim + " are not supported on the JVM");
            }
        }

        private int ctorNamed(int t, String name) {
            int first = tt.firstCtor(t);
            int n = tt.ctorCount(t);
            for (int i = 0; i < n; i++) {
                if (name.equals(tt.ctorName(first + i))) {
                    return first + i;
                }
            }
            return -1;
        }

        private Object custom(Object v, int t, String path) {
            switch (tt.builtinOf(t)) {
                case TypeTable.BUILTIN_MAYBE -> {
                    if (v == JNULL) {
                        return Empty.INSTANCE;
                    }
                    int just = ctorNamed(t, "Just");
                    int tag = just < 0 ? 0 : tt.ctorTag(just);
                    int payload = just < 0 ? -1 : tt.fieldType(tt.ctorFirstField(just));
                    SlotRow just1 = new SlotRow(1);
                    decodeAt(just1, 0, v, payload, path);
                    return Shapes.custom(tag, just1);
                }
                case TypeTable.BUILTIN_DICT -> {
                    if (!(v instanceof List<?> a)) {
                        throw fail(path, "a LIST", v);
                    }
                    return dict(t, a, false, path);
                }
                case TypeTable.BUILTIN_SET -> {
                    if (!(v instanceof List<?> a)) {
                        throw fail(path, "a LIST", v);
                    }
                    int setCtor = ctorNamed(t, "Set_elm_builtin");
                    if (setCtor < 0) {
                        throw bad("flags: malformed Set type " + t);
                    }
                    int dictType = tt.fieldType(tt.ctorFirstField(setCtor));
                    return Shapes.custom(tt.ctorTag(setCtor), dict(dictType, a, true, path));
                }
                case TypeTable.BUILTIN_ARRAY -> throw bad("Array flags are not supported on the JVM");
                default -> {
                    if (!(v instanceof Map<?, ?> o) || !(o.get("$") instanceof String name)) {
                        throw fail(path, "an OBJECT with a field named `$`", v);
                    }
                    int c = ctorNamed(t, name);
                    if (c < 0) {
                        throw fail(path + ".$", "one of the constructors of type " + t, v);
                    }
                    int n = tt.ctorFieldCount(c);
                    if (n == 0) {
                        return NullCons.of(tt.ctorTag(c));
                    }
                    Object args = o.get("a");
                    if (!(args instanceof List<?> a) || a.size() < n) {
                        throw fail(path + ".a", "an ARRAY of " + n + " arguments", args == null ? JNULL : args);
                    }
                    SlotRow fields = new SlotRow(n);
                    int ff = tt.ctorFirstField(c);
                    for (int i = 0; i < n; i++) {
                        decodeAt(fields, i, a.get(i), tt.fieldType(ff + i), path + ".a[" + i + "]");
                    }
                    return Shapes.custom(tt.ctorTag(c), fields);
                }
            }
        }

        /**
         * A Dict of type {@code t} from {@code a}: [key, value] pairs, or for a Set's dict ({@code keysOnly})
         * bare keys with value (). Equal keys keep the last value, as {@code Dict.fromList}. The tree is a
         * valid red-black tree (all paths the same number of black nodes, no red node with a red child);
         * its shape may differ from the one {@code Dict.fromList} builds, which no Elm function observes.
         */
        private Object dict(int t, List<?> a, boolean keysOnly, String path) {
            int node = ctorNamed(t, "RBNode_elm_builtin");
            int leaf = ctorNamed(t, "RBEmpty_elm_builtin");
            if (node < 0 || leaf < 0 || tt.ctorFieldCount(node) != 5) {
                throw bad("flags: malformed Dict type " + t);
            }
            int ff = tt.ctorFirstField(node);
            int colorType = tt.fieldType(ff);
            int keyType = tt.fieldType(ff + 1);
            int valueType = tt.fieldType(ff + 2);
            int red = ctorNamed(colorType, "Red");
            int black = ctorNamed(colorType, "Black");
            // Keys and values in their kinds (an Int key stays raw), sorted stably by key; of equal keys
            // the last given wins (Dict.fromList).
            ArrayList<SlotRow> entries = new ArrayList<>();
            for (int i = 0; i < a.size(); i++) {
                String at = path + "[" + i + "]";
                SlotRow kv = new SlotRow(2);
                if (keysOnly) {
                    decodeAt(kv, 0, a.get(i), keyType, at);
                    kv.set(1, Empty.INSTANCE);
                } else {
                    if (!(a.get(i) instanceof List<?> pair) || pair.size() < 2) {
                        throw fail(at, "an ARRAY of a key and a value", a.get(i));
                    }
                    decodeAt(kv, 0, pair.get(0), keyType, at + "[0]");
                    decodeAt(kv, 1, pair.get(1), valueType, at + "[1]");
                }
                entries.add(kv);
            }
            entries.sort(SlotRow::compareSlot0);
            ArrayList<SlotRow> unique = new ArrayList<>();
            for (int i = 0; i < entries.size(); i++) {
                if (i + 1 < entries.size() && SlotRow.compareSlot0(entries.get(i), entries.get(i + 1)) == 0) {
                    continue;
                }
                unique.add(entries.get(i));
            }
            SlotRow[] kvs = unique.toArray(new SlotRow[0]);
            int n = kvs.length;
            int height = 0;
            while ((1L << height) - 1 < n) {
                height++;
            }
            boolean perfect = (1L << height) - 1 == n;
            Tree tree = new Tree(kvs, NullCons.of(tt.ctorTag(leaf)), tt.ctorTag(node),
                    NullCons.of(red < 0 ? 0 : tt.ctorTag(red)), NullCons.of(black < 0 ? 1 : tt.ctorTag(black)),
                    perfect ? -1 : height - 1);
            return tree.build(0, n - 1, 0);
        }
    }

    /** Builds a balanced red-black tree by halving; the deepest level of an incomplete tree is red. */
    private record Tree(SlotRow[] kvs, Object leaf, int nodeTag, Object red, Object black, int redDepth) {
        Object build(int lo, int hi, int depth) {
            if (lo > hi) {
                return leaf;
            }
            int mid = (lo + hi + 1) >>> 1;
            Object left = build(lo, mid - 1, depth + 1);
            Object right = build(mid + 1, hi, depth + 1);
            Object color = depth == redDepth ? red : black;
            SlotRow node = new SlotRow(5);
            node.set(0, color);
            node.copy(1, kvs[mid], 0);
            node.copy(2, kvs[mid], 1);
            node.set(3, left);
            node.set(4, right);
            return Shapes.custom(nodeTag, node);
        }
    }

    private static String render(Object v) {
        if (v == JNULL) {
            return "null";
        }
        if (v instanceof Num n) {
            return n.text();
        }
        if (v instanceof String s) {
            return '"' + s + '"';
        }
        if (v instanceof Boolean b) {
            return b ? "true" : "false";
        }
        if (v instanceof List<?> a) {
            List<String> parts = new ArrayList<>();
            for (Object x : a) {
                parts.add(render(x));
            }
            return "[" + String.join(",", parts) + "]";
        }
        if (v instanceof Map<?, ?> o) {
            List<String> parts = new ArrayList<>();
            for (Map.Entry<?, ?> e : o.entrySet()) {
                parts.add('"' + String.valueOf(e.getKey()) + "\":" + render(e.getValue()));
            }
            return "{" + String.join(",", parts) + "}";
        }
        return String.valueOf(v);
    }

    // --- A small JSON reader -----------------------------------------------------------------------

    /** RFC 8259 JSON into {@link #JNULL}, Boolean, {@link Num}, String, List and LinkedHashMap. */
    private static final class Json {
        private final String s;
        private int i;

        Json(String s) {
            this.s = s;
        }

        Object parseDocument() {
            Object v = value();
            ws();
            if (i != s.length()) {
                throw new IllegalArgumentException("unexpected text after the value at offset " + i);
            }
            return v;
        }

        private void ws() {
            while (i < s.length()) {
                char c = s.charAt(i);
                if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                    break;
                }
                i++;
            }
        }

        private IllegalArgumentException err(String what) {
            return new IllegalArgumentException(what + " at offset " + i);
        }

        private Object value() {
            ws();
            if (i >= s.length()) {
                throw err("unexpected end of input");
            }
            char c = s.charAt(i);
            switch (c) {
                case '{' -> {
                    i++;
                    Map<String, Object> o = new LinkedHashMap<>();
                    ws();
                    if (i < s.length() && s.charAt(i) == '}') {
                        i++;
                        return o;
                    }
                    while (true) {
                        ws();
                        if (i >= s.length() || s.charAt(i) != '"') {
                            throw err("expected a string key");
                        }
                        String k = string();
                        ws();
                        expect(':');
                        o.put(k, value());
                        ws();
                        if (i < s.length() && s.charAt(i) == ',') {
                            i++;
                            continue;
                        }
                        expect('}');
                        return o;
                    }
                }
                case '[' -> {
                    i++;
                    List<Object> a = new ArrayList<>();
                    ws();
                    if (i < s.length() && s.charAt(i) == ']') {
                        i++;
                        return a;
                    }
                    while (true) {
                        a.add(value());
                        ws();
                        if (i < s.length() && s.charAt(i) == ',') {
                            i++;
                            continue;
                        }
                        expect(']');
                        return a;
                    }
                }
                case '"' -> {
                    return string();
                }
                case 't' -> {
                    word("true");
                    return Boolean.TRUE;
                }
                case 'f' -> {
                    word("false");
                    return Boolean.FALSE;
                }
                case 'n' -> {
                    word("null");
                    return JNULL;
                }
                default -> {
                    return number();
                }
            }
        }

        private void expect(char c) {
            if (i >= s.length() || s.charAt(i) != c) {
                throw err("expected '" + c + "'");
            }
            i++;
        }

        private void word(String w) {
            if (!s.startsWith(w, i)) {
                throw err("unexpected token");
            }
            i += w.length();
        }

        private Num number() {
            int start = i;
            if (i < s.length() && s.charAt(i) == '-') {
                i++;
            }
            int digits = i;
            while (i < s.length() && Character.isDigit(s.charAt(i))) {
                i++;
            }
            if (i == digits || (s.charAt(digits) == '0' && i - digits > 1)) {
                throw err("malformed number");
            }
            if (i < s.length() && s.charAt(i) == '.') {
                i++;
                int f = i;
                while (i < s.length() && Character.isDigit(s.charAt(i))) {
                    i++;
                }
                if (i == f) {
                    throw err("malformed number");
                }
            }
            if (i < s.length() && (s.charAt(i) == 'e' || s.charAt(i) == 'E')) {
                i++;
                if (i < s.length() && (s.charAt(i) == '+' || s.charAt(i) == '-')) {
                    i++;
                }
                int e = i;
                while (i < s.length() && Character.isDigit(s.charAt(i))) {
                    i++;
                }
                if (i == e) {
                    throw err("malformed number");
                }
            }
            return new Num(s.substring(start, i));
        }

        private String string() {
            i++;   // the opening quote
            StringBuilder sb = new StringBuilder();
            while (true) {
                if (i >= s.length()) {
                    throw err("unterminated string");
                }
                char c = s.charAt(i++);
                if (c == '"') {
                    return sb.toString();
                }
                if (c < 0x20) {
                    throw err("control character in a string");
                }
                if (c != '\\') {
                    sb.append(c);
                    continue;
                }
                if (i >= s.length()) {
                    throw err("unterminated string");
                }
                char e = s.charAt(i++);
                switch (e) {
                    case '"', '\\', '/' -> sb.append(e);
                    case 'b' -> sb.append('\b');
                    case 'f' -> sb.append('\f');
                    case 'n' -> sb.append('\n');
                    case 'r' -> sb.append('\r');
                    case 't' -> sb.append('\t');
                    case 'u' -> {
                        if (i + 4 > s.length()) {
                            throw err("short \\u escape");
                        }
                        try {
                            sb.append((char) Integer.parseInt(s.substring(i, i + 4), 16));
                        } catch (NumberFormatException x) {
                            throw err("malformed \\u escape");
                        }
                        i += 4;
                    }
                    default -> throw err("unknown escape \\" + e);
                }
            }
        }
    }
}
