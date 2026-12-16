package eco.kernel.experimental.dynamic;

import eco.kernel.experimental.dynamic.JsonMapping.Member;
import eco.kernel.experimental.dynamic.JsonMapping.Node;
import eco.kernel.elm.json.ElmArrays;
import eco.kernel.elm.json.JsonValue;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.TypeTable;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Json.Auto's decoder ({@code Json.Auto.decoder}, a {@code json::kDecAuto} decoder node): a port of
 * elm-kernel/src/json/JsonExports.cpp:1033-1666 ({@code emitTape}, {@code valueOfTape},
 * {@code AutoDecode}, {@code decodeAutoTape}, {@code decodeAuto}) with the parts of the Dynamic builder
 * (runtime/src/allocator/DynamicBuilder.cpp, ElmCoreContainers.hpp) it uses.
 *
 * <p>A view of the decoder's own type gives its value back at once. Any other Value is read through the
 * mapping ({@link JsonMapping}) into a tape, a plain tree of JSON nodes, and the value is built from the tape
 * by the mapping's inverse, iteratively: an explicit list of operations as natively, so neither the nesting
 * depth nor a list's length uses the Java stack. Failures are Json.Decode errors with their field and index
 * path, wrapped from the inside out.
 *
 * <p>Values are built in the JVM's forms (D4): records in layout order, Customs with their tags, nullary
 * constructors as {@link NullCons}, {@code Nothing} as {@link Empty}, lists of {@link Cons}, tuples,
 * elm/core Arrays in {@code Array.fromList}'s shape ({@link ElmArrays}), Dicts as balanced red-black trees
 * ({@code dictFromSorted}), Sets around them.
 */
public final class AutoDecode {
    // --- The tape (JsonTape) ---------------------------------------------------------------------------

    enum TType { NULL, BOOL, INT, FLOAT, STRING, ARRAY, OBJECT }

    /** One tape node: a scalar, or an array (its elements) or object (its keys and member values). */
    static final class TNode {
        TType type = TType.NULL;
        boolean bool;
        long integer;
        double number;
        String text;
        /** STRING: the Elm String the text was read from, when there is one (else null). */
        Object word;
        final List<TNode> kids = new ArrayList<>();
        final List<String> keys = new ArrayList<>();

        int count() {
            return kids.size();
        }

        /** {@code Document::member}: the value of the first member named {@code name}, or null. */
        TNode member(String name) {
            for (int i = 0; i < keys.size(); i++) {
                if (keys.get(i).equals(name)) {
                    return kids.get(i);
                }
            }
            return null;
        }
    }

    /** {@code emitTape}: the tape of the node {@code root}, read through the mapping; Other as null. */
    static TNode emitTape(Node root) {
        record Frame(TNode out, List<Member> kids, int[] at) {}
        ArrayList<Frame> stack = new ArrayList<>();
        TNode top = null;
        Node cur = root;
        while (true) {
            TNode t = new TNode();
            boolean open = false;
            switch (cur.kind) {
                case NULL, OTHER -> t.type = TType.NULL;
                case BOOL -> {
                    t.type = TType.BOOL;
                    t.bool = cur.bool;
                }
                case INT -> {
                    t.type = TType.INT;
                    t.integer = cur.integer;
                }
                case FLOAT -> {
                    t.type = TType.FLOAT;
                    t.number = cur.number;
                }
                case STRING -> {
                    t.type = TType.STRING;
                    t.text = cur.str;
                    t.word = cur.word;
                }
                case ARRAY, OBJECT -> {
                    t.type = cur.kind == JsonMapping.Kind.OBJECT ? TType.OBJECT : TType.ARRAY;
                    open = true;
                }
            }
            if (stack.isEmpty()) {
                top = t;
            } else {
                stack.get(stack.size() - 1).out().kids.add(t);
            }
            if (open) {
                stack.add(new Frame(t, JsonMapping.children(cur), new int[1]));
            }
            cur = null;
            while (!stack.isEmpty()) {
                Frame f = stack.get(stack.size() - 1);
                if (f.at()[0] >= f.kids().size()) {
                    stack.remove(stack.size() - 1);
                    continue;
                }
                Member m = f.kids().get(f.at()[0]++);
                if (f.out().type == TType.OBJECT) {
                    f.out().keys.add(m.key());
                }
                cur = m.node();
                break;
            }
            if (cur == null) {
                return top;
            }
        }
    }

