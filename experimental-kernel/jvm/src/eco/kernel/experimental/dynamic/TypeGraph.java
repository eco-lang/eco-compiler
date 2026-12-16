package eco.kernel.experimental.dynamic;

import eco.runtime.TypeTable;

/**
 * The type-graph readers the Dynamic and Json.Auto kernels use, a port of the accessors of
 * runtime/src/allocator/TypeGraph.cpp:154-239 and its {@code appendTypeName} (:519-605) over the program's
 * registered {@link TypeTable} (the JVM's copy of the {@code eco.type_table} op).
 *
 * <p>A type id that is not in the table is {@link #NO_TYPE} (-1), the JVM spelling of {@code tg::kNoType}
 * (0xFFFFFFFF): the kernels hand it to Elm as -1, as {@code intList} in DynamicExports.cpp:225-230 does.

 */
public final class TypeGraph {
    private TypeGraph() {}

    /** {@code tg::kNoType}. */
    public static final int NO_TYPE = -1;

    // EcoBuiltin (TypeInfo.hpp:97-109) beyond TypeTable's constants.
    public static final int BUILTIN_JSON_VALUE = 5;
    public static final int BUILTIN_DYNAMIC = 6;
    public static final int BUILTIN_WITNESS = 7;
    public static final int BUILTIN_TYPE = 8;
    public static final int BUILTIN_BYTES = 9;
    public static final int BUILTIN_HASHED = 10;

    // EcoTypeMeta flags (TypeInfo.hpp:112-115).
    static final int FLAG_OPAQUE = 1;
    static final int FLAG_FUNCTION_BEARING = 2;

    /** The registered table, or null. */
    public static TypeTable table() {
        return TypeTable.current();
    }

    /** {@code tg::valid}. */
    public static boolean valid(int id) {
        TypeTable t = table();
        return t != null && t.valid(id);
    }

    public static int kind(int id) {
        return table().kind(id);
    }

    /** {@code tg::builtinOf}: None for an id outside the table. */
    public static int builtinOf(int id) {
        TypeTable t = table();
        return t == null ? TypeTable.BUILTIN_NONE : t.builtinOf(id);
    }

    /** {@code tg::isOpaque}: a kernel type whose Elm declaration does not describe its values. */
    public static boolean isOpaque(int id) {
        TypeTable t = table();
        return t != null && (t.typeFlags(id) & FLAG_OPAQUE) != 0;
    }

    /** {@code tg::isFunctionBearing}. */
    public static boolean isFunctionBearing(int id) {
        TypeTable t = table();
        return t != null && (t.typeFlags(id) & FLAG_FUNCTION_BEARING) != 0;
    }

    /** {@code tg::typeName}: "Module.Name" of a custom type, or null. */
    public static String typeName(int id) {
        TypeTable t = table();
        return t == null ? null : t.typeName(id);
    }

    /** {@code tg::typeArgCount}. */
    public static int typeArgCount(int id) {
        TypeTable t = table();
        return t == null ? 0 : t.typeArgCount(id);
    }

    /** {@code tg::typeArg}, or {@link #NO_TYPE}. */
    public static int typeArg(int id, int i) {
        TypeTable t = table();
        return t == null ? NO_TYPE : t.typeArg(id, i);
    }

    /** {@code tg::recordSlotInNameOrder}. */
    public static int recordSlotInNameOrder(int id, int k) {
        return table().recordSlotInNameOrder(id, k);
    }

    /** {@code tg::fieldType}: the type of entry {@code i} of {@code fields}, or {@link #NO_TYPE}. */
    public static int fieldType(int i) {
        TypeTable t = table();
        return t == null ? NO_TYPE : t.fieldType(i);
    }

    /** {@code tg::fieldName}, or null. */
    public static String fieldName(int i) {
        TypeTable t = table();
        return t == null ? null : t.fieldName(i);
    }

    /**
     * Entry {@code i} of {@code func_args} (the argument types of function types), or {@link #NO_TYPE} when
     * there is none (DynamicExports.cpp:452-454).
     */
    public static int funcArg(int i) {
        TypeTable t = table();
        return t == null ? NO_TYPE : t.funcArg(i);
    }

    // --- Constructors (index into the table's ctors, or -1) ---------------------------------------------

    /**
     * {@code tg::ctorAt}: the index in {@code ctors} of the {@code i}th constructor of the custom-kind type
     * {@code id}, or -1.
     */
    public static int ctorAt(int id, int i) {
        TypeTable t = table();
        if (i < 0 || i >= t.ctorCount(id)) {
            return -1;
        }
        int at = t.firstCtor(id) + i;
        return at >= 0 && at < t.ctorTableSize() ? at : -1;
    }

    /** {@code tg::findCtor}: the constructor of {@code id} whose tag is {@code tag}, or -1. */
    public static int findCtor(int id, int tag) {
        return table().findCtor(id, tag);
    }

    public static int ctorCount(int id) {
        return table().ctorCount(id);
    }

    /** {@code tg::ctorName}, or null for -1. */
    public static String ctorName(int c) {
        return c < 0 ? null : table().ctorName(c);
    }

    public static int ctorFieldCount(int c) {
        return table().ctorFieldCount(c);
    }

    /** {@code tg::ctorFieldType}: the type of field {@code i} of constructor {@code c}, or {@link #NO_TYPE}. */
    public static int ctorFieldType(int c, int i) {
        if (c < 0 || i < 0 || i >= ctorFieldCount(c)) {
            return NO_TYPE;
        }
        return fieldType(table().ctorFirstField(c) + i);
    }

