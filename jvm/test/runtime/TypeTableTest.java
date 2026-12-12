package runtime;

import eco.runtime.TypeTable;
import runtime.support.T;

/** The serialised type table (design_docs/jvm-backend/type-table-format.md) and its decoder. */
public final class TypeTableTest {
    private TypeTableTest() {}

    public static void main(String[] args) {
        T t = T.start("TypeTableTest");

        String payload = "ecotypetable 1\n"
                + "types 3\n0 0 4\n1 4 0 1\n2 9 0 1\n"
                + "fields 1\n1 0\n"
                + "ctors 1\n65535 0 0 -2147483647\n"
                + "func_args 2\n7\n-1\n"
                + "strings 4\nBox\nfield0\na\\\\b\\nc\\r\n\n"
                + "type_meta 3\n-1 0 0\n0 3 1 5 6\n\n";
        TypeTable tt = TypeTable.parse(payload);
        t.eq("type count", 3, tt.typeCount());
        t.eq("kind", TypeTable.KIND_CUSTOM, tt.kind(1));
        t.eq("prim kind", TypeTable.PRIM_STRING, tt.primKind(0));
        t.eq("first ctor", 0, tt.firstCtor(1));
        t.eq("ctor count", 1, tt.ctorCount(1));
        t.eq("ctor tag 65535", 65535, tt.ctorTag(0));
        t.eq("bare bit stripped", 1, tt.ctorFieldCount(0));
        t.eq("find ctor by tag", 0, tt.findCtor(1, 0xFFFF));
        t.eq("find missing ctor", -1, tt.findCtor(1, 0));
        t.eq("ctor name", "Box", tt.ctorName(0));
        t.eq("field type", 0, tt.fieldType(0));
        t.eq("field name", "field0", tt.fieldName(0));
        t.eq("escaped string", "a\\b\nc\r", tt.string(2));
        t.eq("empty string line", "", tt.string(3));
        t.ok("has meta", tt.hasMeta());
        t.eq("builtin from meta", TypeTable.BUILTIN_SET, tt.builtinOf(1));
        t.eq("meta entry too short", TypeTable.BUILTIN_NONE, tt.builtinOf(2));

        // Missing sections are empty; no type_meta means name-based recognition.
        TypeTable dict = TypeTable.parse("ecotypetable 1\ntypes 1\n0 4 0 2\nctors 2\n1 0 0 0\n65535 1 0 5\n"
                + "strings 2\nRBEmpty_elm_builtin\nRBNode_elm_builtin\n");
        t.ok("no meta", !dict.hasMeta());
        t.eq("Dict by constructor name", TypeTable.BUILTIN_DICT, dict.builtinOf(0));
        t.eq("no fields section", 0, dict.fieldCount());
        TypeTable arr = TypeTable.parse("ecotypetable 1\ntypes 2\n0 4 0 1\n1 1 0\nctors 1\n0 0 0 4\nstrings 1\nArray_elm_builtin");
        t.eq("Array by name, no final newline", TypeTable.BUILTIN_ARRAY, arr.builtinOf(0));
        t.eq("List is never a builtin", TypeTable.BUILTIN_NONE, arr.builtinOf(1));

        // Entries too short for their kind read as zeros, as the native emitter writes them.
        TypeTable shortT = TypeTable.parse("ecotypetable 1\ntypes 3\n0 4\n1 2 2 0\n2 3 7\n");
        t.eq("short entry is Primitive Int", TypeTable.KIND_PRIMITIVE, shortT.kind(0));
        t.eq("short tuple data", 0, shortT.tupleArity(1));
        t.eq("short record data", 0, shortT.recordFieldCount(2));

        // Chunks may split anywhere.
        String full = "ecotypetable 1\ntypes 1\n0 0 4\nstrings 1\né😀\n";
        for (int cut = 0; cut <= full.length(); cut++) {
            TypeTable.register(new String[] {full.substring(0, cut), full.substring(cut)});
            if (!"é😀".equals(TypeTable.current().string(0))) {
                t.ok("chunk boundary at " + cut, false);
            }
        }
        t.ok("chunked registration", TypeTable.current().typeCount() == 1);
        TypeTable.register(new String[] {"ecotypetable 1\n"});
        t.eq("empty table", 0, TypeTable.current().typeCount());

        // Malformed tables fail loudly.
        t.throwsA("missing header", IllegalArgumentException.class, () -> TypeTable.parse("types 0\n"));
        t.throwsA("wrong version", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 2\n"));
        t.throwsA("unknown section", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\nkinds 0\n"));
        t.throwsA("count past the end", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\ntypes 2\n0 0 0\n"));
        t.throwsA("bad integer", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\ntypes 1\n0 x 0\n"));
        t.throwsA("double space", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\ntypes 1\n0  0\n"));
        t.throwsA("bad escape", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\nstrings 1\na\\t\n"));
        t.throwsA("section twice", IllegalArgumentException.class, () -> TypeTable.parse("ecotypetable 1\ntypes 0\ntypes 0\n"));
        t.done();
    }
}