    /** {@code valueOfTape}: the plain Value of tape node {@code root} (objects keep the tape's member order). */
    static Object valueOfTape(TNode root) {
        record Frame(TNode in, Object[] out, int[] at) {}
        ArrayList<Frame> stack = new ArrayList<>();
        // Built bottom-up: a node's value is made once its children's are.
        stack.add(new Frame(root, new Object[root.count()], new int[1]));
        Object result = null;
        while (!stack.isEmpty()) {
            Frame f = stack.get(stack.size() - 1);
            TNode n = f.in();
            Object made;
            if (n.type == TType.ARRAY || n.type == TType.OBJECT) {
                if (f.at()[0] < n.count()) {
                    TNode c = n.kids.get(f.at()[0]);
                    if (c.type == TType.ARRAY || c.type == TType.OBJECT) {
                        stack.add(new Frame(c, new Object[c.count()], new int[1]));
                        continue;
                    }
                    f.out()[f.at()[0]++] = scalarValue(c);
                    continue;
                }
                if (n.type == TType.ARRAY) {
                    made = JsonValue.arrayForm(f.out());
                } else {
                    Object[] keys = new Object[n.keys.size()];
                    for (int i = 0; i < keys.length; i++) {
                        keys[i] = Rt.fromJavaString(n.keys.get(i));
                    }
                    made = JsonValue.objectForm(keys, f.out());
                }
            } else {
                made = scalarValue(n);
            }
            stack.remove(stack.size() - 1);
            if (stack.isEmpty()) {
                result = made;
            } else {
                Frame p = stack.get(stack.size() - 1);
                p.out()[p.at()[0]++] = made;
            }
        }
        return result;
    }

    /** A STRING node's Elm String: the value it was read from (no copy), else one made from its text. */
    private static Object stringValue(TNode n) {
        return n.word != null ? n.word : Rt.fromJavaString(n.text);
    }

    private static Object scalarValue(TNode n) {
        return switch (n.type) {
            case BOOL -> n.bool ? Boolean.TRUE : Boolean.FALSE;
            case INT -> JsonValue.makeInt(n.integer);
            case FLOAT -> JsonValue.makeFloat(n.number);
            case STRING -> stringValue(n);
            default -> JsonValue.NULL;
        };
    }

    // --- Results and errors (Json.Decode's, as elm/json's kernel builds them) ---------------------------

    private static Object ok(Object v) {
        return Shapes.custom(0, v);
    }

    /** {@code Ok} of the value at stack position {@code i}, in its kind (no box for an Int, Float or Char). */
    private Object okAt(int i) {
        return Shapes.custom(0, rowOf(i, 1));
    }

    private static Object err(Object e) {
        return Shapes.custom(1, e);
    }

    private static Object failureError(String message, Object value) {
        return Shapes.custom(3, Rt.fromJavaString(message), value);
    }

    // --- The decoder (JsonExports.cpp:1296-1666) -----------------------------------------------------

    /** One level of the path to a failure. */
    private record Step(boolean field, String name, long index) {}

    private enum OpKind { DECODE, END, SELECT, NOTHING, PUT_KEY, FIELD, INDEX, POP }

    private record Op(OpKind kind, TNode node, int type, String text, long index) {}

    private enum FrameKind { LIST, ARRAY, TUPLE, RECORD, CTOR, JUST, DICT, SET }

    /** An open container of the builder ({@code BasicBuilder::Frame}). */
    private static final class Frame {
        final FrameKind kind;
        final int type;
        final int base;
        int tag;
        SlotRow fields; // RECORD
        int selected = -1; // RECORD
        int keyType = TypeGraph.NO_TYPE; // DICT, SET

        Frame(FrameKind kind, int type, int base) {
            this.kind = kind;
            this.type = type;
            this.base = base;
        }
    }

