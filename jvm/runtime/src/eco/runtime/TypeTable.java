package eco.runtime;

import java.util.ArrayList;
import java.util.List;

/**
 * The program's type table: the {@code eco.type_table} op (runtime/src/codegen/Ops.td:529-560), which
 * says what each type id that {@code eco.dbg} and {@code Debug.toString} pass means. Natively the op
 * becomes the {@code EcoTypeGraph} globals rooted at {@code __eco_type_graph}
 * (runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp:157-520; layout in
 * runtime/src/allocator/TypeInfo.hpp); here the lowering serialises the op's six attributes as text
 * and the program's static initialiser hands it to {@link #register}. The format is specified in
 * design_docs/jvm-backend/type-table-format.md.
 *
 * <p>The decoded table keeps the native layout's meaning: a type id indexes {@link #types} by
 * position, and {@code fields}, {@code ctors}, {@code func_args} and {@code strings} are flat arrays
 * that entries refer to by first index and count.
 */
public final class TypeTable {
    // EcoTypeKind (TypeInfo.hpp; Compiler.GenerateMlir.TypeTable.typeKindToTag)
    public static final int KIND_PRIMITIVE = 0;
    public static final int KIND_LIST = 1;
    public static final int KIND_TUPLE = 2;
    public static final int KIND_RECORD = 3;
    public static final int KIND_CUSTOM = 4;
    public static final int KIND_FUNCTION = 5;
    public static final int KIND_POLYMORPHIC = 6;
    public static final int KIND_WRAPPER = 7;
    public static final int KIND_NULLABLE = 8;
    public static final int KIND_TAGGED = 9;

    // EcoPrimKind
    public static final int PRIM_INT = 0;
    public static final int PRIM_FLOAT = 1;
    public static final int PRIM_CHAR = 2;
    public static final int PRIM_BOOL = 3;
    public static final int PRIM_STRING = 4;
    public static final int PRIM_UNIT = 5;

    // EcoBuiltin
    public static final int BUILTIN_NONE = 0;
    public static final int BUILTIN_MAYBE = 1;
    public static final int BUILTIN_DICT = 2;
    public static final int BUILTIN_SET = 3;
    public static final int BUILTIN_ARRAY = 4;

    /** The format's first line. */
    public static final String MAGIC = "ecotypetable 1";

    /** The raw {@code types} entries, {@code [id, kind, ...]}, by position. */
    final long[][] types;
    /** The {@code fields} entries: name index and type id. */
    final int[] fieldName;
    final int[] fieldType;
    /** The {@code ctors} entries: tag, name index, first field, field count. */
    final int[] ctorId;
    final int[] ctorName;
    final int[] ctorFirstField;
    final int[] ctorFieldCount;
    /** The {@code func_args} type ids. */
    final int[] funcArgs;
    /** The {@code strings}. */
    final String[] strings;
    /** The {@code type_meta} entries, or null when the op has none. */
    final long[][] meta;

    private static volatile TypeTable current;

    private TypeTable(long[][] types, long[][] fields, long[][] ctors, long[][] funcArgs, String[] strings,
            long[][] meta) {
        this.types = types;
        int nf = fields.length;
        fieldName = new int[nf];
        fieldType = new int[nf];
        for (int i = 0; i < nf; i++) {
            // An entry of the wrong shape reads as zeros, as EcoToLLVMGlobals.cpp writes it.
            long[] f = fields[i];
            if (f.length >= 2) {
                fieldName[i] = (int) f[0];
                fieldType[i] = (int) f[1];
            }
        }
        int nc = ctors.length;
        ctorId = new int[nc];
        ctorName = new int[nc];
        ctorFirstField = new int[nc];
        ctorFieldCount = new int[nc];
        for (int i = 0; i < nc; i++) {
            long[] c = ctors[i];
            if (c.length >= 4) {
                ctorId[i] = (int) c[0];
                ctorName[i] = (int) c[1];
                ctorFirstField[i] = (int) c[2];
                ctorFieldCount[i] = (int) c[3];
            }
        }
        this.funcArgs = new int[funcArgs.length];
        for (int i = 0; i < funcArgs.length; i++) {
            this.funcArgs[i] = funcArgs[i].length > 0 ? (int) funcArgs[i][0] : 0;
        }
        this.strings = strings;
        this.meta = meta;
    }

