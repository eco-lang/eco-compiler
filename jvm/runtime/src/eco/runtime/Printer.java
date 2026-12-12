package eco.runtime;

import java.util.Arrays;

/**
 * The value printer behind {@code Debug.log} ({@code eco.dbg}) and {@code Debug.toString}, a port of
 * runtime/src/allocator/RuntimeExports.cpp:3216-4727 (R3 §5). Both printers follow elm/core 1.0.5's
 * {@code _Debug_toAnsiString} with ANSI off: {@code [a,b]} and {@code (a,b)} without spaces, records
 * as {@code { a = 1, b = 2 }}, a constructor argument in parentheses when its text contains a space
 * and does not start with {@code { ( [ < "}, Floats as JavaScript prints numbers ({@link JsNumber}),
 * Strings and Chars with only {@code \ \n \t \r \v \0} and the quote escaped.
 *
 * <p>The typed printer ({@code print_typed_value}) reads the registered {@link TypeTable}: it gives
 * constructor and field names, the element types of containers, and the meaning of the Empty
 * singleton, which is {@code ()}, {@code {}}, {@code []}, {@code Nothing} and {@code ""} by type. The
 * untyped printer ({@code print_value}) works from the object alone.
 *
 * <p>JVM mapping of the native slot kinds. Natively a field holds an Int, Float or Char raw when its
 * slot kind says so, and the printer then reads it as the primitive its type names
 * ({@code print_typed_slot}). On the JVM every field is boxed (D4), so a {@code Long},
 * {@code Double} or {@link ElmChar} field is treated as a raw slot of kind 1, 2 or 3
 * ({@link #kindOf}); everything else, Bool included, is a boxed slot of kind 0, exactly the native
 * split (only Int, Float and Char are ever unboxed). The {@code depth} bookkeeping follows the C++
 * line by line, so {@code ...} appears where native prints it.
 *
 * <p>Output is built in a StringBuilder; a lone surrogate in a String or Char is written as U+FFFD,
 * as {@code output_utf8} writes it.
 */
public final class Printer {
    /** The nesting depth beyond which both printers print {@code ...} (kMaxPrintDepth). */
    static final int MAX_DEPTH = 1000;

    private final TypeTable tt;
    private final StringBuilder out;

    private Printer(TypeTable tt, StringBuilder out) {
        this.tt = tt;
        this.out = out;
    }

    // --- Entry points --------------------------------------------------------------------------------

    /**
     * The {@code eco.dbg} op ({@code eco_dbg_print_typed}, RuntimeExports.cpp:3882-3895): with two
     * operands of which the first is a boxed String-typed label, {@code label: value}; otherwise each
     * operand on its own line. {@code typeWords} carry the type id in bits 29:0 and, for an Int, Float
     * or Char passed raw, its slot kind in bits 31:30 (the value then arrives boxed, D4).
     */
    public static String dbgText(Object[] values, long[] typeWords) {
        Printer p = new Printer(TypeTable.current(), new StringBuilder());
        int n = Math.min(values.length, typeWords.length);
        if (n == 2 && ((int) typeWords[0] >>> 30) == 0 && p.isStringType((int) typeWords[0] & 0x3FFFFFFF)) {
            p.printLabel(values[0]);
            p.out.append(": ");
            p.printDbgOperand(values[1], (int) typeWords[1]);
            p.out.append('\n');
            return p.out.toString();
        }
        for (int i = 0; i < n; i++) {
            p.printDbgOperand(values[i], (int) typeWords[i]);
            p.out.append('\n');
        }
        return p.out.toString();
    }

    /**
     * {@code Debug.toString} at a type ({@code eco_value_to_string_typed}, RuntimeExports.cpp:4688): the
     * typed printer when {@code typeId} is a type of the registered table, else the untyped one.
     */
    public static String toStringTyped(Object value, long typeId) {
        TypeTable t = TypeTable.current();
        Printer p = new Printer(t, new StringBuilder());
        if (typeId >= 0 && t != null && typeId < t.typeCount()) {
            p.typed(value, (int) typeId, 0);
        } else {
            p.untyped(value, 0);
        }
        return p.out.toString();
    }