    // --- elm/core containers (TypeGraph.cpp:47-83, 235-256) ---------------------------------------------

    /** {@code dictNodeCtor}: the Dict node constructor (five fields) of {@code dictType}, or -1. */
    static int dictNodeCtor(int dictType) {
        if (!valid(dictType)) {
            return -1;
        }
        int n = ctorCount(dictType);
        for (int i = 0; i < n; i++) {
            int c = ctorAt(dictType, i);
            if (c >= 0 && ctorFieldCount(c) == 5) {
                return c;
            }
        }
        return -1;
    }

    public static int dictKeyType(int dictType) {
        int n = dictNodeCtor(dictType);
        return n >= 0 ? ctorFieldType(n, 1) : NO_TYPE;
    }

    public static int dictValueType(int dictType) {
        int n = dictNodeCtor(dictType);
        return n >= 0 ? ctorFieldType(n, 2) : NO_TYPE;
    }

    /** {@code tg::setDictType}. */
    public static int setDictType(int setType) {
        if (!valid(setType)) {
            return NO_TYPE;
        }
        int c = ctorCount(setType) == 1 ? ctorAt(setType, 0) : -1;
        return c >= 0 && ctorFieldCount(c) == 1 ? ctorFieldType(c, 0) : NO_TYPE;
    }

    /** {@code arrayElemTypeOf}: from the type of {@code Array_elm_builtin}'s tail, a {@code JsArray a}. */
    public static int arrayElemType(int arrayType) {
        if (!valid(arrayType) || ctorCount(arrayType) != 1) {
            return NO_TYPE;
        }
        int c = ctorAt(arrayType, 0);
        if (c < 0 || ctorFieldCount(c) != 4) {
            return NO_TYPE;
        }
        int tailType = ctorFieldType(c, 3);
        if (!valid(tailType) || kind(tailType) != TypeTable.KIND_CUSTOM || ctorCount(tailType) != 1) {
            return NO_TYPE;
        }
        int js = ctorAt(tailType, 0);
        if (js < 0 || ctorFieldCount(js) != 1) {
            return NO_TYPE;
        }
        return ctorFieldType(js, 0);
    }

    /** Whether {@code id} is the primitive type {@code prim}. */
    public static boolean isPrim(int id, int prim) {
        return valid(id) && kind(id) == TypeTable.KIND_PRIMITIVE && table().primKind(id) == prim;
    }

    // --- Type text (TypeGraph.cpp:519-605) -----------------------------------------------------------

    /** {@code tg::appendTypeName(id, out, false, 0)}. */
    public static String typeText(int id) {
        StringBuilder sb = new StringBuilder();
        appendTypeName(id, sb, false, 0);
        return sb.toString();
    }

    /**
     * {@code tg::appendTypeName}: the Elm text of the type {@code id}, in parentheses when {@code nested} and
     * it has arguments or arrows; deeper than 32 levels "...". Its depth is bounded by that limit.
     */
    public static void appendTypeName(int id, StringBuilder out, boolean nested, int depth) {
        if (depth > 32) {
            out.append("...");
            return;
        }
        if (!valid(id)) {
            out.append('a');
            return;
        }
        TypeTable t = table();
        switch (t.kind(id)) {
            case TypeTable.KIND_PRIMITIVE -> {
                switch (t.primKind(id)) {
                    case TypeTable.PRIM_INT -> out.append("Int");
                    case TypeTable.PRIM_FLOAT -> out.append("Float");
                    case TypeTable.PRIM_CHAR -> out.append("Char");
                    case TypeTable.PRIM_BOOL -> out.append("Bool");
                    case TypeTable.PRIM_STRING -> out.append("String");
                    case TypeTable.PRIM_UNIT -> out.append("()");
                    default -> {
                        // an unknown primitive kind writes nothing
                    }
                }
            }
            case TypeTable.KIND_POLYMORPHIC -> out.append('a');
            case TypeTable.KIND_LIST -> {
                if (nested) {
                    out.append('(');
                }
                out.append("List ");
                appendTypeName(t.listElem(id), out, true, depth + 1);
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
                    appendTypeName(fieldType(t.tupleFirstField(id) + i), out, false, depth + 1);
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
                    int slot = t.recordSlotInNameOrder(id, k);
                    String name = fieldName(t.recordFirstField(id) + slot);
                    out.append(name != null ? name : "?").append(" : ");
                    appendTypeName(fieldType(t.recordFirstField(id) + slot), out, false, depth + 1);
                }
                out.append(" }");
            }
            case TypeTable.KIND_FUNCTION -> {
                if (nested) {
                    out.append('(');
                }
                int first = t.data(id, 0);
                int count = t.data(id, 1);
                for (int i = 0; i < count; i++) {
                    int a = funcArg(first + i);
                    boolean argIsFn = valid(a) && kind(a) == TypeTable.KIND_FUNCTION;
                    appendTypeName(a, out, argIsFn, depth + 1);
                    out.append(" -> ");
                }
                appendTypeName(t.data(id, 2), out, false, depth + 1);
                if (nested) {
                    out.append(')');
                }
            }
            default -> {
                // Custom, Wrapper, Nullable, Tagged
                String n = typeName(id);
                int nargs = typeArgCount(id);
                boolean parens = nested && nargs > 0;
                if (parens) {
                    out.append('(');
                }
                out.append(n != null ? n : "<unknown>");
                for (int i = 0; i < nargs; i++) {
                    out.append(' ');
                    appendTypeName(typeArg(id, i), out, true, depth + 1);
                }
                if (parens) {
                    out.append(')');
                }
            }
        }
    }
}
