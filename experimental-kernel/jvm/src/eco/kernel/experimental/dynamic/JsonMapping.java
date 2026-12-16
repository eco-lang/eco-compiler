package eco.kernel.experimental.dynamic;

import eco.kernel.experimental.dynamic.Walker.Slot;
import eco.kernel.experimental.dynamic.Walker.View;
import eco.kernel.elm.json.JsonValue;
import eco.kernel.elm.json.JsonWriter;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.TypeTable;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Json.Auto's JSON mapping and the JSON views it makes: a port of runtime/src/allocator/JsonMapping.cpp
 * (plans/json-value-native-representation.md, HEAP_093) onto the JVM's value model, with the view-aware parts
 * of elm-kernel/src/json/JsonWrite.cpp ({@code writeNodeTree}, :135-188).
 *
 * <p>The mapping (decisions O1-O4): records are objects keyed by field name, in name order (a {@code Nothing}
 * field {@code null}); {@code Maybe} is {@code null} or the value, or {@code []}/{@code [x]} when its payload
 * can itself be null; any other custom type is {@code {"tag": "C"}} with its arguments under
 * {@code "contents"}; a Dict with String keys is an object, any other Dict an array of {@code [key, value]}
 * pairs, in key order; Lists, Arrays, tuples and Sets are arrays; unit is {@code null}; a Char is a
 * one-character string; a NaN Float is {@code null}; a {@code Json.Value} is itself; anything without JSON is
 * the sentinel object {@code {"$eco": "Json.Auto cannot encode <type>"}}.
 *
 * <p>A JSON view is {@code Custom(0xFFF5, [Long typeId, value])} ({@code json::kView}, as natively): the JSON
 * of a typed value whose JSON is an array or object, made in O(1) by {@code Json.Auto.encode}. A {@link Node}
 * is one JSON node of either kind of input (a Value or a typed value), and {@link #children} lists a node's
 * children one level deep, in the cursor's order. Native nodes hold raw heap words and so must be rooted; on
 * the JVM they hold references and need nothing.
 */
public final class JsonMapping {
    private JsonMapping() {}

    /** {@code json::NodeKind}. */
    public enum Kind { NULL, BOOL, INT, FLOAT, STRING, ARRAY, OBJECT, OTHER }

    /** {@code json::Node::Src}. */
    enum Src { WORD, TYPED, CTOR_CONTENTS, MAYBE_BOX, DICT_PAIR, SENTINEL, SCALAR }

    /** {@code json::Node}: one JSON node. */
    public static final class Node {
        Src src = Src.SCALAR;
        public Kind kind = Kind.NULL;
        public boolean bool;
        public long integer;
        public double number;
        /** STRING: the text. */
        public String str;
        /** WORD: the Value; a STRING read from a word: that word (a String or Empty). */
        Object word;
        Slot slot;
        Slot slot2;
        boolean just;
    }

    /** A child of a node: its key (an object's member) and its node. */
    public record Member(String key, Node node) {}

    // --- Nodes (JsonMapping.cpp:255-423) -------------------------------------------------------------

    private static Node scalarNull() {
        return new Node();
    }

    private static Node scalarString(String s, Object word) {
        Node n = new Node();
        n.kind = Kind.STRING;
        n.str = s;
        n.word = word;
        return n;
    }

    private static Node container(Src src, Kind kind, Slot s) {
        Node n = new Node();
        n.src = src;
        n.kind = kind;
        n.slot = s;
        return n;
    }

    private static Node sentinel(Slot s) {
        return container(Src.SENTINEL, Kind.OBJECT, s);
    }

    /** {@code json::bracketsPayload}: whether a Maybe of {@code payload} writes {@code []}/{@code [x]}. */
    public static boolean bracketsPayload(int payload) {
        if (!TypeGraph.valid(payload)) {
            return false;
        }
        int b = TypeGraph.builtinOf(payload);
        return b == TypeTable.BUILTIN_MAYBE || b == TypeGraph.BUILTIN_JSON_VALUE
                || TypeGraph.isPrim(payload, TypeTable.PRIM_UNIT);
    }

    /** {@code json::maybePayloadType}. */
    public static int maybePayloadType(int id) {
        if (TypeGraph.typeArgCount(id) > 0) {
            return TypeGraph.typeArg(id, 0);
        }
        int n = TypeGraph.ctorCount(id);
        for (int i = 0; i < n; i++) {
            int c = TypeGraph.ctorAt(id, i);
            if (c >= 0 && TypeGraph.ctorFieldCount(c) == 1) {
                return TypeGraph.ctorFieldType(c, 0);
            }
        }
        return TypeGraph.NO_TYPE;
    }

    /** {@code primNode}: a primitive typed value. */
    private static Node primNode(Slot s) {
        Node n = new Node();
        Object v = s.ref();
        switch (TypeGraph.table().primKind(s.type())) {
            case TypeTable.PRIM_INT -> {
                n.kind = Kind.INT;
                n.integer = s.kind() == 1 ? s.bits() : (Long) s.value();
                return n;
            }
            case TypeTable.PRIM_FLOAT -> {
                double f = s.kind() == 2 ? Double.longBitsToDouble(s.bits()) : (Double) s.value();
                if (Double.isNaN(f)) {
                    return scalarNull();
                }
                n.kind = Kind.FLOAT;
                n.number = f;
                return n;
            }
            case TypeTable.PRIM_CHAR -> {
                int cp = s.kind() == 3 ? (int) s.bits() : ((ElmChar) s.value()).code;
                return scalarString(new String(Character.toChars(cp)), null);
            }
            case TypeTable.PRIM_BOOL -> {
                n.kind = Kind.BOOL;
                n.bool = v == Boolean.TRUE;
                return n;
            }
            case TypeTable.PRIM_STRING -> {
                return scalarString(Rt.str(v), v);
            }
            default -> {
                return scalarNull();
            }
        }
    }

    /** {@code json::nodeOfWord}: the node of a Value (a view gives the node of its typed value). */
    public static Node nodeOfWord(Object w) {
        Node n = new Node();
        switch (JsonValue.classify(w)) {
            case NULL -> {
                return scalarNull();
            }
            case BOOL -> {
                n.kind = Kind.BOOL;
                n.bool = w == Boolean.TRUE;
                return n;
            }
            case INT -> {
                n.kind = Kind.INT;
                n.integer = JsonValue.intOf(w);
                return n;
            }
            case FLOAT -> {
                n.kind = Kind.FLOAT;
                n.number = JsonValue.floatOf(w);
                return n;
            }
            case STRING -> {
                return scalarString(Rt.str(w), w);
            }
            case ARRAY, OBJECT -> {
                n.src = Src.WORD;
                n.kind = ((Custom) w).tag() == JsonValue.K_OBJECT ? Kind.OBJECT : Kind.ARRAY;
                n.word = w;
                return n;
            }
            case VIEW -> {
                Custom c = (Custom) w;
                return nodeOfSlot(new Slot(c.get(1), (int) c.getLong(0)));
            }
            default -> {
                n.src = Src.WORD;
                n.kind = Kind.OTHER;
                n.word = w;
                return n;
            }
        }
    }

    /** {@code json::nodeOfSlot}: the node of a typed value. */
    public static Node nodeOfSlot(Slot s) {
        while (true) {
            int type = s.type();
            if (!TypeGraph.valid(type)) {
                return sentinel(s);
            }
            if (TypeGraph.kind(type) == TypeTable.KIND_PRIMITIVE) {
                return primNode(s);
            }
            int b = TypeGraph.builtinOf(type);
            if (b == TypeGraph.BUILTIN_JSON_VALUE) {
                return nodeOfWord(s.value());
            }
            int k = TypeGraph.kind(type);
            if (k == TypeTable.KIND_FUNCTION || k == TypeTable.KIND_POLYMORPHIC || b == TypeGraph.BUILTIN_DYNAMIC
                    || b == TypeGraph.BUILTIN_WITNESS || b == TypeGraph.BUILTIN_TYPE || b == TypeGraph.BUILTIN_BYTES
                    || TypeGraph.isOpaque(type)) {
                return sentinel(s);
            }
            View v = Walker.view(s);
            switch (v.form) {
                case PRIM -> {
                    return primNode(v.slot);
                }
                case LIST, ARRAY, TUPLE, SET -> {
                    return container(Src.TYPED, Kind.ARRAY, v.slot);
                }
                case RECORD -> {
                    return container(Src.TYPED, Kind.OBJECT, v.slot);
                }
                case DICT -> {
                    return container(Src.TYPED,
                            TypeGraph.isPrim(v.keyType, TypeTable.PRIM_STRING) ? Kind.OBJECT : Kind.ARRAY, v.slot);
                }
                case CTOR -> {
                    if (b != TypeTable.BUILTIN_MAYBE) {
                        return container(Src.TYPED, Kind.OBJECT, v.slot);
                    }
                    boolean brackets = bracketsPayload(maybePayloadType(type));
                    if (v.count == 0) {
                        if (!brackets) {
                            return scalarNull();
                        }
                        Node n = container(Src.MAYBE_BOX, Kind.ARRAY, s);
                        n.just = false;
                        return n;
                    }
                    Slot payload = Walker.child(v, 0);
                    if (brackets) {
                        Node n = container(Src.MAYBE_BOX, Kind.ARRAY, s);
                        n.just = true;
                        n.slot2 = payload;
                        return n;
                    }
                    s = payload;
                }
                default -> {
                    return sentinel(s);
                }
            }
        }
    }

    // --- Cursor (JsonMapping.cpp:425-545) ------------------------------------------------------------

    /** The text of the sentinel for the type {@code id} ({@code sentinelText}). */
    static String sentinelText(int id) {
        return "Json.Auto cannot encode " + TypeGraph.typeText(id);
    }

    /**
     * The children of an array or object node, in order ({@code json::Cursor}): an object's members by key, in
     * its output order (a record's in field-name order, a Dict's in key order, a parsed object's in
     * JavaScript's order). A scalar has none.
     */
    public static List<Member> children(Node n) {
        List<Member> out = new ArrayList<>();
        switch (n.src) {
            case WORD -> {
                if (n.kind == Kind.OBJECT) {
                    Object[] keys = JsonValue.keys(n.word);
                    Object[] values = JsonValue.values(n.word);
                    for (int i = 0; i < keys.length; i++) {
                        out.add(new Member(Rt.str(keys[i]), nodeOfWord(values[i])));
                    }
                } else if (n.kind == Kind.ARRAY) {
                    for (Object e : JsonValue.elements(n.word)) {
                        out.add(new Member(null, nodeOfWord(e)));
                    }
                }
            }
            case TYPED -> {
                View v = Walker.view(n.slot);
                switch (v.form) {
                    case LIST -> {
                        for (Slot s : Walker.listElements(v)) {
                            out.add(new Member(null, nodeOfSlot(s)));
                        }
                    }
                    case ARRAY -> {
                        for (Slot s : Walker.arrayElements(v)) {
                            out.add(new Member(null, nodeOfSlot(s)));
                        }
                    }
                    case SET -> {
                        for (Slot s : Walker.dictEntries(v, false)) {
                            out.add(new Member(null, nodeOfSlot(s)));
                        }
                    }
                    case DICT -> {
                        List<Slot> kv = Walker.dictEntries(v, true);
                        boolean stringKeys = n.kind == Kind.OBJECT;
                        for (int i = 0; i < kv.size(); i += 2) {
                            if (stringKeys) {
                                out.add(new Member(Rt.str(kv.get(i).value()), nodeOfSlot(kv.get(i + 1))));
                            } else {
                                Node p = container(Src.DICT_PAIR, Kind.ARRAY, kv.get(i));
                                p.slot2 = kv.get(i + 1);
                                out.add(new Member(null, p));
                            }
                        }
                    }
                    case TUPLE -> {
                        for (int i = 0; i < v.count; i++) {
                            out.add(new Member(null, nodeOfSlot(Walker.child(v, i))));
                        }
                    }
                    case RECORD -> {
                        for (int i = 0; i < v.count; i++) {
                            String name = Walker.childName(v, i);
                            out.add(new Member(name != null ? name : "", nodeOfSlot(Walker.child(v, i))));
                        }
                    }
                    case CTOR -> {
                        out.add(new Member("tag", scalarString(v.ctorName != null ? v.ctorName : "", null)));
                        if (v.count > 0) {
                            Node contents = v.count == 1 ? nodeOfSlot(Walker.child(v, 0))
                                    : container(Src.CTOR_CONTENTS, Kind.ARRAY, n.slot);
                            out.add(new Member("contents", contents));
                        }
                    }
                    default -> {
                        // no children
                    }
                }
            }
            case CTOR_CONTENTS -> {
                View v = Walker.view(n.slot);
                for (int i = 0; i < v.count; i++) {
                    out.add(new Member(null, nodeOfSlot(Walker.child(v, i))));
                }
            }
            case MAYBE_BOX -> {
                if (n.just) {
                    out.add(new Member(null, nodeOfSlot(n.slot2)));
                }
            }
            case DICT_PAIR -> {
                out.add(new Member(null, nodeOfSlot(n.slot)));
                out.add(new Member(null, nodeOfSlot(n.slot2)));
            }
            case SENTINEL -> out.add(new Member("$eco", scalarString(sentinelText(n.slot.type()), null)));
            case SCALAR -> {
                // no children
            }
        }
        return out;
    }

    // --- Equality (JsonMapping.cpp:547-623) ----------------------------------------------------------

    /** {@code json::numbersEqual} (JsonValue.hpp:306-315). */
    private static boolean numbersEqual(Node x, Node y) {
        boolean ai = x.kind == Kind.INT;
        boolean bi = y.kind == Kind.INT;
        if (ai && bi) {
            return x.integer == y.integer;
        }
        if (!ai && !bi) {
            return x.number == y.number;
        }
        double f = ai ? y.number : x.number;
        long i = ai ? x.integer : y.integer;
        if (f == 0.0) {
            return i == 0;
        }
        return JsonValue.floatIsInt(f) && (long) f == i;
    }

    /**
     * {@code json::equal}: {@code ==} on two Values as JSON's instance equality, views included (numbers by
     * value, strings by units, arrays element by element, objects as sets of members). Two words that are no
     * Value form compare by elm/core's {@code ==}. Iterative.
     */
    public static boolean equal(Object a, Object b) {
        ArrayDeque<Node[]> todo = new ArrayDeque<>();
        todo.push(new Node[] {nodeOfWord(a), nodeOfWord(b)});
        while (!todo.isEmpty()) {
            Node[] p = todo.pop();
            Node x = p[0];
            Node y = p[1];
            if (x.src == Src.WORD && y.src == Src.WORD && x.word == y.word) {
                continue;
            }
            boolean numX = x.kind == Kind.INT || x.kind == Kind.FLOAT;
            boolean numY = y.kind == Kind.INT || y.kind == Kind.FLOAT;
            if (numX && numY) {
                if (!numbersEqual(x, y)) {
                    return false;
                }
                continue;
            }
            if (x.kind == Kind.OTHER || y.kind == Kind.OTHER) {
                if (x.kind != y.kind || !Structural.equal(x.word, y.word)) {
                    return false;
                }
                continue;
            }
            if (x.kind != y.kind) {
                return false;
            }
            switch (x.kind) {
                case NULL -> {
                    // equal
                }
                case BOOL -> {
                    if (x.bool != y.bool) {
                        return false;
                    }
                }
                case STRING -> {
                    if (!x.str.equals(y.str)) {
                        return false;
                    }
                }
                case ARRAY -> {
                    List<Member> cx = children(x);
                    List<Member> cy = children(y);
                    if (cx.size() != cy.size()) {
                        return false;
                    }
                    for (int i = cx.size() - 1; i >= 0; i--) {
                        todo.push(new Node[] {cx.get(i).node(), cy.get(i).node()});
                    }
                }
                case OBJECT -> {
                    List<Member> mx = children(x);
                    List<Member> my = children(y);
                    if (mx.size() != my.size()) {
                        return false;
                    }
                    int n = mx.size();
                    int same = 0;
                    while (same < n && mx.get(same).key().equals(my.get(same).key())) {
                        same++;
                    }
                    if (same == n) {
                        for (int i = n - 1; i >= 0; i--) {
                            todo.push(new Node[] {mx.get(i).node(), my.get(i).node()});
                        }
                        break;
                    }
                    Integer[] ox = order(mx);
                    Integer[] oy = order(my);
                    for (int i = 0; i < n; i++) {
                        if (!mx.get(ox[i]).key().equals(my.get(oy[i]).key())) {
                            return false;
                        }
                    }
                    for (int i = n - 1; i >= 0; i--) {
                        todo.push(new Node[] {mx.get(ox[i]).node(), my.get(oy[i]).node()});
                    }
                }
                default -> {
                    return false;
                }
            }
        }
        return true;
    }

    /** The member indices of {@code ms} sorted by key (UTF-16 units, as {@code strCompare}). */
    private static Integer[] order(List<Member> ms) {
        Integer[] o = new Integer[ms.size()];
        for (int i = 0; i < o.length; i++) {
            o[i] = i;
        }
        Arrays.sort(o, (p, q) -> ms.get(p).key().compareTo(ms.get(q).key()));
        return o;
    }

    // --- Materialising (JsonMapping.cpp:625-750) -----------------------------------------------------

    /** {@code json::makeView}: the view of the typed value {@code (typeId, payload)}. */
    public static Object makeView(int typeId, Object payload) {
        return Shapes.customJO(JsonValue.K_VIEW, typeId & 0xFFFFFFFFL, payload);
    }

    private static Object stringOf(String s, Object word) {
        return word != null ? word : Rt.fromJavaString(s);
    }

    private static Object sentinelObject(int type) {
        return JsonValue.objectForm(new Object[] {Rt.fromJavaString("$eco")},
                new Object[] {Rt.fromJavaString(sentinelText(type))});
    }

    /**
     * {@code json::valueOf}: the Value of the node {@code n}: a Value as itself, a scalar as its plain form, a
     * typed array or object as a view, a synthetic array (constructor arguments, a Dict pair) as one plain level.
     */
    public static Object valueOf(Node n) {
        switch (n.src) {
            case WORD -> {
                return n.word;
            }
            case TYPED, MAYBE_BOX -> {
                return makeView(n.slot.type(), n.slot.value());
            }
            case SENTINEL -> {
                return sentinelObject(n.slot.type());
            }
            case CTOR_CONTENTS, DICT_PAIR -> {
                return materializeLevel(n);
            }
            default -> {
                // a scalar
            }
        }
        return switch (n.kind) {
            case NULL -> JsonValue.NULL;
            case BOOL -> n.bool ? Boolean.TRUE : Boolean.FALSE;
            case INT -> JsonValue.makeInt(n.integer);
            case FLOAT -> JsonValue.makeFloat(n.number);
            case STRING -> stringOf(n.str, n.word);
            default -> JsonValue.NULL;
        };
    }

    /** {@code json::arrayIndexOf} (JsonValue.hpp): "0" to "4294967294" without leading zeros, or -1. */
    static long arrayIndexOf(String k) {
        int n = k.length();
        if (n == 0 || n > 10 || (n > 1 && k.charAt(0) == '0')) {
            return -1;
        }
        long v = 0;
        for (int i = 0; i < n; i++) {
            char c = k.charAt(i);
            if (c < '0' || c > '9') {
                return -1;
            }
            v = v * 10 + (c - '0');
        }
        return v > 4294967294L ? -1 : v;
    }

    /**
     * {@code materializeLevel}: the one level of the array or object node {@code n} as a plain form, whose
     * children are Values again. An object's members go in JavaScript's order: array-index keys first,
     * ascending (a Dict with String keys may have them), then the rest in their order; the keys are distinct.
     */
    static Object materializeLevel(Node n) {
        List<Member> kids = children(n);
        int m = kids.size();
        Object[] values = new Object[m];
        for (int i = 0; i < m; i++) {
            values[i] = valueOf(kids.get(i).node());
        }
        if (n.kind != Kind.OBJECT) {
            return JsonValue.arrayForm(values);
        }
        Object[] keys = new Object[m];
        long[] index = new long[m];
        boolean anyIndex = false;
        for (int i = 0; i < m; i++) {
            Member k = kids.get(i);
            keys[i] = stringOf(k.key(), null);
            index[i] = arrayIndexOf(k.key());
            anyIndex |= index[i] >= 0;
        }
        if (anyIndex) {
            List<Integer> indexed = new ArrayList<>();
            List<Integer> named = new ArrayList<>();
            for (int i = 0; i < m; i++) {
                (index[i] >= 0 ? indexed : named).add(i);
            }
            indexed.sort((p, q) -> Long.compare(index[p], index[q]));
            indexed.addAll(named);
            Object[] k2 = new Object[m];
            Object[] v2 = new Object[m];
            for (int j = 0; j < m; j++) {
                k2[j] = keys[indexed.get(j)];
                v2[j] = values[indexed.get(j)];
            }
            keys = k2;
            values = v2;
        }
        return JsonValue.objectForm(keys, values);
    }

    /**
     * {@code json::fromTyped}: the Value of the typed value {@code s} ({@code Json.Auto.encode}): a Value field as
     * itself; null, booleans, numbers and strings as their plain forms (NaN null); the sentinel as a plain
     * object; any other array or object as a view, after peeling the Maybe layers the mapping writes plainly.
     */
    public static Object fromTyped(Slot s) {
        return valueOf(nodeOfSlot(s));
    }

    /**
     * {@code json::expandView}: the one level of the view {@code view} as a plain array or object form whose
     * children are Values (a typed container a view of its own, anything else its plain form).
     */
    public static Object expandView(Object view) {
        Node n = nodeOfWord(view);
        if (n.src == Src.WORD) {
            return n.word;
        }
        if (n.src == Src.SCALAR) {
            return valueOf(n);
        }
        return materializeLevel(n);
    }

    // --- Writing (JsonWrite.cpp:135-188) -------------------------------------------------------------

    /**
     * {@code writeNodeTree}: writes the view {@code view} by walking it through the mapping's children,
     * {@code depth0} levels deep in the enclosing text, with {@code indent} (already clamped). Iterative.
     */
    public static void writeView(Object view, int indent, int depth0, StringBuilder out) {
        final class Frame {
            final List<Member> kids;
            final boolean obj;
            int i;

            Frame(Node n) {
                kids = children(n);
                obj = n.kind == Kind.OBJECT;
            }
        }
        ArrayList<Frame> stack = new ArrayList<>();
        Node cur = nodeOfWord(view);
        while (true) {
            switch (cur.kind) {
                case NULL, OTHER -> out.append("null");
                case BOOL -> out.append(cur.bool ? "true" : "false");
                case INT -> out.append(cur.integer);
                case FLOAT -> {
                    if (Double.isNaN(cur.number) || Double.isInfinite(cur.number)) {
                        out.append("null");
                    } else {
                        out.append(eco.runtime.JsNumber.toString(cur.number));
                    }
                }
                case STRING -> JsonWriter.writeString(cur.str, out);
                case ARRAY, OBJECT -> {
                    Frame f = new Frame(cur);
                    if (f.kids.isEmpty()) {
                        out.append(f.obj ? "{}" : "[]");
                    } else {
                        out.append(f.obj ? '{' : '[');
                        stack.add(f);
                    }
                }
            }
            while (true) {
                if (stack.isEmpty()) {
                    return;
                }
                Frame f = stack.get(stack.size() - 1);
                if (f.i == f.kids.size()) {
                    stack.remove(stack.size() - 1);
                    if (indent > 0) {
                        newline(out, indent, depth0 + stack.size());
                    }
                    out.append(f.obj ? '}' : ']');
                    continue;
                }
                if (f.i > 0) {
                    out.append(',');
                }
                if (indent > 0) {
                    newline(out, indent, depth0 + stack.size());
                }
                Member mem = f.kids.get(f.i++);
                if (f.obj) {
                    JsonWriter.writeString(mem.key(), out);
                    out.append(indent > 0 ? ": " : ":");
                }
                cur = mem.node();
                break;
            }
        }
    }

    private static void newline(StringBuilder out, int indent, int depth) {
        out.append('\n');
        out.repeat(' ', indent * depth);
    }

    // --- Json.Auto's unencodable parts (JsonExports.cpp:1238-1294) -----------------------------------

    private static final Map<Integer, String> UNENCODABLE = new HashMap<>();
    private static Object unencodableTable;

    /**
     * {@code unencodablePart}: the text of the first part of the type {@code type} that has no JSON (a
     * function, a kernel type, Dynamic, Witness, Type, Bytes, a type variable), or "" when every part has one.
     * Cached per registered table.
     */
    static synchronized String unencodablePart(int type) {
        TypeTable table = TypeGraph.table();
        if (unencodableTable != table) {
            UNENCODABLE.clear();
            unencodableTable = table;
        }
        String cached = UNENCODABLE.get(type);
        if (cached != null) {
            return cached;
        }
        ArrayList<Integer> todo = new ArrayList<>();
        ArrayList<Integer> seen = new ArrayList<>();
        todo.add(type);
        String found = "";
        while (!todo.isEmpty() && found.isEmpty()) {
            int id = todo.remove(todo.size() - 1);
            if (seen.contains(id)) {
                continue;
            }
            seen.add(id);
            if (!TypeGraph.valid(id)) {
                found = "a type variable";
                break;
            }
            int b = TypeGraph.builtinOf(id);
            if (b == TypeGraph.BUILTIN_JSON_VALUE) {
                continue;
            }
            int k = TypeGraph.kind(id);
            if (k == TypeTable.KIND_FUNCTION || k == TypeTable.KIND_POLYMORPHIC || b == TypeGraph.BUILTIN_DYNAMIC
                    || b == TypeGraph.BUILTIN_WITNESS || b == TypeGraph.BUILTIN_TYPE || b == TypeGraph.BUILTIN_BYTES
                    || TypeGraph.isOpaque(id)) {
                found = TypeGraph.typeText(id);
                break;
            }
            TypeTable t = TypeGraph.table();
            switch (k) {
                case TypeTable.KIND_LIST -> todo.add(t.listElem(id));
                case TypeTable.KIND_TUPLE -> {
                    for (int i = 0; i < t.tupleArity(id); i++) {
                        todo.add(TypeGraph.fieldType(t.tupleFirstField(id) + i));
                    }
                }
                case TypeTable.KIND_RECORD -> {
                    for (int i = 0; i < t.recordFieldCount(id); i++) {
                        todo.add(TypeGraph.fieldType(t.recordFirstField(id) + i));
                    }
                }
                case TypeTable.KIND_CUSTOM, TypeTable.KIND_WRAPPER, TypeTable.KIND_NULLABLE, TypeTable.KIND_TAGGED -> {
                    if (b == TypeTable.BUILTIN_ARRAY) {
                        todo.add(TypeGraph.arrayElemType(id));
                    } else if (b == TypeTable.BUILTIN_DICT) {
                        todo.add(TypeGraph.dictKeyType(id));
                        todo.add(TypeGraph.dictValueType(id));
                    } else if (b == TypeTable.BUILTIN_SET) {
                        todo.add(TypeGraph.dictKeyType(TypeGraph.setDictType(id)));
                    } else if (k == TypeTable.KIND_NULLABLE) {
                        todo.add(t.nullableFieldType(id));
                    } else {
                        int n = t.ctorCount(id);
                        for (int c = 0; c < n; c++) {
                            int ci = TypeGraph.ctorAt(id, c);
                            if (ci < 0) {
                                continue;
                            }
                            for (int f = 0; f < TypeGraph.ctorFieldCount(ci); f++) {
                                todo.add(TypeGraph.ctorFieldType(ci, f));
                            }
                        }
                    }
                }
                default -> {
                    // a primitive
                }
            }
        }
        UNENCODABLE.put(type, found);
        return found;
    }
}
