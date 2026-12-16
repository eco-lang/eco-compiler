package eco.kernel.experimental.dynamic;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.ListCursor;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Shape;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.TypeTable;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

/**
 * The one-level walker over values by type: a port of runtime/src/allocator/TypeGraph.cpp's {@code view},
 * {@code child}, {@code childName} and the List, Array and Dict cursors (:84-517) onto the JVM's value model
 * (D4).
 *
 * <p>A native slot is a word, its slot kind (0 boxed, 1 Int, 2 Float, 3 Char) and its type; a {@link Slot} is
 * the same: a raw Int, Float or Char is held in its bits with its kind, read from a shape slot, list head or
 * array element by its kind (no box), and a {@code Long}, {@code Double} or {@link ElmChar} handed in boxed
 * (D4) is taken raw. The forms the JVM profile never builds (an erased Wrapper, a Nullable type, a Tagged union:
 * test/jvm/eco-jvm-profile.json) read as {@link Form#INVALID}, except a Wrapper, which is read as natively.
 *
 * <p>Cursors are replaced by methods that collect a container's elements into a list, in the cursors' order;
 * nothing here recurses with the size of a value.
 */
public final class Walker {
    private Walker() {}

    /**
     * A value in its slot kind and its type ({@code tg::Slot}): {@link #kind} 0 with {@link #ref}, or 1, 2, 3
     * with {@link #bits} (the Int, the Float's raw bits, the code point). Immutable.
     */
    public static final class Slot {
        private final Object ref;
        private final int type;
        private final int kind;
        private final long bits;

        private Slot(Object ref, int type, int kind, long bits) {
            this.ref = ref;
            this.type = type;
            this.kind = kind;
            this.bits = bits;
        }

        /** A value and its type; a Long, Double or ElmChar is taken as the raw slot it stands for. */
        public Slot(Object value, int type) {
            this.type = type;
            int k = kindOf(value);
            this.kind = k;
            this.ref = k == 0 ? value : null;
            this.bits = switch (k) {
                case 1 -> (Long) value;
                case 2 -> Double.doubleToRawLongBits((Double) value);
                case 3 -> ((ElmChar) value).code;
                default -> 0L;
            };
        }

        /** A raw slot of kind {@code kind} (1, 2, 3). */
        public static Slot raw(int kind, long bits, int type) {
            return new Slot(null, type, kind, bits);
        }

        /** Slot {@code i} of a shape, read in its kind. */
        public static Slot of(Shape s, int i, int type) {
            return switch (s.kind(i)) {
                case 1 -> raw(1, s.getLong(i), type);
                case 2 -> raw(2, Double.doubleToRawLongBits(s.getDouble(i)), type);
                case 3 -> raw(3, s.getChar(i), type);
                default -> new Slot(s.get(i), type, 0, 0L);
            };
        }

        /** The head of a list cell, read in its kind. */
        public static Slot head(Cons c, int type) {
            return switch (c.headKind()) {
                case 1 -> raw(1, c.headLong(), type);
                case 2 -> raw(2, Double.doubleToRawLongBits(c.headDouble()), type);
                case 3 -> raw(3, c.headChar(), type);
                default -> new Slot(c.head(), type, 0, 0L);
            };
        }

        /** The element at a list cursor's position, in its kind (as {@link #head(Cons, int)}). */
        public static Slot head(ListCursor c, int type) {
            return switch (c.headKind()) {
                case 1 -> raw(1, c.headLong(), type);
                case 2 -> raw(2, Double.doubleToRawLongBits(c.headDouble()), type);
                case 3 -> raw(3, c.headChar(), type);
                default -> new Slot(c.head(), type, 0, 0L);
            };
        }

        /** This value at another type. */
        public Slot at(int newType) {
            return new Slot(ref, newType, kind, bits);
        }

        public int type() {
            return type;
        }

        /** The slot kind: 0 boxed, 1 Int, 2 Float, 3 Char. */
        public int kind() {
            return kind;
        }

        /** The raw value when {@link #kind} is primitive. */
        public long bits() {
            return bits;
        }

        /** The value when {@link #kind} is 0, else null. */
        public Object ref() {
            return ref;
        }

        /**
         * The value, boxed when primitive: only for a consumer whose contract is an {@code Object} (a
         * {@code Json} view payload, the boxed {@code unsafeValue} root); the walkers never call it on a
         * primitive.
         */
        public Object value() {
            return switch (kind) {
                case 1 -> Long.valueOf(bits);
                case 2 -> Double.valueOf(Double.longBitsToDouble(bits));
                case 3 -> ElmChar.of((int) bits);
                default -> ref;
            };
        }
    }

    /** {@code tg::Form}. */
    public enum Form { PRIM, LIST, TUPLE, RECORD, CTOR, DICT, SET, ARRAY, OPAQUE, FUNCTION, VAR, INVALID }

