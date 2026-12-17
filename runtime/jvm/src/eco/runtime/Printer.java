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
     * {@link #dbgText} of {@code Debug.log}'s two operands when the value is a raw Int, Float or Char of
     * slot kind {@code slotKind} (1, 2, 3; the value is {@code j}, {@code d} or {@code c} accordingly):
     * the same text, printed from the primitive without a box (phase 4, D1). A type word whose kind or
     * type does not say the same primitive (a wrapper type, or a mismatch) falls back to the boxed path.
     */
    public static String dbgTextRaw(Object label, long labelWord, int slotKind, long j, double d, int c, long valueWord) {
        Printer p = new Printer(TypeTable.current(), new StringBuilder());
        if (((int) labelWord >>> 30) == 0 && p.isStringType((int) labelWord & 0x3FFFFFFF)) {
            p.printLabel(label);
            p.out.append(": ");
        } else {
            p.printDbgOperand(label, (int) labelWord);
            p.out.append('\n');
        }
        p.printDbgRaw(slotKind, j, d, c, (int) valueWord);
        p.out.append('\n');
        return p.out.toString();
    }

    /** {@link #printDbgOperand} of a raw slot value, without boxing where the type word agrees with its kind. */
    private void printDbgRaw(int slotKind, long j, double d, int c, int word) {
        int kind = word >>> 30;
        int id = word & 0x3FFFFFFF;
        // A word of kind 0 (the operand's type id alone, as Debug.log's words are) prints a primitive
        // untyped when its type is unknown or primitive: the same digits as below.
        boolean raw = (kind == 0 && (!validType(id) || tt.kind(id) == TypeTable.KIND_PRIMITIVE))
                || (kind == slotKind && (!validType(id)
                        || (tt.kind(id) == TypeTable.KIND_PRIMITIVE && tt.primKind(id) == primKindOfSlotKind(slotKind))
                        || (tt.kind(id) != TypeTable.KIND_WRAPPER && tt.kind(id) != TypeTable.KIND_PRIMITIVE)));
        if (!raw) {
            long bits = slotKind == 1 ? j : slotKind == 2 ? Double.doubleToRawLongBits(d) : c;
            if (kind != 0) {
                // printDbgOperand: typedSlot, or printPrimitive of the word's kind (raw either way).
                if (validType(id)) {
                    typedSlotRaw(slotKind, bits, id, 0);
                } else {
                    printRaw(slotKind, bits);
                }
                return;
            }
            // A raw value under a type word of kind 0 naming a non-primitive type (ill-typed): the
            // boxed path, as before.
            printDbgOperand(boxedOf(slotKind, bits), word);
            return;
        }
        switch (slotKind) {
            case 1 -> out.append(j);
            case 2 -> out.append(JsNumber.toString(d));
            default -> printChar(c);
        }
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

    /**
     * {@link #toStringTypedSlot} of a raw Int, Float or Char of slot kind {@code kind} (1, 2, 3): {@code bits}
     * is the Int, the Float's raw bits or the code point. The same text, printed without a box.
     */
    public static String toStringTypedSlotRaw(int kind, long bits, long typeId) {
        TypeTable t = TypeTable.current();
        Printer p = new Printer(t, new StringBuilder());
        if (typeId >= 0 && t != null && typeId < t.typeCount()) {
            p.typedSlotRaw(kind, bits, (int) typeId, 0);
        } else {
            p.printRaw(kind, bits);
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

    /**
     * {@code print_string} (RuntimeExports.cpp:3300-3320, {@code for_each_code_point}): the String
     * value {@code v} (an {@link EStr}, an {@link ERope}, flattened once, or a {@code java.lang.String}
     * literal) in double quotes, escaped, code point by code point (a valid pair joined, a lone
     * surrogate written as U+FFFD), read from the units in place.
     */
    private void printString(Object v) {
        out.append('"');
        EStr s = EStrs.flat(Rt.estr(v));
        if (s != null) {
            byte[] a = s.a;
            if (a != null) {
                for (int i = s.off, end = s.off + s.len; i < end; i++) {
                    escapedCodePoint(a[i], '"');
                }
            } else {
                for (int i = 0; i < s.len;) {
                    int c = s.codePointAt(i);
                    escapedCodePoint(c, '"');
                    i += EStrs.unitCount(c);
                }
            }
        }
        out.append('"');
    }

    /**
     * {@code print_string_content}: the String value {@code v} raw, a lone surrogate as U+FFFD; the
     * byte form appended byte by byte.
     */
    private void printStringContent(Object v) {
        EStr s = EStrs.flat(Rt.estr(v));
        if (s == null) {
            return;
        }
        byte[] a = s.a;
        if (a != null) {
            for (int i = s.off, end = s.off + s.len; i < end; i++) {
                out.append((char) a[i]);
            }
            return;
        }
        for (int i = 0; i < s.len;) {
            int c = s.codePointAt(i);
            appendCodePoint(c);
            i += EStrs.unitCount(c);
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

    // --- Raw slots (phase 4, sub-plan 08): a primitive printed from its raw value, never boxed --------
    //
    // A raw slot is its kind k (1 Int, 2 Float, 3 Char) and its bits (the Int, the Float's raw bits, the
    // code point). Each method below prints exactly what its boxed twin prints for Long/Double/ElmChar of
    // that kind: the untyped printer prints such a box by its own kind, so every primitive mismatch prints
    // the raw value (printPrimitive's untyped fallback).

    /** The raw bits of slot {@code i} of {@code s} (kind non-zero). */
    private static long slotBits(Shape s, int i, int k) {
        return switch (k) {
            case 1 -> s.getLong(i);
            case 2 -> Double.doubleToRawLongBits(s.getDouble(i));
            default -> s.getChar(i);
        };
    }

    /** The raw bits of a typed list cell's head (headKind non-zero). */
    private static long headBits(Cons c, int k) {
        return switch (k) {
            case 1 -> c.headLong();
            case 2 -> Double.doubleToRawLongBits(c.headDouble());
            default -> c.headChar();
        };
    }

    /** The raw bits of element {@code k} of a typed chunk run (headKind non-zero). */
    private static long runBits(ListChunk ch, int k, int kind) {
        return switch (kind) {
            case 1 -> ch.longAt(k);
            case 2 -> Double.doubleToRawLongBits(ch.doubleAt(k));
            default -> ch.charAt(k);
        };
    }

    /** The box of a raw slot: only for ill-typed fallbacks that print through the boxed path. */
    private static Object boxedOf(int k, long bits) {
        return switch (k) {
            case 1 -> Long.valueOf(bits);
            case 2 -> Double.valueOf(Double.longBitsToDouble(bits));
            default -> ElmChar.of((int) bits);
        };
    }

    /** {@code untyped} of a raw slot: its value by its own kind. */
    private void printRaw(int k, long bits) {
        switch (k) {
            case 1 -> out.append(bits);
            case 2 -> out.append(JsNumber.toString(Double.longBitsToDouble(bits)));
            default -> printChar((int) bits);
        }
    }

    /** {@link #printPrimitive} of a raw slot. */
    private void printPrimitiveRaw(int k, long bits, int prim) {
        switch (prim) {
            case TypeTable.PRIM_BOOL -> out.append("False");
            case TypeTable.PRIM_STRING -> out.append("<unboxed-string-bug>");
            case TypeTable.PRIM_UNIT -> out.append("()");
            default -> printRaw(k, bits);
        }
    }

    /** {@link #typedSlot} of a raw slot of kind {@code k} (non-zero). */
    void typedSlotRaw(int k, long bits, int typeId, int depth) {
        if (!validType(typeId)) {
            printRaw(k, bits);
            return;
        }
        int tk = tt.kind(typeId);
        if (tk == TypeTable.KIND_WRAPPER) {
            wrapperRaw(k, bits, typeId, depth);
        } else if (tk == TypeTable.KIND_PRIMITIVE) {
            printPrimitiveRaw(k, bits, tt.primKind(typeId));
        } else {
            printRaw(k, bits);
        }
    }

    /** {@link #wrapper} of a raw slot (never a Set: its payload is boxed). */
    private void wrapperRaw(int k, long bits, int typeId, int depth) {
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
        out.append(name).append(' ');
        ctorArg(() -> typedSlotRaw(k, bits, payload, depth));
    }

    /**
     * {@link #typed} of a raw slot's value (the value as a box at type {@code typeId}): raw where typed would
     * print the box by its own kind (an invalid or primitive type: untyped); the box otherwise (a container
     * type over a primitive: ill-typed, never built).
     */
    private void typedRawValue(int k, long bits, int typeId, int depth) {
        if (depth > MAX_DEPTH) {
            out.append("...");
            return;
        }
        if (!validType(typeId) || tt.kind(typeId) == TypeTable.KIND_PRIMITIVE
                || tt.kind(typeId) == TypeTable.KIND_POLYMORPHIC) {
            printRaw(k, bits);
            return;
        }
        typed(boxedOf(k, bits), typeId, depth);
    }

    /** {@link #typedSlot} of slot {@code i} of {@code s} with its own kind, read raw when primitive. */
    private void typedShapeSlot(Shape s, int i, int typeId, int depth) {
        int k = s.kind(i);
        if (k == 0) {
            typedSlot(s.get(i), 0, typeId, depth);
        } else {
            typedSlotRaw(k, slotBits(s, i, k), typeId, depth);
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
        if (Rt.isStr(v)) {
            printStringContent(v);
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

    /** {@link #unboxableSlot} of slot {@code i} of {@code s}, a raw slot printed from its primitive (no box). */
    private void unboxableShapeSlot(Shape s, int i, int depth) {
        switch (s.kind(i)) {
            case 1 -> out.append(s.getLong(i));
            case 2 -> out.append(JsNumber.toString(s.getDouble(i)));
            case 3 -> printChar(s.getChar(i));
            default -> untyped(s.get(i), depth + 1);
        }
    }

    /** {@link #unboxableSlot} of element {@code i} of the JsArray {@code arr}, a primitive element printed raw (no box). */
    private void unboxableArraySlot(Object arr, int i, int depth) {
        switch (JsArrays.kind(arr)) {
            case 1 -> out.append(JsArrays.longs(arr)[i]);
            case 2 -> out.append(JsNumber.toString(JsArrays.doubles(arr)[i]));
            case 3 -> printChar(JsArrays.chars(arr)[i]);
            default -> unboxableSlot(JsArrays.objects(arr)[i], depth);
        }
    }

    /** {@code is_list_cons}: a Custom of the shape of a list cell (tag 1, two fields, the second boxed). */
    private static boolean isListCons(Custom c) {
        return c.tag() == 1 && c.arity() == 2 && c.kind(1) == 0;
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
        if (Rt.isStr(v)) {
            printString(v); // EStr, ERope or (a literal) java.lang.String

            return;
        }
        switch (v) {
            case Long l -> out.append(l.longValue());
            case Double d -> out.append(JsNumber.toString(d));
            case ElmChar c -> printChar(c.code);

            case Tuple2 t -> {
                out.append('(');
                unboxableShapeSlot(t, 0, depth);
                out.append(',');
                unboxableShapeSlot(t, 1, depth);
                out.append(')');
            }
            case Tuple3 t -> {
                out.append('(');
                unboxableShapeSlot(t, 0, depth);
                out.append(',');
                unboxableShapeSlot(t, 1, depth);
                out.append(',');
                unboxableShapeSlot(t, 2, depth);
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
                for (int i = 0; i < r.arity(); i++) {
                    if (i > 0) {
                        out.append(", ");
                    }
                    out.append('f').append(i).append(" = ");
                    unboxableShapeSlot(r, i, depth);
                }
                out.append(" }");
            }
            case Closure ignored -> out.append("<function>");
            case DebugRender r -> out.append(r.debugRender());
            default -> {
                if (JsArrays.isArray(v)) {
                    out.append("Array.fromList [");
                    for (int i = 0, n = JsArrays.length(v); i < n; i++) {
                        if (i > 0) {
                            out.append(',');
                        }
                        unboxableArraySlot(v, i, depth);
                    }
                    out.append(']');
                } else {
                    out.append("<unknown_tag_").append(Structural.heapTag(v)).append('>');
                }
            }
        }
    }

    /** {@code print_list}. */
    private void untypedList(Object list, int depth) {
        out.append('[');
        boolean first = true;
        Object current = list;
        // A chunk run being printed (JVM phase 6 K7): current stays its view while element ri is printed.
        ListChunk run = null;
        int ri = 0;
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
            Object tail;
            if (current instanceof Custom c) {
                if (!isListCons(c)) {
                    if (!first) {
                        out.append(',');
                    }
                    out.append("<non_cons_custom>");
                    break;
                }
                if (!first) {
                    out.append(',');
                }
                first = false;
                unboxableShapeSlot(c, 0, depth);
                tail = c.get(1);
            } else if (current instanceof Cons c) {
                if (!first) {
                    out.append(',');
                }
                first = false;
                ListChunk ch = run != null ? run : c.chunk();
                if (ch == null) {
                    int hk = c.headKind();
                    if (hk != 0) {
                        printRaw(hk, headBits(c, hk));
                    } else {
                        untyped(c.head(), depth + 1);
                    }
                    tail = c.tail();
                } else {
                    int hk = ch.headKind();
                    if (hk != 0) {
                        printRaw(hk, runBits(ch, ri, hk));
                    } else {
                        untyped(ch.headAt(ri), depth + 1);
                    }
                    if (++ri < ch.run()) {
                        run = ch;
                        tail = current;
                    } else {
                        run = null;
                        ri = 0;
                        tail = ch.next();
                    }
                }
            } else {
                if (!first) {
                    out.append(',');
                }
                out.append("<non_cons_tag_").append(Structural.heapTag(current)).append('>');
                break;
            }
            current = tail;
        }
        out.append(']');
    }

    /** {@code print_custom}: {@code Ctor<tag>} and the fields. */
    private void untypedCustom(Custom c, int depth) {
        out.append("Ctor").append(Integer.toUnsignedString(c.tag() & 0xFFFF));
        for (int i = 0; i < c.arity(); i++) {
            int k = c.kind(i);
            if (k != 0) {
                long bits = slotBits(c, i, k);
                out.append(' ');
                ctorArg(() -> printRaw(k, bits));
                continue;
            }
            Object f = c.get(i);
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

    /**
     * {@link #typedField} of slot {@code i} of {@code s}, read in its kind: a raw Int, Float or Char slot is
     * printed from the primitive (no box) whenever {@link #typedSlot} would print it as that primitive.
     */
    private void typedShapeField(Shape s, int i, int typeId, int depth) {
        int k = s.kind(i);
        if (k == 0) {
            typed(s.get(i), typeId, depth + 1);
            return;
        }
        // typedSlot(v, k, typeId, depth - 1), from the raw slot.
        typedSlotRaw(k, slotBits(s, i, k), typeId, depth - 1);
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
        // A chunk run being printed (JVM phase 6 K7): current stays its view while element ri is printed.
        ListChunk run = null;
        int ri = 0;
        while (true) {
            if (current == null || isConstant(current)) {
                break;
            }
            Object head;
            Object tail;
            int headKind;
            long bits;
            if (current instanceof Cons c) {
                ListChunk ch = run != null ? run : c.chunk();
                if (ch == null) {
                    headKind = c.headKind();
                    bits = headKind == 0 ? 0 : headBits(c, headKind);
                    head = headKind == 0 ? c.head() : null;
                    tail = c.tail();
                } else {
                    headKind = ch.headKind();
                    bits = headKind == 0 ? 0 : runBits(ch, ri, headKind);
                    head = headKind == 0 ? ch.headAt(ri) : null;
                    if (++ri < ch.run()) {
                        run = ch;
                        tail = current;
                    } else {
                        run = null;
                        ri = 0;
                        tail = ch.next();
                    }
                }
            } else if (current instanceof Custom c && isListCons(c)) {
                headKind = c.kind(0);
                bits = headKind == 0 ? 0 : slotBits(c, 0, headKind);
                head = headKind == 0 ? c.get(0) : null;
                tail = c.get(1);
            } else {
                break;
            }
            if (!first) {
                out.append(',');
            }
            first = false;
            if (headKind != 0) {
                // The raw head: printPrimitive at a primitive element type, typedSlot at a wrapper, else
                // by its own kind (natively an assertion; a JVM box under another type prints its value).
                if (validType(elem) && tt.kind(elem) == TypeTable.KIND_PRIMITIVE) {
                    printPrimitiveRaw(headKind, bits, tt.primKind(elem));
                } else if (validType(elem) && tt.kind(elem) == TypeTable.KIND_WRAPPER) {
                    typedSlotRaw(headKind, bits, elem, depth);
                } else if (!validType(elem) && depth + 1 > MAX_DEPTH) {
                    out.append("...");
                } else {
                    printRaw(headKind, bits);
                }
                current = tail;
                continue;
            }
            headKind = kindOf(head);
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
            typedShapeField(t, 0, tt.fieldType(ff), depth);
            out.append(',');
            typedShapeField(t, 1, tt.fieldType(ff + 1), depth);
            out.append(')');
        } else if (v instanceof Tuple3 t && arity == 3) {
            out.append('(');
            typedShapeField(t, 0, tt.fieldType(ff), depth);
            out.append(',');
            typedShapeField(t, 1, tt.fieldType(ff + 1), depth);
            out.append(',');
            typedShapeField(t, 2, tt.fieldType(ff + 2), depth);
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
        int shown = Math.min(r.arity(), fc);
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
                typedShapeField(r, i, tt.fieldType(ff + i), depth);
            } else {
                out.append('f').append(i).append(" = ");
                unboxableShapeSlot(r, i, depth);
            }
        }
        out.append(" }");
    }

    private void typedCustom(Object v, int typeId, int depth) {
        int firstCtor = tt.firstCtor(typeId);
        int ctorCount = tt.ctorCount(typeId);
        if (v instanceof ElmTensor t) {
            // A tensor (HEAP_099), whatever the type declares (RuntimeExports.cpp print_typed_value): the MJS
            // form for linear-algebra's four types, the Tensor form otherwise.
            out.append(t.render(ElmTensor.isMjsTypeName(tt.typeName(typeId))));
            return;
        }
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
            int wk = w.wrappedKind();
            if (wk != 0) {
                // A raw Int, Float or Char: typed(box, t) prints a primitive box at a primitive or invalid
                // type by its own kind (untyped), at any other type through the same untyped fallback.
                if (f >= 0 && f < tt.ctorTableSize() && tt.ctorFieldCount(f) == 1) {
                    typedRawValue(wk, w.wrappedBits(), tt.fieldType(tt.ctorFirstField(f)), depth);
                } else if (depth > MAX_DEPTH) {
                    out.append("...");
                } else {
                    printRaw(wk, w.wrappedBits());
                }
                return;
            }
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
            if (c >= 0 && c < tt.ctorTableSize() && tt.ctorTag(c) == custom.tag()) {
                info = c;
                break;
            }
        }
        int size = custom.arity();
        if (info < 0 || tt.ctorFieldCount(info) != size) {
            out.append("<internals>");
            return;
        }
        out.append(tt.ctorName(info));
        int ff = tt.ctorFirstField(info);
        for (int i = 0; i < size; i++) {
            out.append(' ');
            int ft = tt.fieldType(ff + i);
            int slot = i;
            ctorArg(() -> typedShapeField(custom, slot, ft, depth));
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
        int ci = tt.findCtor(dictType, c.tag());
        if (ci < 0 || tt.ctorFieldCount(ci) != 5 || c.arity() != 5) {
            return;
        }
        if (c.kind(3) != 0 || c.kind(4) != 0) {
            return; // subtrees are boxed
        }
        int ff = tt.ctorFirstField(ci);
        dictEntries(c.get(3), tt.fieldType(ff + 3), depth + 1, keysOnly, first);
        if (!first[0]) {
            out.append(',');
        }
        first[0] = false;
        if (keysOnly) {
            typedShapeSlot(c, 1, tt.fieldType(ff + 1), depth);
        } else {
            out.append('(');
            typedShapeSlot(c, 1, tt.fieldType(ff + 1), depth);
            out.append(',');
            typedShapeSlot(c, 2, tt.fieldType(ff + 2), depth);
            out.append(')');
        }
        dictEntries(c.get(4), tt.fieldType(ff + 4), depth + 1, keysOnly, first);
    }

    /** {@code print_jsarray_elements}: a JsArray (JsArrays: {@code long[]}, {@code double[]}, {@code int[]} or {@code Object[]}). */
    private void jsArrayElements(Object arr, int elemType, int depth, boolean[] first) {
        if (arr == null || isConstant(arr) || !JsArrays.isArray(arr)) {
            return;
        }
        boolean typed = validType(elemType);
        int kind = JsArrays.kind(arr);
        // A primitive element prints from its raw value wherever typedSlot would print that primitive
        // (as typedShapeField decides for a raw slot); only a wrapper type over it needs the box.
        boolean raw = kind != 0 && (!typed
                || (tt.kind(elemType) == TypeTable.KIND_PRIMITIVE && tt.primKind(elemType) == primKindOfSlotKind(kind))
                || (tt.kind(elemType) != TypeTable.KIND_PRIMITIVE && tt.kind(elemType) != TypeTable.KIND_WRAPPER));
        for (int i = 0, n = JsArrays.length(arr); i < n; i++) {
            if (!first[0]) {
                out.append(',');
            }
            first[0] = false;
            if (raw) {
                switch (kind) {
                    case 1 -> out.append(JsArrays.longs(arr)[i]);
                    case 2 -> out.append(JsNumber.toString(JsArrays.doubles(arr)[i]));
                    default -> printChar(JsArrays.chars(arr)[i]);
                }
            } else if (kind != 0) {
                // A wrapper element type over a primitive array: typedSlot of the raw element.
                long bits = switch (kind) {
                    case 1 -> JsArrays.longs(arr)[i];
                    case 2 -> Double.doubleToRawLongBits(JsArrays.doubles(arr)[i]);
                    default -> JsArrays.chars(arr)[i];
                };
                typedSlotRaw(kind, bits, elemType, depth);
            } else {
                Object e = JsArrays.get(arr, i);
                if (typed) {
                    typedSlot(e, kindOf(e), elemType, depth);
                } else {
                    unboxableSlot(e, depth);
                }
            }
        }
    }

    /** {@code print_array_tree}: a JsArray of SubTree (ctor 0) / Leaf (ctor 1) nodes, in order. */
    private void arrayTree(Object tree, int elemType, int depth, boolean[] first) {
        if (depth > MAX_DEPTH || tree == null || isConstant(tree) || !JsArrays.isArray(tree)
                || JsArrays.kind(tree) != 0) {
            return;
        }
        for (Object n : JsArrays.objects(tree)) {
            if (!(n instanceof Custom node) || node.arity() != 1 || node.kind(0) != 0) {
                continue;
            }
            Object inner = node.get(0);
            if (node.tag() == 0) {
                arrayTree(inner, elemType, depth + 1, first);
            } else {
                jsArrayElements(inner, elemType, depth + 1, first);
            }
        }
    }

    /** {@code array_elem_type_id}: the element type, from the type of Array_elm_builtin's tail field. */
    private int arrayElemType(Custom c, int arrayType) {
        int ci = tt.findCtor(arrayType, c.tag());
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
                    ci = tt.findCtor(typeId, cc.tag());
                }
                if (c == null || ci < 0 || tt.ctorFieldCount(ci) != 1 || c.arity() != 1
                        || c.kind(0) != 0) {
                    out.append("<internals>");
                    return;
                }
                out.append("Set.fromList [");
                dictEntries(c.get(0), tt.fieldType(tt.ctorFirstField(ci)), depth + 1, true, first);
                out.append(']');
            }
            default -> {
                if (!(v instanceof Custom c) || c.arity() != 4) {
                    out.append("<internals>");
                    return;
                }
                int elem = arrayElemType(c, typeId);
                out.append("Array.fromList [");
                arrayTree(c.get(2), elem, depth + 1, first);
                jsArrayElements(c.get(3), elem, depth + 1, first);
                out.append(']');
            }
        }
    }
}