    /**
     * Registers the program's type table, the concatenation of {@code chunks} in the format of
     * type-table-format.md. Called once from the generated program's static initialiser (each chunk is
     * one {@code ldc} constant, at most 65,535 bytes of modified UTF-8). A later call replaces the
     * table. A malformed table throws {@link IllegalArgumentException}.
     */
    public static void register(String[] chunks) {
        StringBuilder sb = new StringBuilder();
        for (String c : chunks) {
            sb.append(c);
        }
        current = parse(sb.toString());
    }

    /** Returns the registered table, or null before {@link #register}. */
    public static TypeTable current() {
        return current;
    }

    /** Registers {@code table} directly (tests). */
    public static void install(TypeTable table) {
        current = table;
    }

    /** Parses {@code payload} (type-table-format.md). */
    public static TypeTable parse(String payload) {
        List<String> lines = splitLines(payload);
        int at = 0;
        if (lines.isEmpty() || !lines.get(0).equals(MAGIC)) {
            throw new IllegalArgumentException("type table: missing header line \"" + MAGIC + "\"");
        }
        at++;
        long[][] types = new long[0][];
        long[][] fields = new long[0][];
        long[][] ctors = new long[0][];
        long[][] funcArgs = new long[0][];
        String[] strings = new String[0];
        long[][] meta = null;
        boolean[] seen = new boolean[6];
        while (at < lines.size()) {
            String header = lines.get(at++);
            int sp = header.indexOf(' ');
            if (sp < 0) {
                throw new IllegalArgumentException("type table: bad section header \"" + header + "\"");
            }
            String name = header.substring(0, sp);
            int count;
            try {
                count = Integer.parseInt(header.substring(sp + 1));
            } catch (NumberFormatException e) {
                throw new IllegalArgumentException("type table: bad count in \"" + header + "\"");
            }
            if (count < 0 || at + count > lines.size()) {
                throw new IllegalArgumentException("type table: section " + name + " runs past the end");
            }
            int which = switch (name) {
                case "types" -> 0;
                case "fields" -> 1;
                case "ctors" -> 2;
                case "func_args" -> 3;
                case "strings" -> 4;
                case "type_meta" -> 5;
                default -> throw new IllegalArgumentException("type table: unknown section " + name);
            };
            if (seen[which]) {
                throw new IllegalArgumentException("type table: section " + name + " twice");
            }
            seen[which] = true;
            if (which == 4) {
                strings = new String[count];
                for (int i = 0; i < count; i++) {
                    strings[i] = unescape(lines.get(at + i));
                }
            } else {
                long[][] rows = new long[count][];
                for (int i = 0; i < count; i++) {
                    rows[i] = parseInts(lines.get(at + i));
                }
                switch (which) {
                    case 0 -> types = rows;
                    case 1 -> fields = rows;
                    case 2 -> ctors = rows;
                    case 3 -> funcArgs = rows;
                    default -> meta = rows;
                }
            }
            at += count;
        }
        return new TypeTable(types, fields, ctors, funcArgs, strings, meta);
    }

