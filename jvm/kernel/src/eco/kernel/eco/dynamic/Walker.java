package eco.kernel.eco.dynamic;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.TypeTable;
import java.lang.reflect.Field;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

/**
 * The one-level walker over values by type: a port of runtime/src/allocator/TypeGraph.cpp's {@code view},
 * {@code child}, {@code childName} and the List, Array and Dict cursors (:84-517) onto the JVM's value model
 * (D4).
 *
 * <p>A native slot is a word, its slot kind (0 boxed, 1 Int, 2 Float, 3 Char) and its type. On the JVM every
 * field is boxed, and a {@code Long}, {@code Double} or {@link ElmChar} stands for a raw slot of kind 1, 2 or
 * 3 (as {@code eco.runtime.Printer} reads it), so a {@link Slot} is just the value and its type; its kind is
 * {@link #kindOf}. The forms the JVM profile never builds (an erased Wrapper, a Nullable type, a Tagged union:
 * test/jvm/eco-jvm-profile.json) read as {@link Form#INVALID}, except a Wrapper, which is read as natively.
 *
 * <p>Cursors are replaced by methods that collect a container's elements into a list, in the cursors' order;
 * nothing here recurses with the size of a value.
 */
public final class Walker {
    private Walker() {}

    /** A value and its type ({@code tg::Slot}). */
    public record Slot(Object value, int type) {}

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

    // --- eco/system's Hash.Hashed (HEAP_089), read as its value -------------------------------------------

    private static final Class<?> HASHED_CLASS;
    private static final Field HASHED_VALUE;

    static {
        Class<?> c = null;
        Field f = null;
        try {
            c = Class.forName("eco.kernel.eco.Hashed", false, Walker.class.getClassLoader());
            f = c.getField("value");
        } catch (ReflectiveOperationException | LinkageError e) {
            c = null;
            f = null;
        }
        HASHED_CLASS = c;
        HASHED_VALUE = f;
    }

    private static boolean isHashed(Object v) {
        return HASHED_CLASS != null && HASHED_CLASS.isInstance(v);
    }

    private static Object hashedValue(Object v) {
        try {
            return HASHED_VALUE.get(v);
        } catch (IllegalAccessException e) {
            throw new IllegalStateException(e);
        }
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
        Object x = s.value();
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
                int ci = c != null ? TypeGraph.findCtor(type, c.tag) : -1;
                if (ci < 0 || TypeGraph.ctorFieldCount(ci) != 1 || c.fields.length != 1
                        || kindOf(c.fields[0]) != 0) {
                    return v;
                }
                v.form = Form.SET;
                v.container = c.fields[0];
                setDictTypes(v, TypeGraph.ctorFieldType(ci, 0));
                return v;
            }
            case TypeTable.BUILTIN_ARRAY -> {
                if (!(x instanceof Custom c) || c.fields.length != 4) {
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
        int ci = TypeGraph.findCtor(type, c.tag);
        if (ci < 0 || TypeGraph.ctorFieldCount(ci) != c.fields.length) {
            return v;
        }
        v.form = Form.CTOR;
        v.ctorName = TypeGraph.ctorName(ci);
        v.obj = c;
        v.ctor = ci;
        v.count = c.fields.length;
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
            Object x = s.value();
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
                    v.count = Math.min(r.fields.length, t.recordFieldCount(type));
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
                    if (isHashed(x)) {
                        // eco/system's Hash.Hashed (HEAP_089) is read as its value.
                        int hc = t.ctorCount(type) == 1 ? TypeGraph.ctorAt(type, 0) : -1;
                        if (hc < 0 || TypeGraph.ctorFieldCount(hc) != 1) {
                            v.form = Form.OPAQUE;
                            return v;
                        }
                        s = new Slot(hashedValue(x), TypeGraph.ctorFieldType(hc, 0));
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
                    v.inner = new Slot(x, TypeGraph.ctorFieldType(c, 0));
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
                Object x;
                if (v.obj instanceof Tuple2 t2) {
                    x = i == 0 ? t2.a : t2.b;
                } else {
                    Tuple3 t3 = (Tuple3) v.obj;
                    x = i == 0 ? t3.a : (i == 1 ? t3.b : t3.c);
                }
                return new Slot(x, TypeGraph.fieldType(ff + i));
            }
            case RECORD -> {
                Record r = (Record) v.obj;
                int slot = t.recordSlotInNameOrder(v.slot.type(), i);
                int ff = t.recordFirstField(v.slot.type());
                return new Slot(r.fields[slot], TypeGraph.fieldType(ff + slot));
            }
            case CTOR -> {
                Custom c = (Custom) v.obj;
                return new Slot(c.fields[i], TypeGraph.ctorFieldType(v.ctor, i));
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
        for (Object p = v.slot.value(); p instanceof Cons c; p = c.tail) {
            out.add(new Slot(c.head, v.elemType));
        }
        return out;
    }

    /**
     * The elements of an ARRAY view ({@code tg::ArrayCursor}): its tree (JsArrays of SubTree (0) / Leaf (1)
     * nodes) depth first, then its tail. A node that is not a one-field Custom is skipped, as natively.
     */
    public static List<Slot> arrayElements(View v) {
        List<Slot> out = new ArrayList<>();
        if (!(v.container instanceof Custom c) || c.fields.length != 4) {
            return out;
        }
        Object[] tail = c.fields[3] instanceof Object[] ta ? ta : null;
        ArrayDeque<Object[]> arrays = new ArrayDeque<>();
        ArrayDeque<int[]> index = new ArrayDeque<>(); // {position, leaf ? 1 : 0}
        if (c.fields[2] instanceof Object[] tree) {
            arrays.push(tree);
            index.push(new int[] {0, 0});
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
            if (at[1] == 1) {
                out.add(new Slot(x, v.elemType));
                continue;
            }
            if (x instanceof Custom node && node.fields.length == 1 && node.fields[0] instanceof Object[] sub) {
                arrays.push(sub);
                index.push(new int[] {0, node.tag != 0 ? 1 : 0});
            }
        }
        if (tail != null) {
            for (Object x : tail) {
                out.add(new Slot(x, v.elemType));
            }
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
            out.add(new Slot(c.fields[1], v.keyType));
            if (withValues) {
                out.add(new Slot(c.fields[2], v.valueType));
            }
            pushLeft(stack, c.fields[4]);
        }
        return out;
    }

    private static void pushLeft(ArrayDeque<Custom> stack, Object node) {
        while (node instanceof Custom c && c.fields.length == 5) {
            stack.push(c);
            node = c.fields[3];
        }
    }
}