    private final ArrayList<Op> ops = new ArrayList<>();
    private final ArrayList<Frame> frames = new ArrayList<>();
    /**
     * The values built so far, each a slot in its kind (a raw Int, Float or Char in {@link #bits}, else in
     * {@link #refs}): the native builder keeps slots, so a decoded primitive is never boxed.
     */
    private Object[] refs = new Object[16];
    private long[] bits = new long[16];
    private int[] kinds = new int[16];
    private int size;
    private final ArrayList<Step> path = new ArrayList<>();
    private String expecting;
    private TNode failNode;

    private AutoDecode() {}

    /**
     * {@code decodeAuto}: runs the Json.Auto decoder at the type {@code typeId} on the Value {@code value} and
     * returns the {@code Result}.
     */
    public static Object decodeAuto(int typeId, Object value) {
        // A view of the type itself: its value, at once (plans/json-value-native-representation.md step 5.6).
        if (JsonValue.classify(value) == JsonValue.Kind.VIEW
                && (int) ((Custom) value).getLong(0) == typeId) {
            return ok(((Custom) value).get(1));
        }
        String part = JsonMapping.unencodablePart(typeId);
        if (!part.isEmpty()) {
            return err(failureError("Json.Auto cannot decode " + TypeGraph.typeText(typeId) + ": it contains " + part,
                    value));
        }
        if (TypeGraph.builtinOf(typeId) == TypeGraph.BUILTIN_JSON_VALUE) {
            return ok(value);
        }
        TNode doc = emitTape(JsonMapping.nodeOfWord(value));
        return decodeTape(typeId, doc);
    }

    /** {@code decodeAutoTape}: builds {@code typeId} from the tape {@code doc}. */
    static Object decodeTape(int typeId, TNode doc) {
        AutoDecode ad = new AutoDecode();
        if (ad.run(doc, typeId)) {
            return ad.okAt(0);
        }
        // The failure at the failing node, wrapped in its path from the inside out.
        Object e = failureError("Expecting " + ad.expecting, valueOfTape(ad.failNode));
        for (int i = ad.path.size() - 1; i >= 0; i--) {
            Step st = ad.path.get(i);
            if (st.field()) {
                e = Shapes.custom(0, Rt.fromJavaString(st.name()), e);
            } else {
                e = Shapes.customJO(1, st.index(), e);
            }
        }
        return err(e);
    }

    private boolean run(TNode root, int type) {
        ops.add(new Op(OpKind.DECODE, root, type, null, 0));
        while (!ops.isEmpty()) {
            Op op = ops.remove(ops.size() - 1);
            boolean ok = true;
            switch (op.kind()) {
                case DECODE -> ok = decode(op.node(), op.type());
                case END -> end();
                case SELECT -> frames.get(frames.size() - 1).selected = (int) op.index();
                case NOTHING -> put(Empty.INSTANCE);
                case PUT_KEY -> put(Rt.fromJavaString(op.text()));
                case FIELD -> path.add(new Step(true, op.text(), 0));
                case INDEX -> path.add(new Step(false, null, op.index()));
                case POP -> path.remove(path.size() - 1);
            }
            if (!ok) {
                return false;
            }
        }
        if (!frames.isEmpty() || size != 1) {
            throw new IllegalStateException("Json.Auto decoder: unbalanced build");
        }
        return true;
    }

    private boolean fail(TNode node, String what) {
        expecting = what;
        failNode = node;
        return false;
    }

    private void push(OpKind k, TNode node, int type, String text, long index) {
        ops.add(new Op(k, node, type, text, index));
    }

    private void pushOp(OpKind k) {
        push(k, null, 0, null, 0);
    }

    /** Queues the decoding of {@code node} at {@code type} as element {@code i}. */
    private void element(TNode node, int type, long i) {
        pushOp(OpKind.POP);
        push(OpKind.DECODE, node, type, null, 0);
        push(OpKind.INDEX, null, 0, null, i);
    }

    /** Queues the elements of the array {@code arr} at {@code elem}, at most {@code count}, in order. */
    private void elements(TNode arr, int elem, int count) {
        int n = Math.min(count, arr.count());
        for (int i = n - 1; i >= 0; i--) {
            element(arr.kids.get(i), elem, i);
        }
    }

