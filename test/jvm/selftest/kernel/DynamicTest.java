package kernel;

import static kernel.support.DynamicFixture.BOOL;
import static kernel.support.DynamicFixture.DICT_SI;
import static kernel.support.DynamicFixture.FLOAT;
import static kernel.support.DynamicFixture.FN_INT_STRING;
import static kernel.support.DynamicFixture.INT;
import static kernel.support.DynamicFixture.JSON_VALUE;
import static kernel.support.DynamicFixture.LIST_INT;
import static kernel.support.DynamicFixture.MAYBE_INT;
import static kernel.support.DynamicFixture.RECORD_AB;
import static kernel.support.DynamicFixture.SHAPE;
import static kernel.support.DynamicFixture.STRING;
import static kernel.support.DynamicFixture.TUPLE_IS;
import static kernel.support.DynamicFixture.VAR;

import eco.kernel.experimental.Dynamic;
import eco.kernel.experimental.JsonAuto;
import eco.kernel.elm.json.Decoders;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import java.util.List;
import kernel.support.DynamicFixture;
import kernel.support.KT;

/**
 * Self-test of eco/experimental's Dynamic kernel (eco.kernel.experimental.Dynamic, a port of
 * experimental-kernel/src/eco-experimental/Dynamic/DynamicExports.cpp) over the fixture type table of
 * {@link DynamicFixture}: the object's shape and equality, raw primitives, children, field and constructor
 * lookup, type descriptions and names, and {@code toString}.
 */