    /**
     * {@code Debug.toString} of a slot of kind {@code kind} (0 boxed, 1 Int, 2 Float, 3 Char)
     * ({@code eco_value_to_string_typed_slot}, RuntimeExports.cpp:4709).
     */
    public static String toStringTypedSlot(Object value, int kind, long typeId) {
        if (kind == 0) {
            return toStringTyped(value, typeId);
        }
        TypeTable t = TypeTable.current();
        Printer p = new Printer(t, new StringBuilder());
        if (typeId >= 0 && t != null && typeId < t.typeCount()) {
            p.typedSlot(value, kind, (int) typeId, 0);
        } else {
            p.printPrimitive(value, primKindOfSlotKind(kind));
        }
        return p.out.toString();
    }

    /** {@code Debug.toString} without a type ({@code eco_value_to_string}): the untyped printer. */
    public static String toStringUntyped(Object value) {
        Printer p = new Printer(TypeTable.current(), new StringBuilder());
        p.untyped(value, 0);
        return p.out.toString();
    }

    // --- Helpers -------------------------------------------------------------------------------------

    /** The native slot kind a JVM field value stands for: Long 1, Double 2, ElmChar 3, else 0 (boxed). */
    static int kindOf(Object v) {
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

    /** Whether {@code v} is what natively is an embedded constant word: Empty, a nullary constructor or a Bool. */
    static boolean isConstant(Object v) {
        return v == Empty.INSTANCE || v instanceof NullCons || v instanceof Boolean;
    }

    private static int primKindOfSlotKind(int slotKind) {
        return switch (slotKind) {
            case 2 -> TypeTable.PRIM_FLOAT;
            case 3 -> TypeTable.PRIM_CHAR;
            default -> TypeTable.PRIM_INT;
        };
    }

    private boolean isStringType(int id) {
        return tt != null && tt.valid(id) && tt.kind(id) == TypeTable.KIND_PRIMITIVE
                && tt.primKind(id) == TypeTable.PRIM_STRING;
    }

    private boolean validType(int id) {
        return tt != null && tt.valid(id);
    }

    /** Writes code point {@code c} as itself; a surrogate or a value above 0x10FFFF as U+FFFD (output_utf8). */
    private void appendCodePoint(int c) {
        if ((c >= 0xD800 && c <= 0xDFFF) || c < 0 || c > 0x10FFFF) {
            c = 0xFFFD;
        }
        out.appendCodePoint(c);
    }

    /** {@code print_escaped_cp}: {@code \ \n \t \r \v \0} and {@code quote} escaped, everything else as itself. */
    private void escapedCodePoint(int c, char quote) {
        switch (c) {
            case '\\' -> out.append("\\\\");
            case '\n' -> out.append("\\n");
            case '\t' -> out.append("\\t");
            case '\r' -> out.append("\\r");
            case 0x0B -> out.append("\\v");
            case 0 -> out.append("\\0");
            default -> {
                if (c == quote) {
                    out.append('\\').append(quote);
                } else {
                    appendCodePoint(c);
                }
            }
        }
    }

    /** {@code print_string}: the String in double quotes, escaped, code point by code point. */
    private void printString(String s) {
        out.append('"');
        for (int i = 0; i < s.length(); ) {
            int c = s.codePointAt(i);
            escapedCodePoint(c, '"');
            i += Character.charCount(c);
        }
        out.append('"');
    }

    /** {@code print_string_content}: the String raw, a lone surrogate as U+FFFD. */
    private void printStringContent(String s) {
        for (int i = 0; i < s.length(); ) {
            int c = s.codePointAt(i);
            appendCodePoint(c);
            i += Character.charCount(c);
        }
    }

    /** {@code print_char}. */
    private void printChar(int c) {
        out.append('\'');
        escapedCodePoint(c, '\'');
        out.append('\'');
    }

    /** {@code print_ctor_arg}: runs {@code print} and puts its text in parentheses by Elm's rule. */
    private void ctorArg(Runnable print) {
        int start = out.length();
        print.run();
        if (out.length() == start) {
            return; // empty text: no space in it
        }
        char c0 = out.charAt(start);
        boolean parenless = c0 == '{' || c0 == '(' || c0 == '[' || c0 == '<' || c0 == '"'
                || out.indexOf(" ", start) < 0;
        if (!parenless) {
            out.insert(start, '(');
            out.append(')');
        }
    }

    /**
     * {@code printPrimitive}: {@code v} as a value of primitive kind {@code prim}. A box of another
     * kind than {@code prim} (impossible in a well-typed program) prints with the untyped printer.
     */
    private void printPrimitive(Object v, int prim) {
        switch (prim) {
            case TypeTable.PRIM_INT -> {
                if (v instanceof Long l) {
                    out.append(l.longValue());
                } else {
                    untyped(v, 0);
                }
            }
            case TypeTable.PRIM_FLOAT -> {
                if (v instanceof Double d) {
                    out.append(JsNumber.toString(d));
                } else {
                    untyped(v, 0);
                }
            }
            case TypeTable.PRIM_CHAR -> {
                if (v instanceof ElmChar c) {
                    printChar(c.code);
                } else {
                    untyped(v, 0);
                }
            }
            case TypeTable.PRIM_BOOL -> out.append(v == Boolean.TRUE ? "True" : "False");
            case TypeTable.PRIM_STRING -> out.append("<unboxed-string-bug>");
            case TypeTable.PRIM_UNIT -> out.append("()");
            default -> untyped(v, 0);
        }
    }

    /** {@code print_dbg_operand}. */
    private void printDbgOperand(Object v, int word) {
        int kind = word >>> 30;
        int id = word & 0x3FFFFFFF;
        if (kind != 0) {
            if (validType(id)) {
                typedSlot(v, kind, id, 0);
            } else {
                printPrimitive(v, primKindOfSlotKind(kind));
            }
        } else {
            typed(v, id, 0);
        }
    }

    /** {@code print_label}: a String raw, a constant (the empty String included) as {@code <null>}, else untyped. */
    private void printLabel(Object v) {
        if (v instanceof String s) {
            printStringContent(s);
        } else if (v == null || isConstant(v)) {
            out.append("<null>");
        } else {
            untyped(v, 0);
        }
    }

    // --- The untyped printer (print_value, RuntimeExports.cpp:3395-3796) ---------------------------

    /** {@code print_unboxable_slot}: a raw Int, Float or Char by its kind, else boxed one level deeper. */
    private void unboxableSlot(Object v, int depth) {
        int k = kindOf(v);
        if (k != 0) {
            printPrimitive(v, primKindOfSlotKind(k));
        } else {
            untyped(v, depth + 1);
        }
    }

    /** {@code is_list_cons}: a Custom of the shape of a list cell (tag 1, two fields, the second boxed). */
    private static boolean isListCons(Custom c) {
        return c.tag == 1 && c.fields.length == 2 && kindOf(c.fields[1]) == 0;
    }

    void untyped(Object v, int depth) {
        if (depth > MAX_DEPTH) {
            out.append("...");
            return;
        }
        // print_if_constant
        if (v instanceof NullCons nc) {
            out.append("<ctor ").append(nc.tag).append('>');
            return;
        }
        if (v == Empty.INSTANCE) {
            out.append("<empty>");
            return;
        }
        if (v instanceof Boolean b) {
            out.append(b ? "True" : "False");
            return;
        }
        if (v == null) {
            out.append("<null>");
            return;
        }
        switch (v) {
            case Long l -> out.append(l.longValue());
            case Double d -> out.append(JsNumber.toString(d));
            case ElmChar c -> printChar(c.code);
            case String s -> printString(s);
            case Tuple2 t -> {
                out.append('(');
                unboxableSlot(t.a, depth);
                out.append(',');
                unboxableSlot(t.b, depth);
                out.append(')');
            }
            case Tuple3 t -> {
                out.append('(');
                unboxableSlot(t.a, depth);
                out.append(',');
                unboxableSlot(t.b, depth);
                out.append(',');
                unboxableSlot(t.c, depth);
                out.append(')');
            }
            case Cons c -> untypedList(c, depth);
            case Custom c -> {
                if (isListCons(c)) {
                    untypedList(c, depth);
                } else {
                    untypedCustom(c, depth);
                }
            }
            case Record r -> {
                out.append("{ ");
                for (int i = 0; i < r.fields.length; i++) {
                    if (i > 0) {
                        out.append(", ");
                    }
                    out.append('f').append(i).append(" = ");
                    unboxableSlot(r.fields[i], depth);
                }
                out.append(" }");
            }
            case Closure ignored -> out.append("<function>");
            case Object[] a -> {
                out.append("Array.fromList [");
                for (int i = 0; i < a.length; i++) {
                    if (i > 0) {
                        out.append(',');
                    }
                    unboxableSlot(a[i], depth);
                }
                out.append(']');
            }
            case DebugRender r -> out.append(r.debugRender());
            default -> out.append("<unknown_tag_").append(Structural.heapTag(v)).append('>');
        }
    }

    /** {@code print_list}. */
    private void untypedList(Object list, int depth) {
        out.append('[');
        boolean first = true;
        Object current = list;
        while (true) {
            if (isConstant(current)) {
                if (current != Empty.INSTANCE) {
                    if (!first) {
                        out.append(',');
                    }
                    out.append("<invalid_list_tail>");
                }
                break;
            }
            if (current == null) {
                if (!first) {
                    out.append(',');
                }
                out.append("<null>");
                break;
            }
            Object head;
            Object tail;
            if (current instanceof Custom c) {
                if (!isListCons(c)) {
                    if (!first) {
                        out.append(',');
                    }
                    out.append("<non_cons_custom>");
                    break;
                }
                head = c.fields[0];
                tail = c.fields[1];
            } else if (current instanceof Cons c) {
                head = c.head;
                tail = c.tail;
            } else {
                if (!first) {
                    out.append(',');
                }
                out.append("<non_cons_tag_").append(Structural.heapTag(current)).append('>');
                break;
            }
            if (!first) {
                out.append(',');
            }
            first = false;
            unboxableSlot(head, depth);
            current = tail;
        }
        out.append(']');
    }

    /** {@code print_custom}: {@code Ctor<tag>} and the fields. */
    private void untypedCustom(Custom c, int depth) {
        out.append("Ctor").append(Integer.toUnsignedString(c.tag & 0xFFFF));
        for (Object f : c.fields) {
            out.append(' ');
            ctorArg(() -> {
                if (kindOf(f) != 0) {
                    unboxableSlot(f, depth);
                } else if (f == null) {
                    out.append("<null>");
                } else {
                    untyped(f, depth + 1);
                }
            });
        }
    }

    // --- The typed printer (print_typed_value, RuntimeExports.cpp:3897-4627) -----------------------

    /** {@code print_typed_slot}: a raw slot by its type's primitive kind, a boxed one typed one level deeper. */
    void typedSlot(Object v, int slotKind, int typeId, int depth) {
        if (slotKind != 0) {
            if (!validType(typeId)) {
                printPrimitive(v, primKindOfSlotKind(slotKind));
                return;
            }
            int k = tt.kind(typeId);
            if (k == TypeTable.KIND_WRAPPER) {
                wrapper(v, slotKind, typeId, depth);
            } else if (k == TypeTable.KIND_PRIMITIVE) {
                printPrimitive(v, tt.primKind(typeId));
            } else {
                printPrimitive(v, primKindOfSlotKind(slotKind));
            }
        } else {
            typed(v, typeId, depth + 1);
        }
    }

    /** A field, tuple element or constructor argument: raw (by its JVM box) or boxed, as the C++ arms do. */
    private void typedField(Object v, int typeId, int depth) {
        int k = kindOf(v);
        if (k != 0) {
            typedSlot(v, k, typeId, depth - 1);
        } else {
            typed(v, typeId, depth + 1);
        }
    }

    /** {@code print_wrapper}: an erased one-constructor wrapper (MONO_031). */
    private void wrapper(Object v, int slotKind, int typeId, int depth) {
        if (tt.ctorCount(typeId) != 1) {
            out.append("<internals>");
            return;
        }
        int ci = tt.firstCtor(typeId);
        if (ci < 0 || ci >= tt.ctorTableSize() || tt.ctorFieldCount(ci) != 1 || tt.ctorName(ci) == null) {
            out.append("<internals>");
            return;
        }
        String name = tt.ctorName(ci);
        int payload = tt.fieldType(tt.ctorFirstField(ci));
        if (tt.builtinOf(typeId) == TypeTable.BUILTIN_SET && slotKind == 0) {
            boolean[] first = {true};
            out.append("Set.fromList [");
            dictEntries(v, payload, depth + 1, true, first);
            out.append(']');
            return;
        }
        out.append(name).append(' ');
        ctorArg(() -> typedSlot(v, slotKind, payload, depth));
    }

    void typed(Object v, int typeId, int depth) {
        if (depth > MAX_DEPTH) {
            out.append("...");
            return;
        }
        if (!validType(typeId)) {
            untyped(v, depth);
            return;
        }
        switch (tt.kind(typeId)) {
            case TypeTable.KIND_PRIMITIVE -> {
                if (isConstant(v)) {
                    int pk = tt.primKind(typeId);
                    if (pk == TypeTable.PRIM_BOOL) {
                        out.append(v == Boolean.TRUE ? "True" : "False");
                    } else if (pk == TypeTable.PRIM_STRING) {
                        out.append("\"\"");
                    } else if (pk == TypeTable.PRIM_UNIT) {
                        out.append("()");
                    } else {
                        untyped(v, depth);
                    }
                } else {
                    untyped(v, depth);
                }
            }
            case TypeTable.KIND_LIST -> typedList(v, tt.listElem(typeId), depth);
            case TypeTable.KIND_TUPLE -> typedTuple(v, typeId, depth);
            case TypeTable.KIND_RECORD -> typedRecord(v, typeId, depth);
            case TypeTable.KIND_CUSTOM -> typedCustom(v, typeId, depth);
            case TypeTable.KIND_TAGGED -> out.append("<internals>"); // tagged words do not exist on the JVM (D3)
            case TypeTable.KIND_WRAPPER -> wrapper(v, 0, typeId, depth);
            case TypeTable.KIND_NULLABLE -> typedNullable(v, typeId, depth);
            case TypeTable.KIND_FUNCTION -> out.append("<function>");
            case TypeTable.KIND_POLYMORPHIC -> untyped(v, depth);
            default -> untyped(v, depth);
        }
    }

    private void typedList(Object v, int elem, int depth) {
        out.append('[');
        boolean first = true;
        Object current = v;
        while (true) {
            if (current == null || isConstant(current)) {
                break;
            }
            Object head;
            Object tail;
            if (current instanceof Cons c) {
                head = c.head;
                tail = c.tail;
            } else if (current instanceof Custom c && isListCons(c)) {
                head = c.fields[0];
                tail = c.fields[1];
            } else {
                break;
            }
            if (!first) {
                out.append(',');
            }
            first = false;
            int headKind = kindOf(head);
            if (headKind != 0 && validType(elem)) {
                int ek = tt.kind(elem);
                if (ek == TypeTable.KIND_PRIMITIVE) {
                    printPrimitive(head, tt.primKind(elem));
                } else if (ek == TypeTable.KIND_WRAPPER) {
                    typedSlot(head, headKind, elem, depth);
                } else if (ek == TypeTable.KIND_POLYMORPHIC) {
                    printPrimitive(head, primKindOfSlotKind(headKind));
                } else {
                    // Natively an assertion ("List head is unboxed but element type is not primitive");
                    // a JVM box under a non-primitive type prints as its value.
                    printPrimitive(head, primKindOfSlotKind(headKind));
                }
            } else {
                typed(head, elem, depth + 1);
            }
            current = tail;
        }
        out.append(']');
    }

    private void typedTuple(Object v, int typeId, int depth) {
        int arity = tt.tupleArity(typeId);
        int ff = tt.tupleFirstField(typeId);
        if (v == null || isConstant(v)) {
            out.append("<null>");
            return;
        }
        if (v instanceof Tuple2 t && arity == 2) {
            out.append('(');
            typedField(t.a, tt.fieldType(ff), depth);
            out.append(',');
            typedField(t.b, tt.fieldType(ff + 1), depth);
            out.append(')');
        } else if (v instanceof Tuple3 t && arity == 3) {
            out.append('(');
            typedField(t.a, tt.fieldType(ff), depth);
            out.append(',');
            typedField(t.b, tt.fieldType(ff + 1), depth);
            out.append(',');
            typedField(t.c, tt.fieldType(ff + 2), depth);
            out.append(')');
        } else {
            out.append("<tuple-mismatch>");
        }
    }

    /** Compares two names as {@code strcmp} compares their UTF-8 bytes: by code point. */
    private static int strcmp(String a, String b) {
        int i = 0;
        int j = 0;
        while (i < a.length() && j < b.length()) {
            int ca = a.codePointAt(i);
            int cb = b.codePointAt(j);
            if (ca != cb) {
                return Integer.compare(ca, cb);
            }
            i += Character.charCount(ca);
            j += Character.charCount(cb);
        }
        return Integer.compare(a.length() - i, b.length() - j);
    }

    private void typedRecord(Object v, int typeId, int depth) {
        int ff = tt.recordFirstField(typeId);
        int fc = tt.recordFieldCount(typeId);
        if (isConstant(v)) {
            out.append("{}");
            return;
        }
        if (v == null) {
            out.append("<null>");
            return;
        }
        if (!(v instanceof Record r)) {
            untyped(v, depth);
            return;
        }
        int shown = Math.min(r.fields.length, fc);
        // Elm prints a record's fields sorted by name; the slots are in layout order.
        Integer[] order = new Integer[shown];
        boolean named = true;
        for (int i = 0; i < shown; i++) {
            order[i] = i;
            named = named && tt.fieldName(ff + i) != null;
        }
        if (named) {
            Arrays.sort(order, (x, y) -> strcmp(tt.fieldName(ff + x), tt.fieldName(ff + y)));
        }
        out.append("{ ");
        for (int k = 0; k < shown; k++) {
            int i = order[k];
            if (k > 0) {
                out.append(", ");
            }
            if (ff + i >= 0 && ff + i < tt.fieldCount()) {
                String name = tt.fieldName(ff + i);
                if (name != null) {
                    out.append(name);
                } else {
                    out.append('f').append(i);
                }
                out.append(" = ");
                typedField(r.fields[i], tt.fieldType(ff + i), depth);
            } else {
                out.append('f').append(i).append(" = ");
                untyped(r.fields[i], depth + 1);
            }
        }
        out.append(" }");
    }

    private void typedCustom(Object v, int typeId, int depth) {
        int firstCtor = tt.firstCtor(typeId);
        int ctorCount = tt.ctorCount(typeId);
        if (ctorCount == 0) {
            // A kernel type with no constructors, such as Bytes: natively the typed printer prints a
            // non-empty Bytes as <internals> and the empty one as Bytes; only the untyped printer
            // prints <N bytes>.
            out.append("<internals>");
            return;
        }
        int builtin = tt.builtinOf(typeId);
        if (builtin == TypeTable.BUILTIN_DICT || builtin == TypeTable.BUILTIN_SET
                || builtin == TypeTable.BUILTIN_ARRAY) {
            builtinContainer(v, typeId, builtin, depth);
            return;
        }
        if (v instanceof TypedWrapper w) {
            // eco/system's Hash.Hashed prints as its value (RuntimeExports.cpp:4503-4525): at the type
            // of the declared type's one constructor field when there is exactly one such field, else
            // untyped.
            int f = ctorCount == 1 ? firstCtor : -1;
            if (f >= 0 && f < tt.ctorTableSize() && tt.ctorFieldCount(f) == 1) {
                typed(w.wrappedValue(), tt.fieldType(tt.ctorFirstField(f)), depth);
            } else {
                untyped(w.wrappedValue(), depth);
            }
            return;
        }
        if (isConstant(v)) {
            // A nullary constructor: a NullCons names its tag; Empty (Maybe's Nothing, HEAP_010)
            // names the type's first nullary constructor.
            if (v instanceof NullCons nc) {
                for (int i = 0; i < ctorCount; i++) {
                    int c = firstCtor + i;
                    if (c >= 0 && c < tt.ctorTableSize() && tt.ctorTag(c) == nc.tag) {
                        out.append(tt.ctorName(c));
                        return;
                    }
                }
                out.append("<ctor ").append(nc.tag).append('>');
                return;
            }
            for (int i = 0; i < ctorCount; i++) {
                int c = firstCtor + i;
                if (c >= 0 && c < tt.ctorTableSize() && tt.ctorFieldCount(c) == 0) {
                    out.append(tt.ctorName(c));
                    break;
                }
            }
            return;
        }
        customHeap(v, firstCtor, ctorCount, depth);
    }

    /** {@code print_custom_heap}. */
    private void customHeap(Object v, int firstCtor, int ctorCount, int depth) {
        if (v == null) {
            out.append("<null>");
            return;
        }
        if (!(v instanceof Custom custom)) {
            out.append("<internals>");
            return;
        }
        int info = -1;
        for (int i = 0; i < ctorCount; i++) {
            int c = firstCtor + i;
            if (c >= 0 && c < tt.ctorTableSize() && tt.ctorTag(c) == custom.tag) {
                info = c;
                break;
            }
        }
        int size = custom.fields.length;
        if (info < 0 || tt.ctorFieldCount(info) != size) {
            out.append("<internals>");
            return;
        }
        out.append(tt.ctorName(info));
        int ff = tt.ctorFirstField(info);
        for (int i = 0; i < size; i++) {
            out.append(' ');
            Object f = custom.fields[i];
            int ft = tt.fieldType(ff + i);
            ctorArg(() -> {
                int k = kindOf(f);
                if (k != 0) {
                    typedSlot(f, k, ft, depth - 1);
                } else {
                    typed(f, ft, depth + 1);
                }
            });
        }
    }

    /** The Nullable arm (REP_CONSTANT_003): the null word prints as the nullary constructor. */
    private void typedNullable(Object v, int typeId, int depth) {
        String nullName = tt.string(tt.nullableNullName(typeId));
        String valueName = tt.string(tt.nullableValueName(typeId));
        if (nullName == null || valueName == null) {
            out.append("<internals>");
            return;
        }
        boolean isNull;
        if (tt.nullableNullIsNullCons(typeId)) {
            isNull = v instanceof NullCons nc && nc.tag == tt.nullableNullIndex(typeId);
        } else {
            // Empty, or a spare word (level > 0), which has no JVM form.
            isNull = tt.nullableNullIndex(typeId) == 0 && v == Empty.INSTANCE;
        }
        if (isNull) {
            out.append(nullName);
        } else {
            int ft = tt.nullableFieldType(typeId);
            out.append(valueName).append(' ');
            ctorArg(() -> typed(v, ft, depth + 1));
        }
    }

    // --- elm/core containers (RuntimeExports.cpp:3955-4107) -------------------------------------------

    /** {@code print_dict_entries}: the entries of the Dict {@code node} of type {@code dictType}, in key order. */
    private void dictEntries(Object node, int dictType, int depth, boolean keysOnly, boolean[] first) {
        if (depth > MAX_DEPTH || node == null || isConstant(node)) {
            return;
        }
        if (!(node instanceof Custom c) || !validType(dictType)) {
            return;
        }
        int ci = tt.findCtor(dictType, c.tag);
        if (ci < 0 || tt.ctorFieldCount(ci) != 5 || c.fields.length != 5) {
            return;
        }
        if (kindOf(c.fields[3]) != 0 || kindOf(c.fields[4]) != 0) {
            return; // subtrees are boxed
        }
        int ff = tt.ctorFirstField(ci);
        dictEntries(c.fields[3], tt.fieldType(ff + 3), depth + 1, keysOnly, first);
        if (!first[0]) {
            out.append(',');
        }
        first[0] = false;
        if (keysOnly) {
            typedSlot(c.fields[1], kindOf(c.fields[1]), tt.fieldType(ff + 1), depth);
        } else {
            out.append('(');
            typedSlot(c.fields[1], kindOf(c.fields[1]), tt.fieldType(ff + 1), depth);
            out.append(',');
            typedSlot(c.fields[2], kindOf(c.fields[2]), tt.fieldType(ff + 2), depth);
            out.append(')');
        }
        dictEntries(c.fields[4], tt.fieldType(ff + 4), depth + 1, keysOnly, first);
    }

    /** {@code print_jsarray_elements}: a JsArray ({@code Object[]} on the JVM). */
    private void jsArrayElements(Object arr, int elemType, int depth, boolean[] first) {
        if (arr == null || isConstant(arr) || !(arr instanceof Object[] a)) {
            return;
        }
        boolean typed = validType(elemType);
        for (Object e : a) {
            if (!first[0]) {
                out.append(',');
            }
            first[0] = false;
            if (typed) {
                typedSlot(e, kindOf(e), elemType, depth);
            } else {
                unboxableSlot(e, depth);
            }
        }
    }

    /** {@code print_array_tree}: a JsArray of SubTree (ctor 0) / Leaf (ctor 1) nodes, in order. */
    private void arrayTree(Object tree, int elemType, int depth, boolean[] first) {
        if (depth > MAX_DEPTH || tree == null || isConstant(tree) || !(tree instanceof Object[] a)) {
            return;
        }
        for (Object n : a) {
            if (!(n instanceof Custom node) || node.fields.length != 1 || kindOf(node.fields[0]) != 0) {
                continue;
            }
            Object inner = node.fields[0];
            if (node.tag == 0) {
                arrayTree(inner, elemType, depth + 1, first);
            } else {
                jsArrayElements(inner, elemType, depth + 1, first);
            }
        }
    }

    /** {@code array_elem_type_id}: the element type, from the type of Array_elm_builtin's tail field. */
    private int arrayElemType(Custom c, int arrayType) {
        int ci = tt.findCtor(arrayType, c.tag);
        if (ci < 0 || tt.ctorFieldCount(ci) != 4) {
            return -1;
        }
        int tail = tt.fieldType(tt.ctorFirstField(ci) + 3);
        if (!validType(tail)) {
            return -1;
        }
        if (tt.kind(tail) != TypeTable.KIND_CUSTOM || tt.ctorCount(tail) != 1) {
            return -1;
        }
        int js = tt.firstCtor(tail);
        if (js < 0 || js >= tt.ctorTableSize() || tt.ctorFieldCount(js) != 1) {
            return -1;
        }
        return tt.fieldType(tt.ctorFirstField(js));
    }

    /** {@code print_builtin_container}. */
    private void builtinContainer(Object v, int typeId, int which, int depth) {
        boolean[] first = {true};
        switch (which) {
            case TypeTable.BUILTIN_DICT -> {
                out.append("Dict.fromList [");
                dictEntries(v, typeId, depth, false, first);
                out.append(']');
            }
            case TypeTable.BUILTIN_SET -> {
                int ci = -1;
                Custom c = null;
                if (v instanceof Custom cc) {
                    c = cc;
                    ci = tt.findCtor(typeId, cc.tag);
                }
                if (c == null || ci < 0 || tt.ctorFieldCount(ci) != 1 || c.fields.length != 1
                        || kindOf(c.fields[0]) != 0) {
                    out.append("<internals>");
                    return;
                }
                out.append("Set.fromList [");
                dictEntries(c.fields[0], tt.fieldType(tt.ctorFirstField(ci)), depth + 1, true, first);
                out.append(']');
            }
            default -> {
                if (!(v instanceof Custom c) || c.fields.length != 4) {
                    out.append("<internals>");
                    return;
                }
                int elem = arrayElemType(c, typeId);
                out.append("Array.fromList [");
                arrayTree(c.fields[2], elem, depth + 1, first);
                jsArrayElements(c.fields[3], elem, depth + 1, first);
                out.append(']');
            }
        }
    }
}