    // --- The builder -------------------------------------------------------------------------------------

    /** A finished value of the boxed kind (a Long, Double or ElmChar is taken raw): into the selected record field, or onto the stack. */
    private void put(Object v) {
        switch (Shapes.kindOf(v)) {
            case Shapes.KIND_INT -> putJ((Long) v);
            case Shapes.KIND_FLOAT -> putD((Double) v);
            case Shapes.KIND_CHAR -> putC(((ElmChar) v).code);
            default -> putSlot(Shapes.KIND_BOXED, v, 0L);
        }
    }

    private void putJ(long v) {
        putSlot(Shapes.KIND_INT, null, v);
    }

    private void putD(double v) {
        putSlot(Shapes.KIND_FLOAT, null, Double.doubleToRawLongBits(v));
    }

    private void putC(int v) {
        putSlot(Shapes.KIND_CHAR, null, v);
    }

    private void putSlot(int kind, Object ref, long raw) {
        if (!frames.isEmpty()) {
            Frame f = frames.get(frames.size() - 1);
            if (f.kind == FrameKind.RECORD) {
                if (f.selected < 0) {
                    throw new IllegalStateException("Json.Auto decoder: a record field without its slot");
                }
                setSlot(f.fields, f.selected, kind, ref, raw);
                f.selected = -1;
                return;
            }
        }
        if (size == refs.length) {
            int n = size * 2;
            refs = Arrays.copyOf(refs, n);
            bits = Arrays.copyOf(bits, n);
            kinds = Arrays.copyOf(kinds, n);
        }
        refs[size] = ref;
        bits[size] = raw;
        kinds[size] = kind;
        size++;
    }

    private static void setSlot(SlotRow row, int i, int kind, Object ref, long raw) {
        switch (kind) {
            case Shapes.KIND_INT -> row.setJ(i, raw);
            case Shapes.KIND_FLOAT -> row.setD(i, Double.longBitsToDouble(raw));
            case Shapes.KIND_CHAR -> row.setC(i, (int) raw);
            default -> row.set(i, ref);
        }
    }

    /** The {@code n} stack slots from {@code from} as a row. */
    private SlotRow rowOf(int from, int n) {
        SlotRow row = new SlotRow(n);
        for (int i = 0; i < n; i++) {
            setSlot(row, i, kinds[from + i], refs[from + i], bits[from + i]);
        }
        return row;
    }

    private void begin(Frame f) {
        frames.add(f);
    }

    /** {@code BasicBuilder::end}: closes the top container and puts its value. */
    private void end() {
        Frame f = frames.remove(frames.size() - 1);
        int base = f.base;
        int n = size - base;
        Object built;
        switch (f.kind) {
            case LIST -> {
                Object l = Empty.INSTANCE;
                for (int i = size - 1; i >= base; i--) {
                    l = switch (kinds[i]) {
                        case Shapes.KIND_INT -> Shapes.cons(bits[i], l);
                        case Shapes.KIND_FLOAT -> Shapes.cons(Double.longBitsToDouble(bits[i]), l);
                        case Shapes.KIND_CHAR -> Shapes.consChar((int) bits[i], l);
                        default -> Shapes.cons(refs[i], l);
                    };
                }
                built = l;
            }
            case ARRAY -> {
                JsArrays.Builder b = new JsArrays.Builder(n);
                for (int i = base; i < size; i++) {
                    switch (kinds[i]) {
                        case Shapes.KIND_INT -> b.addLong(bits[i]);
                        case Shapes.KIND_FLOAT -> b.addDouble(Double.longBitsToDouble(bits[i]));
                        case Shapes.KIND_CHAR -> b.addChar((int) bits[i]);
                        default -> b.add(refs[i]);
                    }
                }
                built = ElmArrays.fromJsArray(b.build());
            }
            case TUPLE -> built = Shapes.tuple(rowOf(base, n));
            case RECORD -> built = Shapes.record(f.fields); // every field set; none gives Empty
            case CTOR, JUST -> built = Shapes.custom(f.tag, rowOf(base, n));
            case DICT, SET -> built = dictOrSet(f, base, n);
            default -> throw new IllegalStateException();
        }
        for (int i = base; i < size; i++) {
            refs[i] = null;
        }
        size = base;
        put(built);
    }

