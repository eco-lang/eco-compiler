package eco.kernel.experimental;

import eco.kernel.experimental.dynamic.TypeGraph;
import eco.kernel.experimental.dynamic.Walker;
import eco.kernel.experimental.dynamic.Walker.Form;
import eco.kernel.experimental.dynamic.Walker.Slot;
import eco.kernel.experimental.dynamic.Walker.View;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Printer;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.TypeTable;
import java.util.ArrayList;
import java.util.List;

/**
 * eco/experimental's {@code Dynamic} kernel ({@code Eco.Kernel.Dynamic}, plans/dynamic.md): a port of
 * experimental-kernel/src/eco-experimental/Dynamic/DynamicExports.cpp over the type-graph readers of
 * {@link TypeGraph} and {@link Walker}.
 *
 * <p>A {@code Dynamic} is, as natively (runtime/src/allocator/DynamicHeap.hpp), a {@link Custom} with the
 * reserved constructor tag {@link #CTOR_DYNAMIC} (0xFFFA) and two fields: the type id (an Int slot) and the
 * payload in its own kind (HEAP_092): a raw Int, Float or Char payload is a slot of that kind (the runtime's
 * {@code CustomJ2}, {@code CustomJD}, {@code CustomJC}), anything else a boxed word ({@code CustomJO}), so no
 * primitive payload is ever boxed. Generic {@code ==} therefore compares the ids, then the
 * payloads, exactly as natively, and the value hash hashes them alike. A {@code Witness a} is a plain Custom of
 * constructor 0 holding the id, as compiled code built from {@code type Witness a = Witness Int} reads it.
 *
 * <p>The compiler passes the type id after the Elm arguments to the {@code _typed} symbols
 * ({@code Compiler.Monomorphize.DynamicTypes}); the plain {@code from} and {@code witnessFor} exist for the
 * ABI and are never called (they fail as natively). The kind codes match {@code Dynamic.Internal.kInt} ...
 * {@code kVar}.
 */
public final class Dynamic {
    private Dynamic() {}

    /** The reserved constructor tag of a Dynamic ({@code CTOR_DYNAMIC}, runtime/src/allocator/Heap.hpp:473). */
    public static final int CTOR_DYNAMIC = 0xFFFA;

    // KindCode (DynamicExports.cpp:37-40)
    static final long K_INT = 0;
    static final long K_FLOAT = 1;
    static final long K_CHAR = 2;
    static final long K_STRING = 3;
    static final long K_BOOL = 4;
    static final long K_UNIT = 5;
    static final long K_LIST = 6;
    static final long K_ARRAY = 7;
    static final long K_DICT = 8;
    static final long K_SET = 9;
    static final long K_TUPLE = 10;
    static final long K_RECORD = 11;
    static final long K_CUSTOM = 12;
    static final long K_FUNCTION = 13;
    static final long K_OPAQUE = 14;
    static final long K_VAR = 15;

    // --- The Dynamic object (DynamicHeap.hpp) -----------------------------------------------------------

    /** {@code dyn::makeDynamicSlot}: a Dynamic of type {@code typeId} holding {@code payload}. */
    public static Object make(long typeId, Object payload) {
        return makeSlot(new Slot(payload, (int) typeId));
    }

    /** {@code dyn::makeDynamicSlot} of a slot in its kind (HEAP_092): a primitive payload stays raw. */
    static Object makeSlot(Slot s) {
        long id = s.type() & 0xFFFFFFFFL;
        return switch (s.kind()) {
            case 1 -> Shapes.customJJ(CTOR_DYNAMIC, id, s.bits());
            case 2 -> Shapes.customJD(CTOR_DYNAMIC, id, Double.longBitsToDouble(s.bits()));
            case 3 -> Shapes.customJC(CTOR_DYNAMIC, id, (int) s.bits());
            default -> Shapes.customJO(CTOR_DYNAMIC, id, s.ref());
        };
    }

    /** {@code dyn::isDynamic}. */
    public static boolean isDynamic(Object v) {
        return v instanceof Custom c && c.tag() == CTOR_DYNAMIC && c.arity() == 2;
    }

    private static Custom object(Object d) {
        if (!isDynamic(d)) {
            throw new IllegalStateException("not a Dynamic");
        }
        return (Custom) d;
    }

    /** {@code dyn::typeIdOf}: the type id (a u32, so {@code tg::kNoType} reads as -1 when narrowed). */
    public static int typeOf(Object d) {
        return (int) object(d).getLong(0);
    }

    /** {@code dyn::slotOf}: the payload with its type. */
    public static Slot slotOf(Object d) {
        Custom c = object(d);
        return Slot.of(c, 1, (int) c.getLong(0));
    }

