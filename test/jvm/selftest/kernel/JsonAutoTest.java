package kernel;

import static kernel.support.DynamicFixture.DICT_SI;
import static kernel.support.DynamicFixture.FLOAT;
import static kernel.support.DynamicFixture.FN_INT_STRING;
import static kernel.support.DynamicFixture.INT;
import static kernel.support.DynamicFixture.LIST_INT;
import static kernel.support.DynamicFixture.LIST_SHAPE;
import static kernel.support.DynamicFixture.MAYBE_INT;
import static kernel.support.DynamicFixture.MAYBE_MAYBE_INT;
import static kernel.support.DynamicFixture.RECORD_AB;
import static kernel.support.DynamicFixture.SHAPE;
import static kernel.support.DynamicFixture.STRING;
import static kernel.support.DynamicFixture.TUPLE_IS;

import eco.kernel.experimental.Dynamic;
import eco.kernel.experimental.JsonAuto;
import eco.kernel.elm.html.JsonRead;
import eco.kernel.elm.json.Decoders;
import eco.kernel.elm.json.JsonParser;
import eco.kernel.elm.json.JsonValue;
import eco.kernel.elm.json.JsonWriter;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import kernel.support.DynamicFixture;
import kernel.support.KT;

/**
 * Self-test of eco/experimental's Json.Auto kernel (eco.kernel.experimental.JsonAuto, a port of
 * experimental-kernel/src/eco-experimental/JsonAuto/JsonAutoExports.cpp, with the mapping of
 * runtime/src/allocator/JsonMapping.cpp and the decoder of elm-kernel/src/json/JsonExports.cpp:1033-1666)
 * and of elm/json's hooks for it: the mapping's text, views read by the writer, {@code ==}, handwritten decoders
 * and the HTML reader, and the auto decoder's values and errors.
 */