    /**
     * A Dict (key, value, ...) or Set (keys) of the stack slots {@code [base, base + n)}: sorted by key with
     * elm/core's {@code compare}, stably, so that of equal keys the last given stays last and is kept
     * (Dict.fromList's last-wins); then a balanced red-black tree ({@code dictFromSorted}); a Set's Dict holds
     * units and is wrapped in the Set's constructor. Keys and values stay in their kinds.
     */
    private Object dictOrSet(Frame f, int base, int n) {
        boolean isDict = f.kind == FrameKind.DICT;
        int stride = isDict ? 2 : 1;
        int entries = n / stride;
        Integer[] order = new Integer[entries];
        for (int i = 0; i < entries; i++) {
            order[i] = i;
        }
        Arrays.sort(order, (a, b) -> cmpKeys(base + a * stride, base + b * stride));
        List<Integer> kept = new ArrayList<>();
        for (int j = 0; j < entries; j++) {
            if (j + 1 < entries && cmpKeys(base + order[j] * stride, base + order[j + 1] * stride) == 0) {
                continue;
            }
            kept.add(base + order[j] * stride);
        }
        Object dict = kept.isEmpty() ? DICT_EMPTY : build(kept, isDict, 0, kept.size(), 0, redDepth(kept.size()));
        if (isDict) {
            return dict;
        }
        int setCtor = TypeGraph.ctorAt(f.type, 0);
        return Shapes.custom(setCtor >= 0 ? TypeGraph.table().ctorTag(setCtor) : 0, dict);
    }

    /** elm/core's {@code compare} of the keys at stack positions {@code i} and {@code j} (one key type: one kind). */
    private int cmpKeys(int i, int j) {
        int k = kinds[i];
        if (k != kinds[j]) {
            return Structural.cmp(boxedAt(i), boxedAt(j));
        }
        return switch (k) {
            case Shapes.KIND_INT -> Long.compare(bits[i], bits[j]);
            case Shapes.KIND_FLOAT -> Structural.compareFloat(Double.longBitsToDouble(bits[i]),
                    Double.longBitsToDouble(bits[j]));
            case Shapes.KIND_CHAR -> Integer.compare((int) bits[i], (int) bits[j]);
            default -> Structural.cmp(refs[i], refs[j]);
        };
    }

    /** The slot at {@code i} boxed: only for keys of mixed kinds, which a well-typed Dict never has. */
    private Object boxedAt(int i) {
        return switch (kinds[i]) {
            case Shapes.KIND_INT -> Long.valueOf(bits[i]);
            case Shapes.KIND_FLOAT -> Double.valueOf(Double.longBitsToDouble(bits[i]));
            case Shapes.KIND_CHAR -> ElmChar.of((int) bits[i]);
            default -> refs[i];
        };
    }

    /** The depth whose nodes are Red ({@code dictFromSorted}): the deepest level when the tree is not perfect. */
    private static int redDepth(int n) {
        int maxDepth = 0;
        while ((2L << maxDepth) <= n) {
            maxDepth++;
        }
        boolean perfect = ((2L << maxDepth) - 1) == n;
        return (perfect || maxDepth == 0) ? -1 : maxDepth;
    }

    /** {@code dictBuild} over the kept entries (stack positions of their keys), keys and values in their kinds. */
    private Object build(List<Integer> at, boolean isDict, int lo, int hi, int depth, int redDepth) {
        if (lo >= hi) {
            return DICT_EMPTY;
        }
        int mid = lo + (hi - lo) / 2;
        Object left = build(at, isDict, lo, mid, depth + 1, redDepth);
        Object right = build(at, isDict, mid + 1, hi, depth + 1, redDepth);
        int k = at.get(mid);
        SlotRow row = new SlotRow(5);
        row.set(0, depth == redDepth ? RED : BLACK);
        setSlot(row, 1, kinds[k], refs[k], bits[k]);
        if (isDict) {
            setSlot(row, 2, kinds[k + 1], refs[k + 1], bits[k + 1]);
        } else {
            row.set(2, Empty.INSTANCE);
        }
        row.set(3, left);
        row.set(4, right);
        return Shapes.custom(CTOR_DICT_NODE, row);
    }