public final class DynamicTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private DynamicTest() {}

    private static List<Object> items(Object l) {
        List<Object> out = new ArrayList<>();
        for (Object p = l; p instanceof Cons c; p = c.tail()) {
            out.add(c.head());
        }
        return out;
    }

    private static String strings(Object l) {
        StringBuilder sb = new StringBuilder();
        for (Object x : items(l)) {
            sb.append(sb.isEmpty() ? "" : ",").append(Rt.str(x));
        }
        return sb.toString();
    }

    private static String ints(Object l) {
        StringBuilder sb = new StringBuilder();
        for (Object x : items(l)) {
            sb.append(sb.isEmpty() ? "" : ",").append(x);
        }
        return sb.toString();
    }

    public static void main(String[] args) {
        DynamicFixture.install();
        KT t = KT.start("DynamicTest");

        // The object (DynamicHeap.hpp): Custom 0xFFFA [type id, payload], raw primitives kept raw.
        Object d42 = Dynamic.from_typed_Int(42, INT);
        t.ok("a Dynamic is Custom 0xFFFA of two fields", d42 instanceof Custom c && c.tag() == 0xFFFA
                && c.arity() == 2);
        t.eq("typeIdOf", 0L, Dynamic.typeIdOf(d42));
        t.eq("unsafeValue_Int", 42L, Dynamic.unsafeValue_Int(d42));
        t.eq("unsafeValue_Float", 2.5, Dynamic.unsafeValue_Float(Dynamic.from_typed_Float(2.5, FLOAT)));
        t.eq("unsafeValue_Char", (int) 'x', Dynamic.unsafeValue_Char(Dynamic.from_typed_Char('x', 2)));
        t.eq("unsafeValue boxed", "s", Dynamic.unsafeValue(Dynamic.from_typed(es("s"), STRING)));
        t.eq("toString Int", "42", Rt.str(Dynamic.toString(d42)));
        t.eq("toString String", "\"s\"", Rt.str(Dynamic.toString(Dynamic.from_typed(es("s"), STRING))));
        t.eq("isSupported", Boolean.TRUE, Dynamic.isSupported());
        Object w = Dynamic.witnessFor_typed(Empty.INSTANCE, SHAPE);
        t.ok("witness is Custom 0 [id]", w instanceof Custom c && c.tag() == 0 && Long.valueOf(SHAPE).equals(c.get(0)));
        t.throwsA("plain from fails", IllegalStateException.class, () -> Dynamic.from(es("x")));
        t.throwsA("plain witnessFor fails", IllegalStateException.class, () -> Dynamic.witnessFor(Empty.INSTANCE));

        // Equality: the ids, then the payloads (decision 2).
        t.ok("equal ints", Structural.equal(Dynamic.from_typed_Int(7, INT), Dynamic.from_typed_Int(7, INT)));
        t.ok("Int 1 /= Float 1", !Structural.equal(Dynamic.from_typed_Int(1, INT), Dynamic.from_typed_Float(1.0, FLOAT)));
        t.ok("unequal payloads", !Structural.equal(Dynamic.from_typed_Int(7, INT), Dynamic.from_typed_Int(8, INT)));

        // Records: children in field-name order; fields by name.
        Object rec = Dynamic.from_typed(Shapes.record(1L, es("x")), RECORD_AB);
        List<Object> kids = items(Dynamic.children(rec));
        t.eq("record children", 2, kids.size());
        t.eq("child a", 1L, Dynamic.unsafeValue(kids.get(0)));
        t.eq("child a's type", (long) INT, Dynamic.typeIdOf(kids.get(0)));
        t.eq("child b's type", (long) STRING, Dynamic.typeIdOf(kids.get(1)));
        t.eq("fieldIndex b", 1L, Dynamic.fieldIndex(es("b"), rec));
        t.eq("fieldIndex z", -1L, Dynamic.fieldIndex(es("z"), rec));
        t.eq("childAt 1", "x", Dynamic.unsafeValue(Dynamic.childAt(1, rec)));
        t.same("childAt 5 is d itself", rec, Dynamic.childAt(5, rec));
        t.eq("fieldNames", "a,b", strings(Dynamic.fieldNames(RECORD_AB)));
        t.eq("fieldTypes", INT + "," + STRING, ints(Dynamic.fieldTypes(RECORD_AB)));
        t.eq("record typeName", "{ a : Int, b : String }", Rt.str(Dynamic.typeName(RECORD_AB)));
        t.eq("record kind", 11L, Dynamic.typeKind(RECORD_AB));
        t.eq("record toString", "{ a = 1, b = \"x\" }", Rt.str(Dynamic.toString(rec)));

        // Custom types: constructor names, arguments, nullary constructors.
        Object rect = Dynamic.from_typed(Shapes.custom(1, 1L, 2L), SHAPE);
        t.eq("ctorNameOf Rect", "Rect", Rt.str(Dynamic.ctorNameOf(rect)));
        t.eq("Rect children", "1,2", ints(listOfPayloads(Dynamic.children(rect))));
        t.eq("ctorNameOf Dot", "Dot", Rt.str(Dynamic.ctorNameOf(Dynamic.from_typed(NullCons.of(2), SHAPE))));
        t.eq("ctorNameOf Nothing", "Nothing", Rt.str(Dynamic.ctorNameOf(Dynamic.from_typed(Empty.INSTANCE, MAYBE_INT))));
        t.eq("ctorNameOf a record", "", Rt.str(Dynamic.ctorNameOf(rec)));
        t.eq("ctorNames", "Circle,Rect,Dot", strings(Dynamic.ctorNames(SHAPE)));
        t.eq("ctorArgs Rect", "0,0", ints(Dynamic.ctorArgs(SHAPE, 1)));
        t.eq("ctorArgs Circle", "1", ints(Dynamic.ctorArgs(SHAPE, 0)));
        t.eq("ctorArgs out of range", "", ints(Dynamic.ctorArgs(SHAPE, 9)));
        t.eq("custom kind", 12L, Dynamic.typeKind(SHAPE));
        t.eq("custom typeName", "Main.Shape", Rt.str(Dynamic.typeName(SHAPE)));
        t.eq("Maybe typeName", "Maybe.Maybe Int", Rt.str(Dynamic.typeName(MAYBE_INT)));
        t.eq("Maybe typeArgs", "0", ints(Dynamic.typeArgs(MAYBE_INT)));
        t.eq("Rect toString", "Rect 1 2", Rt.str(Dynamic.toString(rect)));

        // Lists, tuples, Dicts.
        Object lst = Dynamic.from_typed(Shapes.cons(3L, Shapes.cons(4L, Empty.INSTANCE)), LIST_INT);
        t.eq("list children", "3,4", ints(listOfPayloads(Dynamic.children(lst))));
        t.eq("list kind", 6L, Dynamic.typeKind(LIST_INT));
        t.eq("list typeArgs", "0", ints(Dynamic.typeArgs(LIST_INT)));
        Object tup = Dynamic.from_typed(Shapes.tuple2(5L, es("t")), TUPLE_IS);
        t.eq("tuple typeName", "( Int, String )", Rt.str(Dynamic.typeName(TUPLE_IS)));
        t.eq("tuple typeArgs", INT + "," + STRING, ints(Dynamic.typeArgs(TUPLE_IS)));
        t.eq("tuple child 1", "t", Dynamic.unsafeValue(Dynamic.childAt(1, tup)));
        Object dictResult = Decoders.runOnString(JsonAuto.decoder(DICT_SI), es("{\"b\":2,\"a\":1}"));
        Object dict = ((Custom) dictResult).get(0);
        List<Object> entries = items(Dynamic.children(Dynamic.from_typed(dict, DICT_SI)));
        t.eq("dict children: keys and values in key order", 4, entries.size());
        t.eq("dict first key", "a", Dynamic.unsafeValue(entries.get(0)));
        t.eq("dict first value", 1L, Dynamic.unsafeValue(entries.get(1)));
        t.eq("dict kind", 8L, Dynamic.typeKind(DICT_SI));
        t.eq("dict typeArgs", STRING + "," + INT, ints(Dynamic.typeArgs(DICT_SI)));
        t.eq("dict typeName", "Dict.Dict String Int", Rt.str(Dynamic.typeName(DICT_SI)));

        // Functions, opaque types, type variables, ids outside the table.
        t.eq("function kind", 13L, Dynamic.typeKind(FN_INT_STRING));
        t.eq("functionArgs", INT + "," + STRING, ints(Dynamic.functionArgs(FN_INT_STRING)));
        t.eq("function typeName", "Int -> String", Rt.str(Dynamic.typeName(FN_INT_STRING)));
        t.eq("Json.Value is opaque", 14L, Dynamic.typeKind(JSON_VALUE));
        t.eq("primitive kinds", "0,1,2,3,4,5", Dynamic.typeKind(INT) + "," + Dynamic.typeKind(FLOAT) + ","
                + Dynamic.typeKind(2) + "," + Dynamic.typeKind(STRING) + "," + Dynamic.typeKind(BOOL) + ","
                + Dynamic.typeKind(5));
        t.eq("a type variable", 15L, Dynamic.typeKind(VAR));
        t.eq("an id outside the table", 15L, Dynamic.typeKind(999));
        t.eq("typeName outside the table", "a", Rt.str(Dynamic.typeName(999)));
        t.eq("children of an Int", 0, items(Dynamic.children(d42)).size());
        t.eq("Char payload", (int) 'q', ((ElmChar) Dynamic.unsafeValue(Dynamic.from_typed_Char('q', 2))).code);

        t.done();
    }

    private static Object listOfPayloads(Object dynamics) {
        List<Object> xs = items(dynamics);
        Object l = Empty.INSTANCE;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = Shapes.cons(Dynamic.unsafeValue(xs.get(i)), l);
        }
        return l;
    }
}