    /** {@code dyn::dynamicOfSlot}. */
    static Object ofSlot(Slot s) {
        return makeSlot(s);
    }

    // --- Kind codes and type descriptions (DynamicExports.cpp:42-139) -----------------------------------

    /** {@code opaqueCustom}: a kernel type, or one of the types Dynamic does not take apart. */
    private static boolean opaqueCustom(int id) {
        int b = TypeGraph.builtinOf(id);
        if (b == TypeGraph.BUILTIN_JSON_VALUE || b == TypeGraph.BUILTIN_DYNAMIC || b == TypeGraph.BUILTIN_WITNESS
                || b == TypeGraph.BUILTIN_TYPE || b == TypeGraph.BUILTIN_BYTES || TypeGraph.isOpaque(id)) {
            return true;
        }
        return TypeGraph.kind(id) != TypeTable.KIND_NULLABLE && TypeGraph.ctorCount(id) == 0;
    }

    static long kindCode(int id) {
        if (!TypeGraph.valid(id)) {
            return K_VAR;
        }
        TypeTable t = TypeGraph.table();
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
            case TypeTable.KIND_FUNCTION -> {
                return K_FUNCTION;
            }
            case TypeTable.KIND_POLYMORPHIC -> {
                return K_VAR;
            }
            case TypeTable.KIND_CUSTOM, TypeTable.KIND_WRAPPER, TypeTable.KIND_NULLABLE, TypeTable.KIND_TAGGED -> {
                switch (TypeGraph.builtinOf(id)) {
                    case TypeTable.BUILTIN_DICT -> {
                        return K_DICT;
                    }
                    case TypeTable.BUILTIN_SET -> {
                        return K_SET;
                    }
                    case TypeTable.BUILTIN_ARRAY -> {
                        return K_ARRAY;
                    }
                    default -> {
                        return opaqueCustom(id) ? K_OPAQUE : K_CUSTOM;
                    }
                }
            }
            default -> {
                return K_VAR;
            }
        }
    }

    /** A constructor as (name, argument types) ({@code CtorDesc}). */
    private record CtorDesc(String name, List<Integer> args) {}

    /**
     * {@code ctorsOf}: the constructors of the custom type {@code id}, in declaration order. A Nullable type's
     * two (DynamicExports.cpp:91-105) do not occur under the JVM profile and give none here.
     */
    private static List<CtorDesc> ctorsOf(int id) {
        List<CtorDesc> out = new ArrayList<>();
        if (!TypeGraph.valid(id)) {
            return out;
        }
        int k = TypeGraph.kind(id);
        if (k != TypeTable.KIND_CUSTOM && k != TypeTable.KIND_WRAPPER && k != TypeTable.KIND_TAGGED) {
            return out;
        }
        int n = TypeGraph.ctorCount(id);
        for (int i = 0; i < n; i++) {
            int c = TypeGraph.ctorAt(id, i);
            if (c < 0) {
                continue;
            }
            List<Integer> args = new ArrayList<>();
            for (int f = 0; f < TypeGraph.ctorFieldCount(c); f++) {
                args.add(TypeGraph.ctorFieldType(c, f));
            }
            out.add(new CtorDesc(TypeGraph.ctorName(c), args));
        }
        return out;
    }

    /** {@code typeArgsOf}. */
    private static List<Integer> typeArgsOf(int id) {
        List<Integer> out = new ArrayList<>();
        if (!TypeGraph.valid(id)) {
            return out;
        }
        TypeTable t = TypeGraph.table();
        switch (t.kind(id)) {
            case TypeTable.KIND_LIST -> out.add(t.listElem(id));
            case TypeTable.KIND_TUPLE -> {
                for (int i = 0; i < t.tupleArity(id); i++) {
                    out.add(TypeGraph.fieldType(t.tupleFirstField(id) + i));
                }
            }
            case TypeTable.KIND_CUSTOM, TypeTable.KIND_WRAPPER, TypeTable.KIND_NULLABLE, TypeTable.KIND_TAGGED -> {
                for (int i = 0; i < TypeGraph.typeArgCount(id); i++) {
                    out.add(TypeGraph.typeArg(id, i));
                }
            }
            default -> {
                // no arguments
            }
        }
        return out;
    }

    // --- Children (DynamicExports.cpp:141-189) ----------------------------------------------------------

    /** {@code collectChildren}: the children of {@code d} as slots of their own types. */
    private static List<Slot> collectChildren(Object d) {
        View v = Walker.view(slotOf(d));
        List<Slot> out = new ArrayList<>();
        switch (v.form) {
            case TUPLE, RECORD, CTOR -> {
                for (int i = 0; i < v.count; i++) {
                    out.add(Walker.child(v, i));
                }
            }
            case LIST -> out.addAll(Walker.listElements(v));
            case ARRAY -> out.addAll(Walker.arrayElements(v));
            case DICT -> out.addAll(Walker.dictEntries(v, true));
            case SET -> out.addAll(Walker.dictEntries(v, false));
            default -> {
                // no children
            }
        }
        return out;
    }

    // --- Elm values ---------------------------------------------------------------------------------------

    private static Object list(List<?> xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = Shapes.cons(xs.get(i), l);
        }
        return l;
    }

    /** {@code intList}: type ids as Ints, {@code tg::kNoType} as -1. */
    private static Object intList(List<Integer> xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.size() - 1; i >= 0; i--) {
            int x = xs.get(i);
            l = Shapes.cons((long) (x < 0 ? -1 : x), l);
        }
        return l;
    }

    private static Object stringList(List<String> xs) {
        List<Object> v = new ArrayList<>(xs.size());
        for (String x : xs) {
            v.add(Rt.fromJavaString(x));
        }
        return list(v);
    }

    // --- The kernels (DynamicExports.cpp:242-465) -------------------------------------------------------

    /** {@code Eco_Kernel_Dynamic_isSupported}: True natively, and on the JVM. */
    public static Object isSupported() {
        return Boolean.TRUE;
    }

    /** {@code Eco_Kernel_Dynamic_from_typed}: {@code from v} with the id of v's type. */
    public static Object from_typed(Object v, long typeId) {
        return make(typeId, v);
    }

    /** {@code Eco_Kernel_Dynamic_from_typed_Int}: the Int raw (HEAP_092). */
    public static Object from_typed_Int(long v, long typeId) {
        return makeSlot(Slot.raw(1, v, (int) typeId));
    }

    public static Object from_typed_Float(double v, long typeId) {
        return makeSlot(Slot.raw(2, Double.doubleToRawLongBits(v), (int) typeId));
    }

    public static Object from_typed_Char(int v, long typeId) {
        return makeSlot(Slot.raw(3, v, (int) typeId));
    }

    /** {@code Eco_Kernel_Dynamic_from}: never called by compiled code; fails as natively. */
    public static Object from(Object v) {
        throw new IllegalStateException("Dynamic.from called without a type id (the compiler must call "
                + "Eco_Kernel_Dynamic_from_typed, through Dynamic.Internal.from)");
    }

    /** {@code Eco_Kernel_Dynamic_witnessFor_typed}: the Witness of the type {@code typeId}. */
    public static Object witnessFor_typed(Object unit, long typeId) {
        return Shapes.customJ(0, typeId & 0xFFFFFFFFL);
    }

    /** {@code Eco_Kernel_Dynamic_witnessFor}: never called by compiled code; fails as natively. */
    public static Object witnessFor(Object unit) {
        throw new IllegalStateException("Dynamic.witness called without a type id (the compiler must call "
                + "Eco_Kernel_Dynamic_witnessFor_typed, through Dynamic.Internal.witnessFor)");
    }

    /** {@code Eco_Kernel_Dynamic_typeIdOf}. */
    public static long typeIdOf(Object d) {
        return object(d).getLong(0);
    }

    /** {@code Eco_Kernel_Dynamic_unsafeValue}: the payload, boxed (the boxed root's ABI, as natively). */
    public static Object unsafeValue(Object d) {
        return object(d).get(1);
    }

    /** {@code Eco_Kernel_Dynamic_unsafeValue_Int}: the payload as an Int ({@code rawPayload}). */
    public static long unsafeValue_Int(Object d) {
        return object(d).getLong(1);
    }

    public static double unsafeValue_Float(Object d) {
        return object(d).getDouble(1);
    }

    public static int unsafeValue_Char(Object d) {
        return object(d).getChar(1);
    }

    /** {@code Eco_Kernel_Dynamic_children}: each child a Dynamic of its own type. */
    public static Object children(Object d) {
        List<Slot> kids = collectChildren(d);
        List<Object> out = new ArrayList<>(kids.size());
        for (Slot s : kids) {
            out.add(ofSlot(s));
        }
        return list(out);
    }

    /** {@code Eco_Kernel_Dynamic_childAt}: child {@code i}, or {@code d} itself when there is none. */
    public static Object childAt(long i, Object d) {
        List<Slot> kids = collectChildren(d);
        if (i < 0 || i >= kids.size()) {
            return d;
        }
        return ofSlot(kids.get((int) i));
    }

    /** {@code Eco_Kernel_Dynamic_fieldIndex}: the name-order index of the record field {@code name}, or -1. */
    public static long fieldIndex(Object name, Object d) {
        String wanted = Rt.str(name);
        View v = Walker.view(slotOf(d));
        if (v.form != Form.RECORD) {
            return -1;
        }
        for (int k = 0; k < v.count; k++) {
            String n = Walker.childName(v, k);
            if (n != null && wanted.equals(n)) {
                return k;
            }
        }
        return -1;
    }

    /** {@code Eco_Kernel_Dynamic_ctorNameOf}: the constructor name, or "". */
    public static Object ctorNameOf(Object d) {
        View v = Walker.view(slotOf(d));
        String name = v.form == Form.CTOR && v.ctorName != null ? v.ctorName : "";
        return Rt.fromJavaString(name);
    }

    /** {@code Eco_Kernel_Dynamic_toString}: {@code Debug.toString} of the payload, read in its own kind. */
    public static Object toString(Object d) {
        Slot s = slotOf(d);
        String text = s.kind() == 0 ? Printer.toStringTypedSlot(s.ref(), 0, s.type() & 0xFFFFFFFFL)
                : Printer.toStringTypedSlotRaw(s.kind(), s.bits(), s.type() & 0xFFFFFFFFL);
        return Rt.fromJavaString(text);
    }

    /** {@code Eco_Kernel_Dynamic_typeKind}. */
    public static long typeKind(long id) {
        return kindCode((int) id);
    }

    /** {@code Eco_Kernel_Dynamic_typeName}: the type's text, qualified, with its arguments. */
    public static Object typeName(long id) {
        return Rt.fromJavaString(TypeGraph.typeText((int) id));
    }

    /** {@code Eco_Kernel_Dynamic_typeArgs}. */
    public static Object typeArgs(long id) {
        return intList(typeArgsOf((int) id));
    }

    /** {@code Eco_Kernel_Dynamic_fieldNames}: the record type's field names, in name order. */
    public static Object fieldNames(long id) {
        List<String> names = new ArrayList<>();
        int t = (int) id;
        if (TypeGraph.valid(t) && TypeGraph.kind(t) == TypeTable.KIND_RECORD) {
            TypeTable tt = TypeGraph.table();
            for (int k = 0; k < tt.recordFieldCount(t); k++) {
                String n = TypeGraph.fieldName(tt.recordFirstField(t) + tt.recordSlotInNameOrder(t, k));
                names.add(n != null ? n : "");
            }
        }
        return stringList(names);
    }

    /** {@code Eco_Kernel_Dynamic_fieldTypes}: the record type's field types, in name order. */
    public static Object fieldTypes(long id) {
        List<Integer> types = new ArrayList<>();
        int t = (int) id;
        if (TypeGraph.valid(t) && TypeGraph.kind(t) == TypeTable.KIND_RECORD) {
            TypeTable tt = TypeGraph.table();
            for (int k = 0; k < tt.recordFieldCount(t); k++) {
                types.add(TypeGraph.fieldType(tt.recordFirstField(t) + tt.recordSlotInNameOrder(t, k)));
            }
        }
        return intList(types);
    }

    /** {@code Eco_Kernel_Dynamic_ctorNames}. */
    public static Object ctorNames(long id) {
        List<String> names = new ArrayList<>();
        for (CtorDesc c : ctorsOf((int) id)) {
            names.add(c.name() != null ? c.name() : "");
        }
        return stringList(names);
    }

    /** {@code Eco_Kernel_Dynamic_ctorArgs}: the argument types of constructor {@code ctor} of {@code id}. */
    public static Object ctorArgs(long id, long ctor) {
        List<CtorDesc> cs = ctorsOf((int) id);
        List<Integer> args = new ArrayList<>();
        if (ctor >= 0 && ctor < cs.size()) {
            args = cs.get((int) ctor).args();
        }
        return intList(args);
    }

    /** {@code Eco_Kernel_Dynamic_functionArgs}: the argument types, then the result type. */
    public static Object functionArgs(long id) {
        List<Integer> out = new ArrayList<>();
        int t = (int) id;
        if (TypeGraph.valid(t) && TypeGraph.kind(t) == TypeTable.KIND_FUNCTION) {
            TypeTable tt = TypeGraph.table();
            int first = tt.data(t, 0);
            int count = tt.data(t, 1);
            for (int i = 0; i < count; i++) {
                out.add(TypeGraph.funcArg(first + i));
            }
            out.add(tt.data(t, 2));
        }
        return intList(out);
    }
}