    /** {@code tg::View}: a value classified by {@link #view}. */
    public static final class View {
        public Form form = Form.INVALID;
        /** The value (after peeling a Hashed wrapper). */
        public Slot slot;
        /** CTOR: the constructor's name. */
        public String ctorName;
        /** TUPLE, RECORD, CTOR: the number of children. */
        public int count;
        /** TUPLE, RECORD, CTOR with an object: the object whose slots are the children. */
        public Object obj;
        /** CTOR with {@link #obj}: the constructor (an index in the table's ctors). */
        public int ctor = -1;
        /** CTOR without {@link #obj} and one child: that child. */
        public Slot inner;
        /** DICT: the tree; SET: its Dict's tree; ARRAY: the Array. */
        public Object container;
        public int keyType = TypeGraph.NO_TYPE;
        public int valueType = TypeGraph.NO_TYPE;
        public int elemType = TypeGraph.NO_TYPE;
    }

    /** The native slot kind {@code v} stands for: Long 1, Double 2, ElmChar 3, anything else 0 (boxed). */
    public static int kindOf(Object v) {
        if (v instanceof Long) {
            return 1;
        }
        if (v instanceof Double) {
            return 2;
        }
        if (v instanceof ElmChar) {
            return 3;
        }
        return 0;
    }

    /** Whether {@code v} is what natively is an embedded constant word. */
    static boolean isConstant(Object v) {
        return v == Empty.INSTANCE || v instanceof NullCons || v instanceof Boolean;
    }

    // --- eco/system's Hash.Hashed (HEAP_089), read as its value (a slot in its kind) ---------------------

    private static Slot hashedSlot(eco.kernel.system.Hashed h, int type) {
        return h.kind == 0 ? new Slot(h.ref, type, 0, 0L) : Slot.raw(h.kind, h.bits, type);
    }

    // --- view (TypeGraph.cpp:262-412) ---------------------------------------------------------------------

    private static void setDictTypes(View v, int dictType) {
        int n = TypeGraph.dictNodeCtor(dictType);
        if (n >= 0) {
            v.keyType = TypeGraph.ctorFieldType(n, 1);
            v.valueType = TypeGraph.ctorFieldType(n, 2);
        }
    }

    /** {@code viewCustom}: a value of a Custom-kind type whose builtin kind is {@code b}. */
    private static View viewCustom(Slot s, int b) {
        View v = new View();
        v.slot = s;
        Object x = s.ref();
        int type = s.type();
        switch (b) {
            case TypeTable.BUILTIN_DICT -> {
                v.form = Form.DICT;
                v.container = x;
                setDictTypes(v, type);
                return v;
            }
            case TypeTable.BUILTIN_SET -> {
                // Set_elm_builtin dict: a Custom of one boxed field holding the Dict.
                Custom c = x instanceof Custom cc ? cc : null;
                int ci = c != null ? TypeGraph.findCtor(type, c.tag()) : -1;
                if (ci < 0 || TypeGraph.ctorFieldCount(ci) != 1 || c.arity() != 1
                        || c.kind(0) != 0) {
                    return v;
                }
                v.form = Form.SET;
                v.container = c.get(0);
                setDictTypes(v, TypeGraph.ctorFieldType(ci, 0));
                return v;
            }
            case TypeTable.BUILTIN_ARRAY -> {
                if (!(x instanceof Custom c) || c.arity() != 4) {
                    return v;
                }
                v.form = Form.ARRAY;
                v.container = x;
                v.elemType = TypeGraph.arrayElemType(type);
                return v;
            }
            default -> {
                // not a container
            }
        }
        if (isConstant(x)) {
            // A nullary constructor: a null-cons word carries its tag (HEAP_044); the Empty constant carries
            // none, so it is the type's first nullary constructor (Maybe's Nothing, HEAP_010).
            int found = -1;
            if (x instanceof NullCons nc) {
                found = TypeGraph.findCtor(type, nc.tag);
            } else if (x == Empty.INSTANCE) {
                int n = TypeGraph.ctorCount(type);
                for (int i = 0; i < n && found < 0; i++) {
                    int c = TypeGraph.ctorAt(type, i);
                    if (c >= 0 && TypeGraph.ctorFieldCount(c) == 0) {
                        found = c;
                    }
                }
            }
            if (found < 0) {
                return v;
            }
            v.form = Form.CTOR;
            v.ctorName = TypeGraph.ctorName(found);
            return v;
        }
        if (!(x instanceof Custom c)) {
            return v;
        }
        int ci = TypeGraph.findCtor(type, c.tag());
        if (ci < 0 || TypeGraph.ctorFieldCount(ci) != c.arity()) {
            return v;
        }
        v.form = Form.CTOR;
        v.ctorName = TypeGraph.ctorName(ci);
        v.obj = c;
        v.ctor = ci;
        v.count = c.arity();
        return v;
    }