    /** elm/core's {@code RBEmpty_elm_builtin}: the null-cons constant of declaration index 1 (HEAP_044). */
    private static final Object DICT_EMPTY = NullCons.of(1);
    private static final Object RED = NullCons.of(0);
    private static final Object BLACK = NullCons.of(1);
    private static final int CTOR_DICT_NODE = 0xFFFF;

    // --- Decoding by type ------------------------------------------------------------------------------

    private boolean decode(TNode n, int type) {
        if (!TypeGraph.valid(type)) {
            return fail(n, "a value of a known type");
        }
        int bi = TypeGraph.builtinOf(type);
        if (bi == TypeGraph.BUILTIN_JSON_VALUE) {
            put(valueOfTape(n));
            return true;
        }
        TypeTable t = TypeGraph.table();
        switch (t.kind(type)) {
            case TypeTable.KIND_PRIMITIVE -> {
                return decodePrim(n, t.primKind(type));
            }
            case TypeTable.KIND_LIST -> {
                if (n.type != TType.ARRAY) {
                    return fail(n, "a LIST");
                }
                begin(new Frame(FrameKind.LIST, type, size));
                pushOp(OpKind.END);
                elements(n, t.listElem(type), n.count());
                return true;
            }
            case TypeTable.KIND_TUPLE -> {
                int arity = t.tupleArity(type);
                if (n.type != TType.ARRAY) {
                    return fail(n, "an ARRAY");
                }
                if (n.count() < arity) {
                    return fail(n, "a LONGER array. Need index " + n.count() + " but only see " + n.count()
                            + " entries");
                }
                begin(new Frame(FrameKind.TUPLE, type, size));
                pushOp(OpKind.END);
                for (int i = arity - 1; i >= 0; i--) {
                    element(n.kids.get(i), TypeGraph.fieldType(t.tupleFirstField(type) + i), i);
                }
                return true;
            }
            case TypeTable.KIND_RECORD -> {
                return decodeRecord(n, type, t);
            }
            case TypeTable.KIND_CUSTOM, TypeTable.KIND_WRAPPER, TypeTable.KIND_NULLABLE, TypeTable.KIND_TAGGED -> {
                return decodeCustom(n, type, bi);
            }
            default -> {
                return fail(n, "a value of a type Json.Auto can decode");
            }
        }
    }

    private boolean decodePrim(TNode n, int prim) {
        switch (prim) {
            case TypeTable.PRIM_INT -> {
                if (n.type == TType.INT) {
                    putJ(n.integer);
                    return true;
                }
                if (n.type == TType.FLOAT && (n.number == 0.0 || JsonValue.floatIsInt(n.number))) {
                    putJ(n.number == 0.0 ? 0 : (long) n.number);
                    return true;
                }
                return fail(n, "an INT");
            }
            case TypeTable.PRIM_FLOAT -> {
                if (n.type == TType.INT) {
                    putD((double) n.integer);
                    return true;
                }
                if (n.type == TType.FLOAT) {
                    putD(n.number);
                    return true;
                }
                if (n.type == TType.NULL) {
                    putD(Double.NaN);
                    return true;
                }
                return fail(n, "a FLOAT");
            }
            case TypeTable.PRIM_CHAR -> {
                if (n.type == TType.STRING) {
                    String u = n.text;
                    if (u.length() == 1) {
                        putC(u.charAt(0));
                        return true;
                    }
                    if (u.length() == 2 && Character.isHighSurrogate(u.charAt(0))
                            && Character.isLowSurrogate(u.charAt(1))) {
                        putC(u.codePointAt(0));
                        return true;
                    }
                }
                return fail(n, "a CHAR (a string of one character)");
            }
            case TypeTable.PRIM_BOOL -> {
                if (n.type == TType.BOOL) {
                    put(n.bool ? Boolean.TRUE : Boolean.FALSE);
                    return true;
                }
                return fail(n, "a BOOL");
            }
            case TypeTable.PRIM_STRING -> {
                if (n.type == TType.STRING) {
                    put(stringValue(n));
                    return true;
                }
                return fail(n, "a STRING");
            }
            case TypeTable.PRIM_UNIT -> {
                if (n.type == TType.NULL) {
                    put(Empty.INSTANCE);
                    return true;
                }
                return fail(n, "null");
            }
            default -> {
                return fail(n, "a value");
            }
        }
    }