    private static List<String> splitLines(String s) {
        List<String> out = new ArrayList<>();
        int start = 0;
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) == '\n') {
                out.add(s.substring(start, i));
                start = i + 1;
            }
        }
        if (start < s.length()) {
            out.add(s.substring(start)); // a last line without its LF
        }
        return out;
    }

    private static long[] parseInts(String line) {
        if (line.isEmpty()) {
            return new long[0];
        }
        String[] parts = line.split(" ", -1);
        long[] out = new long[parts.length];
        for (int i = 0; i < parts.length; i++) {
            try {
                out[i] = Long.parseLong(parts[i]);
            } catch (NumberFormatException e) {
                throw new IllegalArgumentException("type table: bad integer \"" + parts[i] + "\" in \"" + line + "\"");
            }
        }
        return out;
    }

    private static String unescape(String line) {
        if (line.indexOf('\\') < 0) {
            return line;
        }
        StringBuilder sb = new StringBuilder(line.length());
        for (int i = 0; i < line.length(); i++) {
            char c = line.charAt(i);
            if (c != '\\') {
                sb.append(c);
                continue;
            }
            if (i + 1 >= line.length()) {
                throw new IllegalArgumentException("type table: string ends in a backslash: \"" + line + "\"");
            }
            char e = line.charAt(++i);
            switch (e) {
                case '\\' -> sb.append('\\');
                case 'n' -> sb.append('\n');
                case 'r' -> sb.append('\r');
                default -> throw new IllegalArgumentException("type table: bad escape \\" + e + " in \"" + line + "\"");
            }
        }
        return sb.toString();
    }

    // --- Accessors (TypeGraph.hpp) -----------------------------------------------------------------

    /** Returns the number of types. */
    public int typeCount() {
        return types.length;
    }

    /** Returns whether {@code id} is a type id of this table. */
    public boolean valid(int id) {
        return id >= 0 && id < types.length;
    }

    private long at(int id, int i) {
        long[] t = types[id];
        return i < t.length ? t[i] : 0;
    }

    /**
     * Returns the kind of type {@code id}. An entry with fewer than three elements reads as a
     * Primitive Int, as the native emitter writes it as zero bytes.
     */
    public int kind(int id) {
        return types[id].length < 3 ? KIND_PRIMITIVE : (int) at(id, 1);
    }

    /** Returns data word {@code i} (0-based, after id and kind) of type {@code id}, 0 when absent. */
    public int data(int id, int i) {
        long[] t = types[id];
        int k = kind(id);
        // Too short an entry for its kind leaves the native data zero (EcoToLLVMGlobals.cpp).
        int need = switch (k) {
            case KIND_TUPLE, KIND_FUNCTION -> 5;
            case KIND_RECORD, KIND_CUSTOM, KIND_WRAPPER, KIND_TAGGED -> 4;
            case KIND_NULLABLE -> 7;
            default -> 3;
        };
        if (t.length < need) {
            return 0;
        }
        return (int) at(id, 2 + i);
    }

    public int primKind(int id) {
        return data(id, 0) & 0xFF;
    }

    public int listElem(int id) {
        return data(id, 0);
    }

    public int tupleArity(int id) {
        return data(id, 0) & 0xFFFF;
    }

    public int tupleFirstField(int id) {
        return data(id, 1);
    }

    public int recordFirstField(int id) {
        return data(id, 0);
    }

    public int recordFieldCount(int id) {
        return data(id, 1);
    }

    /** First constructor of a Custom, Wrapper or Tagged type (and, as natively, word 0 of any other kind). */
    public int firstCtor(int id) {
        return data(id, 0);
    }

    /** Constructor count of a Custom, Wrapper or Tagged type (and word 1 of any other kind). */
    public int ctorCount(int id) {
        return data(id, 1);
    }

    public int nullableFieldType(int id) {
        return data(id, 0);
    }

    public int nullableNullName(int id) {
        return data(id, 1);
    }

    public int nullableValueName(int id) {
        return data(id, 2);
    }

    public boolean nullableNullIsNullCons(int id) {
        return data(id, 3) != 0;
    }

    public int nullableNullIndex(int id) {
        return data(id, 4);
    }

    /** Returns string {@code idx}, or null. */
    public String string(int idx) {
        return idx >= 0 && idx < strings.length ? strings[idx] : null;
    }

    public int fieldCount() {
        return fieldType.length;
    }

    public int ctorTableSize() {
        return ctorId.length;
    }

    /** Returns the type of entry {@code i} of {@code fields}, or -1. */
    public int fieldType(int i) {
        return i >= 0 && i < fieldType.length ? fieldType[i] : -1;
    }

    /** Returns the name of entry {@code i} of {@code fields}, or null. */
    public String fieldName(int i) {
        return i >= 0 && i < fieldName.length ? string(fieldName[i]) : null;
    }

    /**
     * Returns the index in {@code ctors} of the constructor of type {@code typeId} whose tag is
     * {@code tag}, or -1 (TypeGraph.cpp {@code findCtor}: a tag need not be the index).
     */
    public int findCtor(int typeId, int tag) {
        int first = firstCtor(typeId);
        int n = ctorCount(typeId);
        for (int i = 0; i < n; i++) {
            int c = first + i;
            if (c >= 0 && c < ctorId.length && ctorId[c] == tag) {
                return c;
            }
        }
        return -1;
    }

    /** Returns the name of constructor {@code c} (an index in {@code ctors}), or null. */
    public String ctorName(int c) {
        return string(ctorName[c]);
    }

    public int ctorTag(int c) {
        return ctorId[c];
    }

    public int ctorFirstField(int c) {
        return ctorFirstField[c];
    }

    /** The field count of constructor {@code c}, without a Tagged type's bare bit 31. */
    public int ctorFieldCount(int c) {
        return ctorFieldCount[c] & 0x7FFFFFFF;
    }

    /** The {@code type_meta} row of {@code id} ({@code nameIndex builtin flags item...}), or null. */
    private long[] metaRow(int id) {
        return meta != null && id >= 0 && id < meta.length && meta[id].length >= 3 ? meta[id] : null;
    }

    /**
     * The source name of type {@code id} from {@code type_meta} (TypeGraph.cpp {@code typeName}), or
     * null when the table has no meta for it or its name index is the none value (0xFFFFFFFF).
     */
    public String typeName(int id) {
        long[] m = metaRow(id);
        if (m == null || m[0] < 0 || (m[0] & 0xFFFFFFFFL) == 0xFFFFFFFFL) {
            return null;
        }
        return string((int) m[0]);
    }

    /**
     * The {@code type_meta} flags of {@code id} (TypeInfo.hpp {@code kTypeOpaque} 1,
     * {@code kTypeFunctionBearing} 2; TypeGraph.cpp {@code isOpaque}, {@code isFunctionBearing}), or 0 when the
     * table has no meta for it.
     */
    public int typeFlags(int id) {
        long[] m = metaRow(id);
        return m == null ? 0 : (int) m[2];
    }

    /**
     * Entry {@code i} of {@code func_args} (the argument types of function types; TypeGraph.cpp reads
     * {@code function_arg_type_ids[i]}), or -1 (kNoType) when there is none.
     */
    public int funcArg(int i) {
        return i >= 0 && i < funcArgs.length ? funcArgs[i] : -1;
    }

    /**
     * The number of type arguments of {@code id} recorded in {@code type_meta} (TypeGraph.cpp
     * {@code typeArgCount}): 0 for an invalid id, a record (whose items are its name order) or a type
     * without meta.
     */
    public int typeArgCount(int id) {
        if (!valid(id) || kind(id) == KIND_RECORD) {
            return 0;
        }
        long[] m = metaRow(id);
        return m == null ? 0 : m.length - 3;
    }

    /**
     * Type argument {@code i} of {@code id} from {@code type_meta} (TypeGraph.cpp {@code typeArg}), or
     * -1 (kNoType) when there is none.
     */
    public int typeArg(int id, int i) {
        long[] m = metaRow(id);
        return m == null || i < 0 || 3 + i >= m.length ? -1 : (int) m[3 + i];
    }

    /**
     * The slot of record {@code id}'s {@code k}-th field in field-name order (TypeGraph.cpp
     * {@code recordSlotInNameOrder}): from {@code type_meta}'s items, or {@code k} itself when there is
     * no such item.
     */
    public int recordSlotInNameOrder(int id, int k) {
        long[] m = metaRow(id);
        return m == null || k < 0 || 3 + k >= m.length ? k : (int) m[3 + k];
    }

    /** Returns whether the table has {@code type_meta}. */
    public boolean hasMeta() {
        return meta != null;
    }

    /**
     * Returns which builtin type {@code id} is (TypeGraph.cpp {@code builtinOf}): from
     * {@code type_meta} when present, else, for a Custom or Wrapper type, by elm/core's constructor
     * names.
     */
    public int builtinOf(int id) {
        if (meta != null && id >= 0 && id < meta.length) {
            long[] m = meta[id];
            return m.length >= 3 ? (int) (m[1] & 0xFF) : BUILTIN_NONE;
        }
        if (!valid(id)) {
            return BUILTIN_NONE;
        }
        int k = kind(id);
        if (k != KIND_CUSTOM && k != KIND_WRAPPER) {
            return BUILTIN_NONE;
        }
        if (hasCtorNamed(id, "RBNode_elm_builtin") || hasCtorNamed(id, "RBEmpty_elm_builtin")) {
            return BUILTIN_DICT;
        }
        if (hasCtorNamed(id, "Set_elm_builtin")) {
            return BUILTIN_SET;
        }
        if (hasCtorNamed(id, "Array_elm_builtin")) {
            return BUILTIN_ARRAY;
        }
        return BUILTIN_NONE;
    }

    private boolean hasCtorNamed(int id, String name) {
        int first = firstCtor(id);
        int n = ctorCount(id);
        for (int i = 0; i < n; i++) {
            int c = first + i;
            if (c >= 0 && c < ctorId.length && name.equals(string(ctorName[c]))) {
                return true;
            }
        }
        return false;
    }
}