    /** {@code tg::view}: classifies {@code s}; a type outside the table gives {@link Form#VAR}. */
    public static View view(Slot s) {
        View v = new View();
        v.slot = s;
        while (true) {
            int type = s.type();
            if (!TypeGraph.valid(type)) {
                v.form = Form.VAR;
                return v;
            }
            TypeTable t = TypeGraph.table();
            Object x = s.ref();
            switch (t.kind(type)) {
                case TypeTable.KIND_PRIMITIVE -> {
                    v.form = Form.PRIM;
                    return v;
                }
                case TypeTable.KIND_LIST -> {
                    v.form = Form.LIST;
                    v.elemType = t.listElem(type);
                    return v;
                }
                case TypeTable.KIND_FUNCTION -> {
                    v.form = Form.FUNCTION;
                    return v;
                }
                case TypeTable.KIND_POLYMORPHIC -> {
                    v.form = Form.VAR;
                    return v;
                }
                case TypeTable.KIND_TUPLE -> {
                    int arity = t.tupleArity(type);
                    if (!((x instanceof Tuple2 && arity == 2) || (x instanceof Tuple3 && arity == 3))) {
                        return v;
                    }
                    v.form = Form.TUPLE;
                    v.obj = x;
                    v.count = arity;
                    return v;
                }
                case TypeTable.KIND_RECORD -> {
                    v.form = Form.RECORD;
                    if (isConstant(x)) {
                        return v; // the empty record
                    }
                    if (!(x instanceof Record r)) {
                        v.form = Form.INVALID;
                        return v;
                    }
                    v.obj = r;
                    v.count = Math.min(r.arity(), t.recordFieldCount(type));
                    return v;
                }
                case TypeTable.KIND_CUSTOM -> {
                    int b = TypeGraph.builtinOf(type);
                    if (b == TypeGraph.BUILTIN_JSON_VALUE || b == TypeGraph.BUILTIN_DYNAMIC
                            || b == TypeGraph.BUILTIN_WITNESS || b == TypeGraph.BUILTIN_TYPE
                            || b == TypeGraph.BUILTIN_BYTES || TypeGraph.isOpaque(type) || t.ctorCount(type) == 0) {
                        v.form = Form.OPAQUE;
                        return v;
                    }
                    if (x instanceof eco.kernel.system.Hashed h) {
                        // eco/system's Hash.Hashed (HEAP_089) is read as its value.
                        int hc = t.ctorCount(type) == 1 ? TypeGraph.ctorAt(type, 0) : -1;
                        if (hc < 0 || TypeGraph.ctorFieldCount(hc) != 1) {
                            v.form = Form.OPAQUE;
                            return v;
                        }
                        s = hashedSlot(h, TypeGraph.ctorFieldType(hc, 0));
                        v.slot = s;
                        continue;
                    }
                    return viewCustom(s, b);
                }
                case TypeTable.KIND_WRAPPER -> {
                    // An erased wrapper (MONO_031): the value is the one constructor's field.
                    int c = t.ctorCount(type) == 1 ? TypeGraph.ctorAt(type, 0) : -1;
                    if (c < 0 || TypeGraph.ctorFieldCount(c) != 1) {
                        return v;
                    }
                    if (TypeGraph.builtinOf(type) == TypeTable.BUILTIN_SET) {
                        v.form = Form.SET;
                        v.container = x;
                        setDictTypes(v, TypeGraph.ctorFieldType(c, 0));
                        return v;
                    }
                    v.form = Form.CTOR;
                    v.ctorName = TypeGraph.ctorName(c);
                    v.count = 1;
                    v.inner = s.at(TypeGraph.ctorFieldType(c, 0));
                    return v;
                }
                default -> {
                    // Nullable and Tagged forms do not exist under the JVM profile.
                    return v;
                }
            }
        }
    }

    /** {@code tg::child}: child {@code i} of a TUPLE, RECORD or CTOR view; {@code i < v.count}. */
    public static Slot child(View v, int i) {
        if (i < 0 || i >= v.count) {
            return new Slot(null, TypeGraph.NO_TYPE);
        }
        if (v.obj == null) {
            return v.inner;
        }
        TypeTable t = TypeGraph.table();
        switch (v.form) {
            case TUPLE -> {
                int ff = t.tupleFirstField(v.slot.type());
                return Slot.of((Shape) v.obj, i, TypeGraph.fieldType(ff + i));
            }
            case RECORD -> {
                Record r = (Record) v.obj;
                int slot = t.recordSlotInNameOrder(v.slot.type(), i);
                int ff = t.recordFirstField(v.slot.type());
                return Slot.of(r, slot, TypeGraph.fieldType(ff + slot));
            }
            case CTOR -> {
                Custom c = (Custom) v.obj;
                return Slot.of(c, i, TypeGraph.ctorFieldType(v.ctor, i));
            }
            default -> {
                return new Slot(null, TypeGraph.NO_TYPE);
            }
        }
    }