    private boolean decodeRecord(TNode n, int type, TypeTable t) {
        if (n.type != TType.OBJECT) {
            return fail(n, "an OBJECT");
        }
        int nf = t.recordFieldCount(type);
        String[] names = new String[nf];
        int[] slots = new int[nf];
        int[] types = new int[nf];
        TNode[] members = new TNode[nf];
        for (int k = 0; k < nf; k++) {
            int slot = t.recordSlotInNameOrder(type, k);
            String name = TypeGraph.fieldName(t.recordFirstField(type) + slot);
            names[k] = name != null ? name : "";
            slots[k] = slot;
            types[k] = TypeGraph.fieldType(t.recordFirstField(type) + slot);
            members[k] = n.member(names[k]);
        }
        for (int k = 0; k < nf; k++) {
            if (members[k] == null && TypeGraph.builtinOf(types[k]) != TypeTable.BUILTIN_MAYBE) {
                return fail(n, "an OBJECT with a field named `" + names[k] + "`");
            }
        }
        Frame f = new Frame(FrameKind.RECORD, type, size);
        f.fields = new SlotRow(nf);
        begin(f);
        pushOp(OpKind.END);
        for (int k = nf - 1; k >= 0; k--) {
            pushOp(OpKind.POP);
            if (members[k] == null) {
                push(OpKind.NOTHING, n, types[k], null, 0);
            } else {
                push(OpKind.DECODE, members[k], types[k], null, 0);
            }
            push(OpKind.SELECT, n, 0, null, slots[k]);
            push(OpKind.FIELD, null, 0, names[k], 0);
        }
        return true;
    }