public final class JsonAutoTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private JsonAutoTest() {}

    private static Object enc(Object v, int type) {
        return JsonAuto.fromDynamic(Dynamic.from_typed(v, type));
    }

    private static String text(Object v, int type) {
        return JsonWriter.write(enc(v, type), 0);
    }

    private static Object parse(String s) {
        return JsonParser.parse(es(s)).value();
    }

    private static boolean isOk(Object r) {
        return ((Custom) r).tag() == 0;
    }

    private static Object payload(Object r) {
        return ((Custom) r).get(0);
    }

    /** The error of the {@code Err} result {@code r} as a path and message: {@code .a[1]: Expecting ... | value}. */
    private static String err(Object r) {
        if (isOk(r)) {
            return "Ok";
        }
        StringBuilder sb = new StringBuilder();
        Object e = payload(r);
        while (true) {
            Custom c = (Custom) e;
            switch (c.tag()) {
                case 0 -> {
                    sb.append('.').append(Rt.str(c.get(0)));
                    e = c.get(1);
                }
                case 1 -> {
                    sb.append('[').append(c.get(0)).append(']');
                    e = c.get(1);
                }
                default -> {
                    return sb.append(": ").append(Rt.str(c.get(0))).append(" | ")
                            .append(JsonWriter.write(c.get(1), 0)).toString();
                }
            }
        }
    }

    private static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    public static void main(String[] args) {
        DynamicFixture.install();
        KT t = KT.start("JsonAutoTest");
        Object ab = Shapes.record(1L, es("x"));
        Object rect = Shapes.custom(1, 1L, 2L);

        // The mapping, written (decisions O1-O4).
        t.eq("Int", "5", text(5L, INT));
        t.eq("Float", "1.5", text(1.5, FLOAT));
        t.eq("NaN is null", "null", text(Double.NaN, FLOAT));
        t.eq("record", "{\"a\":1,\"b\":\"x\"}", text(ab, RECORD_AB));
        t.eq("indented record", "{\n  \"a\": 1,\n  \"b\": \"x\"\n}", JsonWriter.write(enc(ab, RECORD_AB), 2));
        t.eq("Rect", "{\"tag\":\"Rect\",\"contents\":[1,2]}", text(rect, SHAPE));
        t.eq("Circle", "{\"tag\":\"Circle\",\"contents\":1.5}", text(Shapes.custom(0, 1.5), SHAPE));
        t.eq("Dot", "{\"tag\":\"Dot\"}", text(NullCons.of(2), SHAPE));
        t.eq("Nothing", "null", text(Empty.INSTANCE, MAYBE_INT));
        t.eq("Just 5", "5", text(Shapes.custom(0, 5L), MAYBE_INT));
        t.eq("Maybe (Maybe Int): Just Nothing", "[null]",
                text(Shapes.custom(0, Empty.INSTANCE), MAYBE_MAYBE_INT));
        t.eq("Maybe (Maybe Int): Nothing", "[]", text(Empty.INSTANCE, MAYBE_MAYBE_INT));
        t.eq("tuple", "[4,\"four\"]", text(Shapes.tuple2(4L, es("four")), TUPLE_IS));
        t.eq("function: the sentinel", "{\"$eco\":\"Json.Auto cannot encode Int -> String\"}", text("f", FN_INT_STRING));
        t.eq("list of customs", "[{\"tag\":\"Dot\"},{\"tag\":\"Rect\",\"contents\":[1,2]}]",
                text(list(NullCons.of(2), rect), LIST_SHAPE));
        t.eq("a view inside a Value", "[[3,4],1]", JsonWriter.write(JsonValue.arrayForm(new Object[] {
            enc(list(3L, 4L), LIST_INT), JsonValue.makeInt(1)}), 0));

        // Views: the forms, equality as JSON, the HTML reader.
        Object view = enc(ab, RECORD_AB);
        t.ok("a record encodes to a view", view instanceof Custom c && c.tag() == JsonValue.K_VIEW);
        t.ok("a scalar encodes to its plain form", JsonValue.classify(enc(5L, INT)) == JsonValue.Kind.INT);
        t.ok("view == parsed text, any member order", Structural.equal(view, parse("{\"b\":\"x\",\"a\":1.0}")));
        t.ok("parsed text == view", Structural.equal(parse("{\"b\":\"x\",\"a\":1}"), view));
        t.ok("view /= other object", !Structural.equal(view, parse("{\"a\":1}")));
        t.eq("a view hashes like its parsed text (ValueHash)", eco.runtime.ValueHash.hash(parse("{\"b\":\"x\",\"a\":1}")),
                eco.runtime.ValueHash.hash(view));
        t.eq("a list view hashes like its parsed text", eco.runtime.ValueHash.hash(parse("[3,4]")),
                eco.runtime.ValueHash.hash(enc(list(3L, 4L), LIST_INT)));
        t.ok("tuple view == list view", Structural.equal(enc(Shapes.tuple2(1L, es("a")), TUPLE_IS), parse("[1,\"a\"]")));
        t.ok("expandView gives an object form", JsonValue.classify(JsonValue.expandView(view)) == JsonValue.Kind.OBJECT);
        t.eq("JsonRead joins a view array", "3,4", JsonRead.jsToString(enc(list(3L, 4L), LIST_INT)));
        t.ok("JsonRead sees a record view as an object", JsonRead.kind(view) == JsonRead.Kind.OBJECT);

        // Handwritten decoders on views.
        Object field = Decoders.decoder(Decoders.DEC_FIELD, es("a"), Decoders.decoder0(Decoders.DEC_INT));
        t.eq("field on a view", 1L, payload(Decoders.run(field, view)));
        Object listInt = Decoders.decoder(Decoders.DEC_LIST, Decoders.decoder0(Decoders.DEC_INT));
        t.ok("list on a view", Structural.equal(list(3L, 4L), payload(Decoders.run(listInt, enc(list(3L, 4L), LIST_INT)))));
        Object missing = Decoders.run(Decoders.decoder(Decoders.DEC_FIELD, es("z"), Decoders.decoder0(Decoders.DEC_INT)), view);
        t.ok("a missing field fails showing the view itself", !isOk(missing)
                && ((Custom) payload(missing)).get(1) == view);
        t.ok("string on a view fails", !isOk(Decoders.run(Decoders.decoder0(Decoders.DEC_STRING), view)));

        // The auto decoder.
        t.same("a view of the same type comes back at once", ab, payload(Decoders.run(JsonAuto.decoder(RECORD_AB), view)));
        Object r = Decoders.runOnString(JsonAuto.decoder(RECORD_AB), es("{\"b\":\"y\",\"a\":3}"));
        t.ok("record from text", isOk(r) && Structural.equal(Shapes.record(3L, es("y")), payload(r)));
        t.ok("Rect from text", Structural.equal(rect,
                payload(Decoders.runOnString(JsonAuto.decoder(SHAPE), es("{\"tag\":\"Rect\",\"contents\":[1,2]}")))));
        t.same("Dot from text", NullCons.of(2), payload(Decoders.runOnString(JsonAuto.decoder(SHAPE), es("{\"tag\":\"Dot\"}"))));
        t.same("Nothing from null", Empty.INSTANCE, payload(Decoders.runOnString(JsonAuto.decoder(MAYBE_INT), es("null"))));
        t.ok("Just Nothing from [null]", Structural.equal(Shapes.custom(0, Empty.INSTANCE),
                payload(Decoders.runOnString(JsonAuto.decoder(MAYBE_MAYBE_INT), es("[null]")))));
        t.ok("tuple from text", Structural.equal(Shapes.tuple2(1L, es("z")),
                payload(Decoders.runOnString(JsonAuto.decoder(TUPLE_IS), es("[1,\"z\",true]")))));
        t.ok("Float from null is NaN", Double.isNaN((Double) payload(Decoders.runOnString(JsonAuto.decoder(FLOAT), es("null")))));
        t.eq("Int from 3.0", 3L, payload(Decoders.runOnString(JsonAuto.decoder(INT), es("3.0"))));
        Object dict = payload(Decoders.runOnString(JsonAuto.decoder(DICT_SI), es("{\"b\":2,\"a\":1,\"c\":3}")));
        t.eq("dict re-encoded in key order", "{\"a\":1,\"b\":2,\"c\":3}", text(dict, DICT_SI));
        t.eq("wrong field type", ".a: Expecting an INT | \"no\"",
                err(Decoders.runOnString(JsonAuto.decoder(RECORD_AB), es("{\"a\":\"no\",\"b\":\"y\"}"))));
        t.eq("missing field", ": Expecting an OBJECT with a field named `b` | {\"a\":1}",
                err(Decoders.runOnString(JsonAuto.decoder(RECORD_AB), es("{\"a\":1}"))));
        t.eq("unknown tag", ".tag: Expecting one of the tags Circle, Rect, Dot | \"Sq\"",
                err(Decoders.runOnString(JsonAuto.decoder(SHAPE), es("{\"tag\":\"Sq\"}"))));
        t.eq("list element path", "[1]: Expecting an INT | \"x\"",
                err(Decoders.runOnString(JsonAuto.decoder(LIST_INT), es("[1,\"x\"]"))));
        Object fn = Decoders.runOnString(JsonAuto.decoder(FN_INT_STRING), es("1"));
        t.ok("a function type cannot be decoded", !isOk(fn) && Rt.str(((Custom) payload(fn)).get(0))
                .equals("Json.Auto cannot decode Int -> String: it contains Int -> String"));
        t.eq("String at 5", ": Expecting a STRING | 5", err(Decoders.runOnString(JsonAuto.decoder(STRING), es("5"))));
        t.eq("dict of String keys wants an object", ": Expecting an OBJECT | []",
                err(Decoders.runOnString(JsonAuto.decoder(DICT_SI), es("[]"))));
        t.eq("contents arity", ".contents: Expecting an ARRAY of 2 elements | [1]",
                err(Decoders.runOnString(JsonAuto.decoder(SHAPE), es("{\"tag\":\"Rect\",\"contents\":[1]}"))));
        t.eq("an argument inside a list", "[0].contents[1]: Expecting an INT | true",
                err(Decoders.runOnString(JsonAuto.decoder(LIST_SHAPE), es("[{\"tag\":\"Rect\",\"contents\":[1,true]}]"))));

        t.done();
    }
}