    /** {@code tg::childName}: the name of child {@code i} of a RECORD view (field-name order), or null. */
    public static String childName(View v, int i) {
        if (v.form != Form.RECORD || i < 0 || i >= v.count || !TypeGraph.valid(v.slot.type())) {
            return null;
        }
        TypeTable t = TypeGraph.table();
        int slot = t.recordSlotInNameOrder(v.slot.type(), i);
        return TypeGraph.fieldName(t.recordFirstField(v.slot.type()) + slot);
    }

    // --- Cursors (TypeGraph.cpp:436-517) ------------------------------------------------------------------

    /** The elements of a LIST view, in order ({@code tg::ListCursor}). */
    public static List<Slot> listElements(View v) {
        List<Slot> out = new ArrayList<>();
        // A ListCursor walks cells and chunk runs alike (JVM phase 6 K7): no view per element.
        for (ListCursor c = new ListCursor(v.slot.ref()); c.more(); c.advance()) {
            out.add(Slot.head(c, v.elemType));
        }
        return out;
    }

    /** Appends a Slot per element of the JsArray {@code leaf}, in the array's kind. */
    private static void leafElements(Object leaf, int elemType, List<Slot> out) {
        switch (JsArrays.kind(leaf)) {
            case 1 -> {
                for (long x : JsArrays.longs(leaf)) {
                    out.add(Slot.raw(1, x, elemType));
                }
            }
            case 2 -> {
                for (double x : JsArrays.doubles(leaf)) {
                    out.add(Slot.raw(2, Double.doubleToRawLongBits(x), elemType));
                }
            }
            case 3 -> {
                for (int x : JsArrays.chars(leaf)) {
                    out.add(Slot.raw(3, x, elemType));
                }
            }
            default -> {
                for (Object x : JsArrays.objects(leaf)) {
                    out.add(new Slot(x, elemType));
                }
            }
        }
    }

    /**
     * The elements of an ARRAY view ({@code tg::ArrayCursor}): its tree (JsArrays of SubTree (0) / Leaf (1)
     * nodes) depth first, then its tail. A node that is not a one-field Custom is skipped, as natively.
     */
    public static List<Slot> arrayElements(View v) {
        List<Slot> out = new ArrayList<>();
        if (!(v.container instanceof Custom c) || c.arity() != 4) {
            return out;
        }
        Object tail = JsArrays.isArray(c.get(3)) ? c.get(3) : null;
        ArrayDeque<Object[]> arrays = new ArrayDeque<>();
        ArrayDeque<int[]> index = new ArrayDeque<>(); // {position}
        if (JsArrays.isArray(c.get(2)) && JsArrays.kind(c.get(2)) == 0) {
            arrays.push(JsArrays.objects(c.get(2)));
            index.push(new int[] {0});
        }
        while (!arrays.isEmpty()) {
            Object[] arr = arrays.peek();
            int[] at = index.peek();
            if (at[0] >= arr.length) {
                arrays.pop();
                index.pop();
                continue;
            }
            Object x = arr[at[0]++];
            if (x instanceof Custom node && node.arity() == 1 && JsArrays.isArray(node.get(0))) {
                Object sub = node.get(0);
                if (node.tag() != 0) {
                    leafElements(sub, v.elemType, out); // a Leaf: its elements, in the leaf's kind
                } else if (JsArrays.kind(sub) == 0) {
                    arrays.push(JsArrays.objects(sub));
                    index.push(new int[] {0});
                }
            }
        }
        if (tail != null) {
            leafElements(tail, v.elemType, out);
        }
        return out;
    }

    /**
     * The entries of a DICT view in key order, as key, value, key, value, ..., or the keys of a SET view
     * ({@code tg::DictCursor}); a node is a Custom of five fields (colour, key, value, left, right).
     */
    public static List<Slot> dictEntries(View v, boolean withValues) {
        List<Slot> out = new ArrayList<>();
        ArrayDeque<Custom> stack = new ArrayDeque<>();
        pushLeft(stack, v.container);
        while (!stack.isEmpty()) {
            Custom c = stack.pop();
            out.add(Slot.of(c, 1, v.keyType));
            if (withValues) {
                out.add(Slot.of(c, 2, v.valueType));
            }
            pushLeft(stack, c.get(4));
        }
        return out;
    }

    private static void pushLeft(ArrayDeque<Custom> stack, Object node) {
        while (node instanceof Custom c && c.arity() == 5) {
            stack.push(c);
            node = c.get(3);
        }
    }
}