    private boolean decodeCustom(TNode n, int type, int bi) {
        if (bi == TypeTable.BUILTIN_MAYBE) {
            int payload = JsonMapping.maybePayloadType(type);
            int justTag = justTag(type);
            if (JsonMapping.bracketsPayload(payload)) {
                if (n.type != TType.ARRAY || n.count() > 1) {
                    return fail(n, "an ARRAY of at most one element ([] for Nothing, [x] for Just x)");
                }
                if (n.count() == 0) {
                    put(Empty.INSTANCE);
                    return true;
                }
                Frame f = new Frame(FrameKind.JUST, type, size);
                f.tag = justTag;
                begin(f);
                pushOp(OpKind.END);
                element(n.kids.get(0), payload, 0);
                return true;
            }
            if (n.type == TType.NULL) {
                put(Empty.INSTANCE);
                return true;
            }
            Frame f = new Frame(FrameKind.JUST, type, size);
            f.tag = justTag;
            begin(f);
            pushOp(OpKind.END);
            push(OpKind.DECODE, n, payload, null, 0);
            return true;
        }
        if (bi == TypeTable.BUILTIN_DICT) {
            int kt = TypeGraph.dictKeyType(type);
            int vt = TypeGraph.dictValueType(type);
            if (TypeGraph.isPrim(kt, TypeTable.PRIM_STRING)) {
                if (n.type != TType.OBJECT) {
                    return fail(n, "an OBJECT");
                }
                begin(new Frame(FrameKind.DICT, type, size));
                pushOp(OpKind.END);
                for (int i = n.count() - 1; i >= 0; i--) {
                    pushOp(OpKind.POP);
                    push(OpKind.DECODE, n.kids.get(i), vt, null, 0);
                    push(OpKind.PUT_KEY, n, 0, n.keys.get(i), 0);
                    push(OpKind.FIELD, null, 0, n.keys.get(i), 0);
                }
                return true;
            }
            if (n.type != TType.ARRAY) {
                return fail(n, "an ARRAY of [key, value] pairs");
            }
            begin(new Frame(FrameKind.DICT, type, size));
            pushOp(OpKind.END);
            for (int i = n.count() - 1; i >= 0; i--) {
                TNode p = n.kids.get(i);
                if (p.type != TType.ARRAY || p.count() < 2) {
                    path.add(new Step(false, null, i));
                    return fail(p, "an ARRAY of two elements, a key and a value");
                }
                pushOp(OpKind.POP);
                element(p.kids.get(1), vt, 1);
                element(p.kids.get(0), kt, 0);
                push(OpKind.INDEX, null, 0, null, i);
            }
            return true;
        }
        if (bi == TypeTable.BUILTIN_SET) {
            if (n.type != TType.ARRAY) {
                return fail(n, "an ARRAY");
            }
            begin(new Frame(FrameKind.SET, type, size));
            pushOp(OpKind.END);
            elements(n, TypeGraph.dictKeyType(TypeGraph.setDictType(type)), n.count());
            return true;
        }
        if (bi == TypeTable.BUILTIN_ARRAY) {
            if (n.type != TType.ARRAY) {
                return fail(n, "an ARRAY");
            }
            begin(new Frame(FrameKind.ARRAY, type, size));
            pushOp(OpKind.END);
            elements(n, TypeGraph.arrayElemType(type), n.count());
            return true;
        }
        // Any other custom type: {"tag": name} and its "contents" (decision O1).
        if (n.type != TType.OBJECT) {
            return fail(n, "an OBJECT with a field named `tag`");
        }
        TNode tagNode = n.member("tag");
        if (tagNode == null || tagNode.type != TType.STRING) {
            return fail(n, "an OBJECT with a field named `tag`");
        }
        String tag = tagNode.text;
        int ctor = -1;
        int nc = TypeGraph.ctorCount(type);
        for (int i = 0; i < nc && ctor < 0; i++) {
            int c = TypeGraph.ctorAt(type, i);
            String name = TypeGraph.ctorName(c);
            if (c >= 0 && name != null && tag.equals(name)) {
                ctor = c;
            }
        }
        if (ctor < 0) {
            StringBuilder names = new StringBuilder();
            for (int i = 0; i < nc; i++) {
                int c = TypeGraph.ctorAt(type, i);
                String name = TypeGraph.ctorName(c);
                if (c < 0 || name == null) {
                    continue;
                }
                if (!names.isEmpty()) {
                    names.append(", ");
                }
                names.append(name);
            }
            path.add(new Step(true, "tag", 0));
            return fail(tagNode, "one of the tags " + names);
        }
        int nargs = TypeGraph.ctorFieldCount(ctor);
        int ctorTag = TypeGraph.table().ctorTag(ctor);
        if (nargs == 0) {
            put(NullCons.of(ctorTag));
            return true;
        }
        TNode contents = n.member("contents");
        if (contents == null) {
            return fail(n, "an OBJECT with a field named `contents`");
        }
        Frame f = new Frame(FrameKind.CTOR, type, size);
        f.tag = ctorTag;
        begin(f);
        pushOp(OpKind.END);
        pushOp(OpKind.POP);
        if (nargs == 1) {
            push(OpKind.DECODE, contents, TypeGraph.ctorFieldType(ctor, 0), null, 0);
        } else {
            if (contents.type != TType.ARRAY || contents.count() < nargs) {
                path.add(new Step(true, "contents", 0));
                return fail(contents, "an ARRAY of " + nargs + " elements");
            }
            for (int i = nargs - 1; i >= 0; i--) {
                element(contents.kids.get(i), TypeGraph.ctorFieldType(ctor, i), i);
            }
        }
        push(OpKind.FIELD, null, 0, "contents", 0);
        return true;
    }

    /** The tag of the Maybe type's {@code Just} (its constructor with one field); 0 by default. */
    private static int justTag(int type) {
        int n = TypeGraph.ctorCount(type);
        for (int i = 0; i < n; i++) {
            int c = TypeGraph.ctorAt(type, i);
            if (c >= 0 && TypeGraph.ctorFieldCount(c) == 1) {
                return TypeGraph.table().ctorTag(c);
            }
        }
        return 0;
    }
}
