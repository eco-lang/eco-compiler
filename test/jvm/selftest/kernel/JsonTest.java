package kernel;

import static kernel.support.JsonCheck.*;
import static kernel.support.KT.f;
import static kernel.support.KT.i;

import eco.kernel.elm.Json;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HexFormat;
import java.util.List;
import kernel.support.KT;

/**
 * eco.kernel.elm.Json (elm/json). Cases are mined from the `-- CHECK:` lines of test/elm-json,
 * test/eco-elm-json, test/elm-conformance/src/Json*Test.elm and test/eco-divergence (DecodeIntRangeTest,
 * JsonValueEqualityDivergenceTest), from the native kernel unit test test/kernel/JsonKernelTest.cpp (J1-J5),
 * and from JSONTestSuite with node's answers (test/json-test-suite/expected.tsv, as J8 replays it).
 */
public final class JsonTest {
    private JsonTest() {}

    private static final Object STRING = Json.decodeString();
    private static final Object INT = Json.decodeInt();
    private static final Object FLOAT = Json.decodeFloat();
    private static final Object BOOL = Json.decodeBool();
    private static final Object VALUE = Json.decodeValue();

    /** The text the conformance tests log for a decode: "Ok <shown>" or "Err <errorToString>". */
    private static String run(Object decoder, String text) {
        Object r = decode(decoder, text);
        return isOk(r) ? "Ok " + KT.show(payload(r)) : "Err " + errorToString(payload(r));
    }

    /** {@code decodeString value text |> map (encode 0)}. */
    private static String roundTrip(String text) {
        Object r = decode(VALUE, text);
        return isOk(r) ? encode(0, payload(r)) : "Err " + errorToString(payload(r));
    }

    private static Object field(String name, Object d) {
        return Json.decodeField(Rt.fromJavaString(name), d);
    }

    private static Object str(String s) {
        return Rt.fromJavaString(s);
    }

    public static void main(String[] args) throws IOException {
        KT t = KT.start("JsonTest");
        encoding(t);
        objectOrder(t);
        decoding(t);
        errors(t);
        parseErrors(t);
        equality(t);
        arrays(t);
        deep(t);
        jsonTestSuite(t);
        portBridge(t);
        t.done();
    }

    // --- Json.Encode ------------------------------------------------------------------------------

    private static void encoding(KT t) {
        // elm-json EncodeIntTest / EncodeFloatTest / EncodeEmptyStringTest / EncodeCharTest
        t.eq("int 42", "42", encode(0, Json.wrap_Int(42)));
        t.eq("int -7", "-7", encode(0, Json.wrap(i(-7))));
        t.eq("int 0", "0", encode(0, Json.wrap_Int(0)));
        t.eq("max_i32", "2147483647", encode(0, Json.wrap_Int(2147483647)));
        t.eq("min_i32", "-2147483648", encode(0, Json.wrap_Int(-2147483648L)));
        t.eq("float 3.14", "3.14", encode(0, Json.wrap_Float(3.14)));
        t.eq("float -2.5", "-2.5", encode(0, Json.wrap(f(-2.5))));
        t.eq("float 0.001", "0.001", encode(0, Json.wrap_Float(0.001)));
        t.eq("empty string", "\"\"", encode(0, Json.wrap(Empty.INSTANCE)));
        t.eq("chars", "[\"a\",\"b\"]", encode(0, array(Json.wrap_Char('a'), Json.wrap(KT.c('b')))));
        // eco-elm-json JsonEncodeIntListNoBoxTest
        Object b = Json.emptyArray(Empty.INSTANCE);
        Object intEnc = Closure.ofFn1(x -> Json.wrap(x));
        for (long k = 1; k <= 5; k++) {
            b = Json.addEntry_Int(intEnc, k, b);
        }
        t.eq("ints", "[1,2,3,4,5]", encode(0, Json.wrap(b)));
        Object fb = Json.addEntry_Float(intEnc, 2.5, Json.addEntry_Float(intEnc, 1.5, Json.emptyArray(Empty.INSTANCE)));
        t.eq("floats", "[1.5,2.5]", encode(0, Json.wrap(fb)));
        Object codeEnc = Closure.ofFn1(x -> Json.wrap_Int(((eco.runtime.ElmChar) x).code));
        Object cb = Json.emptyArray(Empty.INSTANCE);
        for (char ch : new char[] {'a', 'b', 'c'}) {
            cb = Json.addEntry_Char(codeEnc, ch, cb);
        }
        t.eq("char_codes", "[97,98,99]", encode(0, Json.wrap(cb)));
        // elm-json DecodeValueEncodeNullTest
        t.eq("encode null", "null", encode(0, Json.encodeNull()));
        // elm-conformance JsonEncodeFloatFormatTest
        t.eq("float 0", "0", encode(0, Json.wrap_Float(0)));
        t.eq("float 3", "3", encode(0, Json.wrap_Float(3)));
        t.eq("float -0", "0", encode(0, Json.wrap_Float(-0.0)));
        t.eq("float 123456789", "123456789", encode(0, Json.wrap_Float(123456789)));
        t.eq("float 1e21", "1e+21", encode(0, Json.wrap_Float(1e21)));
        t.eq("float 1.5e-7", "1.5e-7", encode(0, Json.wrap_Float(1.5e-7)));
        t.eq("float 1e-6", "0.000001", encode(0, Json.wrap_Float(1e-6)));
        t.eq("float 0.1+0.2", "0.30000000000000004", encode(0, Json.wrap_Float(0.1 + 0.2)));
        t.eq("float nan", "null", encode(0, Json.wrap_Float(Double.NaN)));
        t.eq("float inf", "null", encode(0, Json.wrap_Float(Double.POSITIVE_INFINITY)));
        t.eq("boxed nan", "null", encode(0, Json.wrap(f(Double.NaN))));
        t.same("NaN is null", Json.encodeNull(), Json.wrap_Float(Double.NaN));
        t.eq("value 1.0", "1", roundTrip("1.0"));
        t.eq("int round trip", "Ok 3", run(INT, encode(0, Json.wrap_Float(3))));
        // JsonValueFormsTest
        t.eq("not finite", "[null,null,null,1.5]", encode(0, array(Json.wrap_Float(Double.NaN),
                Json.wrap_Float(Double.POSITIVE_INFINITY), Json.wrap_Float(Double.NEGATIVE_INFINITY), Json.wrap_Float(1.5))));
        t.eq("negative zero encoded", "[0,0]", encode(0, array(Json.wrap_Float(-0.0), Json.wrap_Float(0))));
        t.eq("empty string key", "{\"\":\"\"}", encode(0, object("", Empty.INSTANCE)));
        t.eq("proto encoded", "{\"a\":2}", encode(0, object("__proto__", Json.wrap_Int(1), "a", Json.wrap_Int(2))));
        t.eq("proto parsed", "{\"__proto__\":1,\"a\":2}", roundTrip("{\"__proto__\":1,\"a\":2}"));
        t.eq("char encoded", "[\"a\",1]", encode(0, array(Json.wrap(str("a")), Json.wrap_Int(1))));
        t.eq("empty containers", "{}[]", encode(0, Json.wrap(Json.emptyObject(Empty.INSTANCE)))
                + encode(0, Json.wrap(Json.emptyArray(Empty.INSTANCE))));
        // JsonEncodeLoneSurrogateTest; JsonKernelTest J4
        t.eq("lone high", "\"\\ud83d\"", encode(0, Json.wrap(str("\ud83d"))));
        t.eq("lone low", "\"\\udc00\"", encode(0, Json.wrap(str("\udc00"))));
        t.eq("lone key", "{\"\\ud83d\":1}", encode(0, object("\ud83d", Json.wrap_Int(1))));
        t.eq("pair intact", 4, encode(0, Json.wrap(Json.wrap_Char(0x1F600))).length());
        t.eq("wrap_Char e9", "\"\u00e9\"", encode(0, Json.wrap_Char(0xE9)));
        t.eq("escapes", "\"/\\b\\f\\n\\r\\t\\\"\\\\\\u0000\\u001f\u007f\"",
                encode(0, str("/\b\f\n\r\t\"\\\u0000\u001f\u007f")));
        // Indentation (J1), clamped at 10.
        Object v = payload(decode(VALUE, "{\"a\":[1,2],\"b\":{},\"c\":[]}"));
        t.eq("indent 2", "{\n  \"a\": [\n    1,\n    2\n  ],\n  \"b\": {},\n  \"c\": []\n}", encode(2, v));
        t.eq("indent 99 = 10", encode(10, v), encode(99, v));
        t.eq("indent -3 = 0", encode(0, v), encode(-3, v));
        // An unfinished builder or a user value prints as null.
        t.eq("other is null", "[null]", encode(0, array(Rt.tuple2(i(1), i(2)))));
    }

    private static void objectOrder(KT t) {
        // elm-conformance JsonObjectOrderTest
        t.eq("object", "{\"b\":0,\"a\":1}", encode(0, keysObject("b", "a")));
        t.eq("object many", "{\"zeta\":0,\"alpha\":1,\"mid\":2,\"beta\":3,\"_\":4,\"Z\":5}",
                encode(0, keysObject("zeta", "alpha", "mid", "beta", "_", "Z")));
        t.eq("object duplicate", "{\"b\":2,\"a\":1,\"c\":3}", encode(0, keysObject("b", "a", "b", "c")));
        t.eq("object index keys",
                "{\"0\":9,\"2\":3,\"10\":1,\"4294967294\":7,\"b\":0,\"a\":2,\"02\":4,\"-1\":5,\"1.5\":6,\"4294967295\":8}",
                encode(0, keysObject("b", "10", "a", "2", "02", "-1", "1.5", "4294967294", "4294967295", "0")));
        t.eq("object nested", "{\"y\":{\"q\":null,\"p\":[1]},\"x\":true}", encode(0, object(
                "y", object("q", Json.encodeNull(), "p", array(Json.wrap_Int(1))), "x", Boolean.TRUE)));
        t.eq("object indent 4", "{\n    \"b\": 1,\n    \"a\": {\n        \"d\": 2,\n        \"c\": 3\n    }\n}",
                encode(4, object("b", Json.wrap_Int(1), "a", object("d", Json.wrap_Int(2), "c", Json.wrap_Int(3)))));
        t.eq("round trip", "{\"2\":3,\"b\":1,\"a\":2,\"c\":{\"z\":0,\"y\":1}}",
                roundTrip("{\"b\":1,\"a\":2,\"2\":3,\"c\":{\"z\":0,\"y\":1}}"));
        t.eq("round trip duplicate", "{\"b\":3,\"a\":2}", roundTrip("{\"b\":1,\"a\":2,\"b\":3}"));
        t.eq("keyValuePairs", "Ok [(\"9\",4),(\"10\",3),(\"b\",1),(\"a\",2)]",
                run(Json.decodeKeyValuePairs(INT), "{\"b\":1,\"a\":2,\"10\":3,\"9\":4}"));
        // JsonKernelTest J1
        t.eq("J1 order", "{\"0\":4,\"1\":3,\"b\":1,\"a\":2}", roundTrip("{\"b\":1,\"a\":2,\"1\":3,\"0\":4}"));
        t.eq("J1 dup", "{\"a\":3,\"b\":2}", roundTrip("{\"a\":1,\"b\":2,\"a\":3}"));
        t.eq("J1 index keys", "{\"9\":2,\"10\":1,\"4294967294\":5,\"01\":3,\"4294967295\":4}",
                roundTrip("{\"10\":1,\"9\":2,\"01\":3,\"4294967295\":4,\"4294967294\":5}"));
        t.eq("lone surrogate key", "{\"\\ud800\":1,\"\\udc00x\":2}", roundTrip("{\"\\ud800\":1,\"\\udc00x\":2}"));
        t.eq("parsed round trip", "[1,{\"0\":true,\"k\":[null]},\"s\",-2.5]",
                roundTrip(" [ 1 , { \"k\" : [ null ] , \"0\" : true } , \"s\" , -2.5 ] "));
        Object built = object("b", object("c", str("d")), "a", Json.wrap_Float(-0.5), "1", array());
        t.eq("built round trip", "{\"1\":[],\"b\":{\"c\":\"d\"},\"a\":-0.5}", encode(0, payload(Json.run(VALUE, built))));
    }

    private static Object keysObject(String... keys) {
        Object[] kv = new Object[keys.length * 2];
        for (int k = 0; k < keys.length; k++) {
            kv[2 * k] = keys[k];
            kv[2 * k + 1] = Json.wrap_Int(k);
        }
        return object(kv);
    }

    // --- Json.Decode -------------------------------------------------------------------------------

    private static void decoding(KT t) {
        // elm-json Decode*Test, RoundTrip*Test
        t.eq("decode_int", "Ok 42", run(INT, "42"));
        t.eq("rt_neg_int", "Ok -7", run(INT, "-7"));
        t.eq("decode_float", "Ok 3.14f", run(FLOAT, "3.14"));
        t.eq("decode_string", "Ok \"hello\"", run(STRING, "\"hello\""));
        t.eq("decoded empty", "Ok <>", run(STRING, "\"\""));
        t.eq("decode_true", "Ok True", run(BOOL, "true"));
        t.eq("decode_false", "Ok False", run(BOOL, "false"));
        t.eq("decode_null", "Ok 0", run(Json.decodeNull_Int(0), "null"));
        t.eq("value_null", "Ok 7", run(Json.decodeNull(i(7)), "null"));
        t.eq("decode_list", "Ok [1,2,3]", run(Json.decodeList(INT), "[1,2,3]"));
        t.eq("decode_field", "Ok \"tom\"", run(field("name", STRING), "{\"name\":\"tom\",\"age\":3}"));
        t.eq("decode_index", "Ok \"world\"", run(Json.decodeIndex(1, STRING), "[\"hello\",\"world\"]"));
        t.eq("decode_at", "Ok 42", run(field("a", field("b", INT)), "{\"a\":{\"b\":42}}"));
        t.eq("kvp1", "Ok [(\"a\",1),(\"b\",2)]", run(Json.decodeKeyValuePairs(INT), "{\"a\":1,\"b\":2}"));
        t.eq("succeed1", "Ok 99", run(Json.succeed_Int(99), "true"));
        t.eq("succeed char", "Ok 'k'", run(Json.succeed_Char('k'), "0"));
        t.eq("succeed float", "Ok 0.5f", run(Json.succeed_Float(0.5), "0"));
        t.eq("null float", "Ok 1.5f", run(Json.decodeNull_Float(1.5), "null"));
        t.eq("null char", "Ok 'x'", run(Json.decodeNull_Char('x'), "null"));
        // JsonDecodeIntIntegralFloatTest, DecodeIntRangeTest
        t.eq("1.0", "Ok 1", run(INT, "1.0"));
        t.eq("1e3", "Ok 1000", run(INT, "1e3"));
        t.eq("1E2", "Ok 100", run(INT, "1E2"));
        t.eq("-0.0", "Ok 0", run(INT, "-0.0"));
        t.eq("list ints", "Ok [2,3]", run(Json.decodeList(INT), "[2.0,3]"));
        t.eq("value float 1", "1", KT.show(payload(Json.run(INT, Json.wrap_Float(1)))));
        t.ok("1.5 fails", !isOk(decode(INT, "1.5")));
        t.ok("value float 1.5 fails", !isOk(Json.run(INT, Json.wrap_Float(1.5))));
        t.eq("int max", "Ok 9223372036854775807", run(INT, "9223372036854775807"));
        t.eq("int min", "Ok -9223372036854775808", run(INT, "-9223372036854775808"));
        t.ok("2^63 fails", !isOk(decode(INT, "9223372036854775808")));
        t.ok("2^64-1 fails", !isOk(decode(INT, "18446744073709551615")));
        t.ok("1e300 fails", !isOk(decode(INT, "1e300")));
        // JsonLargeUnsignedTest (String.fromFloat is JsNumber)
        t.eq("float 2^63", "9223372036854776000", eco.runtime.JsNumber.toString((Double) payload(decode(FLOAT, "9223372036854775808"))));
        t.eq("float 2^64-1", "18446744073709552000", eco.runtime.JsNumber.toString((Double) payload(decode(FLOAT, "18446744073709551615"))));
        t.eq("float int max", "9223372036854776000", eco.runtime.JsNumber.toString((Double) payload(decode(FLOAT, "9223372036854775807"))));
        t.eq("value 2^63", "9223372036854776000", roundTrip("9223372036854775808"));
        // JsonValueFormsTest
        t.ok("negative zero", Double.doubleToRawLongBits((Double) payload(decode(FLOAT, "-0"))) == Long.MIN_VALUE);
        t.eq("empty string field", "Ok <>", run(field("", STRING), "{\"a\":\"x\",\"\":\"\"}"));
        Object pair = Json.map2(Closure.ofFn2(Rt::tuple2), Json.decodeIndex(0, INT), Json.decodeIndex(1, STRING));
        t.eq("decode built", "(3,\"x\")", KT.show(payload(Json.run(pair, array(Json.wrap_Int(3), str("x"))))));
        t.eq("index on built", "20", KT.show(payload(Json.run(field("x", field("y", INT)),
                object("x", object("y", Json.wrap_Int(20)))))));
        // JsonDecodeLoneSurrogateTest
        t.eq("lone high", "\"\\ud83d\" 1", shownLen(decode(STRING, "\"\\ud83d\"")));
        t.eq("lone low", "\"\\udc00\" 1", shownLen(decode(STRING, "\"\\uDC00\"")));
        t.eq("low then high", "\"a\\ude00\\ud83db\" 4", shownLen(decode(STRING, "\"a\\ude00\\ud83db\"")));
        t.eq("pair", "\ud83d\ude00", payload(decode(STRING, "\"\\ud83d\\ude00\"")));
        t.eq("escaped backslash", "\"\\\\ud83d\" 6", shownLen(decode(STRING, "\"\\\\ud83d\"")));
        t.eq("marker char", "\ufdd0\ud83d\ufdd0", payload(decode(STRING, "\"\\ufdd0\\ud83d\ufdd0\"")));
        t.ok("bad after lone", !isOk(decode(STRING, "\"\\ud83d\" x")));
        // JsonRawPayloadTest (a selection) and map8
        Object rec8 = closureN(8, a -> Rt.record(a.clone()));
        Object m8 = Json.map8(rec8, field("a", INT), field("b", FLOAT), field("c", STRING), field("d", INT),
                field("e", FLOAT), field("f", INT), field("g", BOOL), field("h", INT));
        Object r8 = decode(m8, "{\"a\":1,\"b\":2.5,\"c\":\"s\",\"d\":-4,\"e\":0.125,\"f\":65,\"g\":true,\"h\":9007199254740}");
        t.eq("map8", "[1, 2.5, s, -4, 0.125, 65, true, 9007199254740]",
                recordFields((eco.runtime.Record) payload(r8)));
        Object add3 = closureN(3, a -> Rt.fromJavaString(a[0] + "x" + a[1] + a[2]));
        t.eq("map3", "Ok \"1xs1.5\"", run(Json.map3(add3, Json.decodeIndex(0, INT), Json.decodeIndex(1, STRING),
                Json.decodeIndex(2, FLOAT)), "[1,\"s\",1.5]"));
        Object k3 = Json.andThen(Closure.ofFn1(k -> Json.map1(Closure.ofFn1(xs -> xs), field("v", Json.decodeList(INT)))),
                field("k", INT));
        t.eq("andthen", "Ok [1,2]", run(k3, "{\"k\":3,\"v\":[1,2]}"));
        t.eq("oneof-int", "Ok 12", run(Json.oneOf(list(Json.map1(Closure.ofFn1(s -> i(1)), STRING), INT)), "12"));
        t.eq("oneof-float", "Ok 0.5f", run(Json.oneOf(list(Json.decodeNull_Float(0.5), FLOAT)), "null"));
        t.eq("maybe-int", "Ok [1,-1,3]", run(Json.decodeList(Json.oneOf(list(INT, Json.succeed_Int(-1)))), "[1,\"x\",3]"));
        // Decode order: a list is decoded from its last element (native order, visible through Debug.log).
        StringBuilder order = new StringBuilder();
        Object logInt = Json.map1(Closure.ofFn1(x -> {
            order.append(x).append(' ');
            return x;
        }), INT);
        decode(Json.decodeList(logInt), "[1,2,3]");
        decode(Json.decodeKeyValuePairs(logInt), "{\"a\":4,\"b\":5}");
        decode(Json.decodeArray(logInt), "[6,7]");
        t.eq("decode order", "3 2 1 5 4 6 7 ", order.toString());
        // Self-recursive decoder through andThen (JsonDecoderSelfRecursiveTest shape).
        Object[] tree = new Object[1];
        tree[0] = Json.andThen(Closure.ofFn1(tag -> Rt.str(tag).equals("leaf") ? Json.succeed(str("TLeaf"))
                : Json.map1(Closure.ofFn1(kids -> kids), field("kids", Json.decodeList(Json.andThen(
                        Closure.ofFn1(u -> tree[0]), Json.succeed(Empty.INSTANCE)))))), field("tag", STRING));
        t.eq("recursive", "Ok [\"TLeaf\"]", run(tree[0], "{\"tag\": \"node\", \"kids\": [{\"tag\": \"leaf\"}]}"));
    }

    private static String shownLen(Object r) {
        String s = Rt.str(payload(r));
        return encode(0, Json.wrap(Rt.fromJavaString(s))) + " " + s.length();
    }

    private static void errors(KT t) {
        // elm-conformance JsonDecodeErrorTest: shape and errorToString text.
        Object fromInt = Json.map1(Closure.ofFn1(x -> str(String.valueOf(x))), INT);
        Object[][] rows = {
            {"int on string", fromInt, "\"x\"", "Failure Expecting an INT \"x\"",
                "Problem with the given value:\n\n\"x\"\n\nExpecting an INT"},
            {"int on float", fromInt, "1.5", "Failure Expecting an INT 1.5",
                "Problem with the given value:\n\n1.5\n\nExpecting an INT"},
            {"string on null", STRING, "null", "Failure Expecting a STRING null",
                "Problem with the given value:\n\nnull\n\nExpecting a STRING"},
            {"bool on int", BOOL, "1", "Failure Expecting a BOOL 1", "Problem with the given value:\n\n1\n\nExpecting a BOOL"},
            {"float on bool", FLOAT, "true", "Failure Expecting a FLOAT true",
                "Problem with the given value:\n\ntrue\n\nExpecting a FLOAT"},
            {"null", Json.decodeNull(str("n")), "0", "Failure Expecting null 0",
                "Problem with the given value:\n\n0\n\nExpecting null"},
            {"field type", field("a", fromInt), "{\"a\":\"x\"}", "Field a (Failure Expecting an INT \"x\")",
                "Problem with the value at json.a:\n\n    \"x\"\n\nExpecting an INT"},
            {"field missing", field("a", STRING), "{\"b\":1}", "Failure Expecting an OBJECT with a field named `a` {\"b\":1}",
                "Problem with the given value:\n\n{\n        \"b\": 1\n    }\n\nExpecting an OBJECT with a field named `a`"},
            {"field on array", field("a", STRING), "[1]", "Failure Expecting an OBJECT with a field named `a` [1]",
                "Problem with the given value:\n\n[\n        1\n    ]\n\nExpecting an OBJECT with a field named `a`"},
            {"at nested", field("a", field("b", fromInt)), "{\"a\":{\"b\":\"x\"}}",
                "Field a (Field b (Failure Expecting an INT \"x\"))",
                "Problem with the value at json.a.b:\n\n    \"x\"\n\nExpecting an INT"},
            {"index short", Json.decodeIndex(1, fromInt), "[1]",
                "Failure Expecting a LONGER array. Need index 1 but only see 1 entries [1]",
                "Problem with the given value:\n\n[\n        1\n    ]\n\nExpecting a LONGER array. Need index 1 but only see 1 entries"},
            {"index type", Json.decodeIndex(1, fromInt), "[1,\"x\"]", "Index 1 (Failure Expecting an INT \"x\")",
                "Problem with the value at json[1]:\n\n    \"x\"\n\nExpecting an INT"},
            {"index on object", Json.decodeIndex(0, STRING), "{}", "Failure Expecting an ARRAY {}",
                "Problem with the given value:\n\n{}\n\nExpecting an ARRAY"},
            {"list first failure", Json.decodeList(STRING), "[\"a\",1,\"b\",2]", "Index 1 (Failure Expecting a STRING 1)",
                "Problem with the value at json[1]:\n\n    1\n\nExpecting a STRING"},
            {"list on object", Json.decodeList(STRING), "{}", "Failure Expecting a LIST {}",
                "Problem with the given value:\n\n{}\n\nExpecting a LIST"},
            {"array first failure", Json.decodeArray(INT), "[1,\"x\",3,\"y\"]", "Index 1 (Failure Expecting an INT \"x\")",
                "Problem with the value at json[1]:\n\n    \"x\"\n\nExpecting an INT"},
            {"dict first failure", Json.decodeKeyValuePairs(INT), "{\"a\":1,\"b\":\"x\",\"c\":\"y\"}",
                "Field b (Failure Expecting an INT \"x\")", "Problem with the value at json.b:\n\n    \"x\"\n\nExpecting an INT"},
            {"keyValuePairs on array", Json.decodeKeyValuePairs(INT), "[1]", "Failure Expecting an OBJECT [1]",
                "Problem with the given value:\n\n[\n        1\n    ]\n\nExpecting an OBJECT"},
            {"oneOf", Json.oneOf(list(STRING, fromInt)), "true", "OneOf [Failure Expecting a STRING true, Failure Expecting an INT true]",
                "Json.Decode.oneOf failed in the following 2 ways:\n\n\n\n(1) Problem with the given value:\n    \n    true\n    \n    Expecting a STRING\n\n\n\n(2) Problem with the given value:\n    \n    true\n    \n    Expecting an INT"},
            {"oneOf nested", Json.oneOf(list(field("a", STRING), Json.decodeIndex(0, STRING))), "[1]",
                "OneOf [Failure Expecting an OBJECT with a field named `a` [1], Index 0 (Failure Expecting a STRING 1)]",
                "Json.Decode.oneOf failed in the following 2 ways:\n\n\n\n(1) Problem with the given value:\n    \n    [\n            1\n        ]\n    \n    Expecting an OBJECT with a field named `a`\n\n\n\n(2) Problem with the value at json[0]:\n    \n        1\n    \n    Expecting a STRING"},
            {"oneOf empty", Json.oneOf(Empty.INSTANCE), "1", "OneOf []", "Ran into a Json.Decode.oneOf with no possibilities!"},
            {"fail", Json.fail(str("custom message")), "{\"k\":[1,2]}", "Failure custom message {\"k\":[1,2]}",
                "Problem with the given value:\n\n{\n        \"k\": [\n            1,\n            2\n        ]\n    }\n\ncustom message"},
            {"andThen fail", Json.andThen(Closure.ofFn1(tg -> Json.fail(str("bad tag " + Rt.str(tg)))), field("t", STRING)),
                "{\"t\":\"z\"}", "Failure bad tag z {\"t\":\"z\"}",
                "Problem with the given value:\n\n{\n        \"t\": \"z\"\n    }\n\nbad tag z"},
            {"map2 second", Json.map2(Closure.ofFn2(Rt::tuple2), field("a", STRING), field("b", STRING)),
                "{\"a\":\"x\",\"b\":2}", "Field b (Failure Expecting a STRING 2)",
                "Problem with the value at json.b:\n\n    2\n\nExpecting a STRING"},
            {"nullable", Json.oneOf(list(Json.decodeNull(Empty.INSTANCE), STRING)), "3",
                "OneOf [Failure Expecting null 3, Failure Expecting a STRING 3]",
                "Json.Decode.oneOf failed in the following 2 ways:\n\n\n\n(1) Problem with the given value:\n    \n    3\n    \n    Expecting null\n\n\n\n(2) Problem with the given value:\n    \n    3\n    \n    Expecting a STRING"},
            {"parse garbage", STRING, "not json", "Failure <parse error> \"not json\"", null},
            {"parse truncated object", STRING, "{\"a\":", "Failure <parse error> \"{\\\"a\\\":\"", null},
            {"parse truncated array", STRING, "[1,2", "Failure <parse error> \"[1,2\"", null},
        };
        for (Object[] row : rows) {
            String label = (String) row[0];
            Object r = decode(row[1], (String) row[2]);
            if (isOk(r)) {
                t.ok(label + " fails", false);
                continue;
            }
            t.eq(label + " shape", row[3], shape(payload(r)));
            if (row[4] != null) {
                t.eq(label + " text", row[4], errorToString(payload(r)));
            } else {
                t.ok(label + " text", errorToString(payload(r)).startsWith("Problem with the given value:\n\n\""
                        + ((String) row[2]).replace("\"", "\\\"") + "\"\n\nThis is not valid JSON! "));
            }
        }
        Object dv = Json.run(field("x", STRING), object("x", Json.wrap_Int(1)));
        t.eq("decodeValue text", "Problem with the value at json.x:\n\n    1\n\nExpecting a STRING", errorToString(payload(dv)));
        Object neg = decode(Json.decodeIndex(-1, INT), "[1]");
        t.eq("negative index", "Failure Expecting a LONGER array. Need index -1 but only see 1 entries [1]", shape(payload(neg)));
        // The Failure of a parse error carries the text itself, a String Value (Empty for "").
        Object e0 = payload(decode(STRING, ""));
        t.same("parse error value", Empty.INSTANCE, ((Custom) e0).get(1));
    }

    private static void parseErrors(KT t) {
        // The parser's messages (JsonLex.hpp), after "This is not valid JSON! ".
        String[][] rows = {
            {"", "Unexpected end of JSON input"},
            {" ", "Unexpected end of JSON input"},
            {"{", "Unexpected end of JSON input"},
            {"[1,]", "Unexpected token ']' at position 3"},
            {"[1 2]", "Unexpected token '2' at position 3"},
            {"01", "Unexpected non-whitespace character after JSON at position 1"},
            {"1.", "Unexpected end of JSON input"},
            {".5", "Unexpected token '.' at position 0"},
            {"-", "Unexpected end of JSON input"},
            {"+1", "Unexpected token '+' at position 0"},
            {"1e", "Unexpected end of JSON input"},
            {"1e+", "Unexpected end of JSON input"},
            {"NaN", "Unexpected token 'N' at position 0"},
            {"tru", "Unexpected end of JSON input"},
            {"trux", "Unexpected token 'x' at position 3"},
            {"\"a", "Unterminated string in JSON at position 2"},
            {"\"\\x\"", "Bad escaped character in JSON at position 2"},
            {"\"\\u12\"", "Bad Unicode escape in JSON at position 6"},
            {"\"\\u12G4\"", "Bad Unicode escape in JSON at position 5"},
            {"\"\\u1", "Bad Unicode escape in JSON at position 4"},
            {"{\"a\" 1}", "Unexpected token '1' at position 5"},
            {"{a:1}", "Unexpected token 'a' at position 1"},
            {"[1] x", "Unexpected non-whitespace character after JSON at position 4"},
            {"\"a\nb\"", "Bad control character in string literal at position 2"},
            {"[\u00e9]", "Unexpected token U+00E9 at position 1"},
            {"not json", "Unexpected token 'o' at position 1"},
        };
        for (String[] row : rows) {
            Object r = decode(VALUE, row[0]);
            String got = isOk(r) ? "accepted" : Rt.str(((Custom) payload(r)).get(0));
            t.eq("parse error `" + row[0] + "`", "This is not valid JSON! " + row[1], got);
        }
    }

    // --- == on Values (elm-conformance JsonValueEqualityTest, eco-divergence, J3) -------------------

    private static Object parse(String text) {
        Object r = decode(VALUE, text);
        return isOk(r) ? payload(r) : str("parse failed");
    }

    private static void equality(KT t) {
        boolean hook;
        try {
            Structural.class.getMethod("setJsonEquality", java.util.function.BiPredicate.class);
            hook = true;
        } catch (NoSuchMethodException e) {
            hook = false;
        }
        // Equalities that do not need JSON's own rules hold under structural equality too.
        t.ok("different shapes", !Structural.equal(Json.wrap_Int(12), str("12"))
                && !Structural.equal(Json.wrap(Boolean.FALSE), Json.encodeNull())
                && !Structural.equal(array(Json.wrap_Int(1)), array(Json.wrap_Int(1), Json.wrap_Int(2)))
                && !Structural.equal(object("a", Json.wrap_Int(1)), object("a", Json.wrap_Int(1), "b", Json.wrap_Int(2)))
                && !Structural.equal(array(), Json.wrap_Int(5))
                && !Structural.equal(object("0", Json.wrap_Int(1)), array(Json.wrap_Int(1)))
                && !Structural.equal(Json.wrap_Int(1), Json.wrap_Float(1.5))
                && !Structural.equal(Json.wrap_Int(9007199254740993L), Json.wrap_Float(9007199254740992.0)));
        t.ok("same shapes", Structural.equal(Json.wrap(Empty.INSTANCE), parse("\"\""))
                && Structural.equal(Json.encodeNull(), parse("null"))
                && Structural.equal(Json.wrap_Float(Double.NaN), Json.encodeNull())
                && Structural.equal(Json.wrap_Float(0), Json.wrap_Float(-0.0))
                && Structural.equal(parse("{\"a\":[1,2],\"b\":\"x\"}"), object("a", array(Json.wrap_Int(1), Json.wrap_Int(2)), "b", str("x"))));
        // JSON's rules: the JsonValue.equal the runtime hook installs.
        String[][] rows = {
            {"{\"a\":1,\"b\":[1,2]}", "{\"b\":[1,2.0],\"a\":1.0}", "T"},
            {"0", "-0", "T"}, {"0", "-0.0", "T"}, {"1", "1.5", "F"}, {"[1]", "[1,2]", "F"}, {"[1,2]", "[1]", "F"},
            {"{\"a\":1}", "{\"a\":1,\"b\":2}", "F"}, {"{\"a\":1}", "{\"b\":1}", "F"}, {"\"1\"", "1", "F"},
            {"null", "false", "F"}, {"[]", "{}", "F"}, {"[]", "5", "F"}, {"{}", "\"x\"", "F"},
            {"[\"a\",\"b\"]", "\"ab\"", "F"}, {"{\"0\":1}", "[1]", "F"},
            {"9007199254740993", "9007199254740992.0", "F"}, {"9007199254740992", "9007199254740992.0", "T"},
            {"1e400", "1e401", "T"}, {"1e400", "-1e400", "F"}, {"\"\"", "\"\"", "T"},
            {"{\"x\":{\"y\":[1,{\"z\":null}]}}", "{\"x\":{\"y\":[1.0,{\"z\":null}]}}", "T"},
            {"{\"x\":{\"y\":[1,{\"z\":null}]}}", "{\"x\":{\"y\":[1.0,{\"z\":false}]}}", "F"},
            {"{\"b\":2,\"a\":1}", "{\"a\":1,\"b\":2}", "T"}, {"1.0", "1", "T"},
        };
        for (String[] row : rows) {
            Object a = parse(row[0]);
            Object b = parse(row[1]);
            boolean want = row[2].equals("T");
            t.ok("json equal `" + row[0] + "` `" + row[1] + "`",
                    eco.kernel.elm.json.JsonValue.equal(a, b) == want && eco.kernel.elm.json.JsonValue.equal(b, a) == want);
            if (hook) {
                t.ok("== `" + row[0] + "` `" + row[1] + "`", Structural.equal(a, b) == want);
            }
        }
        if (hook) {
            t.ok("int float", Structural.equal(Json.wrap_Int(1), Json.wrap_Float(1.0)));
            t.ok("objects reordered", Structural.equal(object("a", Json.wrap_Int(1), "b", Json.wrap_Int(2)),
                    object("b", Json.wrap_Int(2), "a", Json.wrap_Int(1))));
            t.ok("in record", Structural.equal(Rt.record(new Object[] {Json.wrap_Int(1), i(2)}),
                    Rt.record(new Object[] {parse("1.0"), i(2)})));
        } else {
            System.out.println("JsonTest: eco.runtime.Structural has no setJsonEquality hook yet; == checks skipped");
        }
    }

    // --- Json.Decode.array builds elm/core's Array shape -----------------------------------------------

    private static void arrays(KT t) {
        for (int n : new int[] {0, 1, 31, 32, 33, 64, 1023, 1024, 1025, 32 * 32 * 32 + 5}) {
            StringBuilder sb = new StringBuilder("[");
            for (int k = 0; k < n; k++) {
                sb.append(k == 0 ? "" : ",").append(k);
            }
            Object r = decode(Json.decodeArray(INT), sb.append(']').toString());
            Custom a = (Custom) payload(r);
            // The leaves and the tail of an Int array are long[] JsArrays (JsArrays; values-and-shapes.md §7), read raw.
            boolean good = a.tag() == 0 && (Long) a.get(0) == n && JsArrays.length(a.get(3)) == n % 32
                    && (n % 32 == 0 || JsArrays.kind(a.get(3)) == Shapes.KIND_INT);
            // Walk the tree in order and check every element.
            long next = 0;
            java.util.ArrayDeque<Object> todo = new java.util.ArrayDeque<>();
            Object[] top = JsArrays.objects(a.get(2));
            for (int k = top.length - 1; k >= 0; k--) {
                todo.push(top[k]);
            }
            while (!todo.isEmpty() && good) {
                Custom node = (Custom) todo.pop();
                Object kids = node.get(0);
                if (node.tag() == 1) {
                    good &= JsArrays.kind(kids) == Shapes.KIND_INT;
                    for (int k = 0; k < JsArrays.length(kids); k++) {
                        good &= JsArrays.getLong(kids, k) == next++;
                    }
                } else {
                    Object[] sub = JsArrays.objects(kids);
                    for (int k = sub.length - 1; k >= 0; k--) {
                        todo.push(sub[k]);
                    }
                }
            }
            for (int k = 0; k < JsArrays.length(a.get(3)); k++) {
                good &= JsArrays.getLong(a.get(3), k) == next++;
            }
            long shift = n <= 32 ? 5 : n <= 1024 + 32 ? 5 : n <= 32768 + 32 ? 10 : 15;
            t.ok("array of " + n + " (shift " + a.get(1) + ")", good && next == n && (Long) a.get(1) == shift);
        }
    }

    // --- No recursion proportional to input size ----------------------------------------------------

    private static void deep(KT t) {
        int depth = 100000;
        String text = "[".repeat(depth) + "]".repeat(depth);
        Object v = payload(decode(VALUE, text));
        t.eq("deep nesting round trip", text, encode(0, v));
        t.ok("deep nesting equal", eco.kernel.elm.json.JsonValue.equal(v, payload(decode(VALUE, text))));
        StringBuilder sb = new StringBuilder("[");
        for (int k = 0; k < 200000; k++) {
            sb.append(k == 0 ? "" : ",").append(k);
        }
        Object r = decode(Json.decodeList(INT), sb.append(']').toString());
        t.eq("long list", 200000, items(payload(r)).size());
    }

    // --- The port codec's bridge (test/support/EcoJsonDriver.hpp jsonToJson / the eco_json_* builder) ------

    private static void portBridge(KT t) {
        eco.kernel.elm.json.PortBridge b = eco.kernel.elm.json.PortBridge.INSTANCE;
        t.eq("bridge object", "{\"a\":[1,true,null],\"b\":\"x\"}", b.encode(object("a",
                array(Json.wrap_Int(1), Boolean.TRUE, Json.encodeNull()), "b", str("x"))));
        t.eq("bridge floats", "[2.5,1e+20,1e-06,-0,0.1,null]", b.encode(array(Json.wrap_Float(2.5),
                Json.wrap_Float(1e20), Json.wrap_Float(1e-6), Json.wrap_Float(-0.0), Json.wrap_Float(0.1),
                Json.wrap_Float(Double.NaN))));
        t.eq("bridge string", "[\"\\u0008\\u000c\\n\\ud800\u00e9\ud83d\ude00\",\"\"]",
                b.encode(array(str("\b\f\n\ud800\u00e9\ud83d\ude00"), Empty.INSTANCE)));
        t.eq("bridge scalars", "\"plain\" 2.5 null", b.encode(str("plain")) + " " + b.encode(Json.wrap_Float(2.5))
                + " " + b.encode(Json.encodeNull()));
        t.eq("bridge decode", "{\"0\":2,\"b\":3}", encode(0, b.decode("{\"b\":1,\"0\":2,\"b\":3}")));
        t.ok("bridge decode equal", eco.kernel.elm.json.JsonValue.equal(b.decode("[1,-0,\"\",{}]"),
                parse("[1,-0,\"\",{}]")));
    }

    // --- JSONTestSuite against node's JSON.parse / JSON.stringify (J8) --------------------------------

    private static Path repoFile(String rel) {
        for (Path p = Path.of(System.getProperty("user.dir")).toAbsolutePath(); p != null; p = p.getParent()) {
            Path f = p.resolve(rel);
            if (Files.exists(f)) {
                return f;
            }
        }
        return null;
    }

    private static void jsonTestSuite(KT t) throws IOException {
        Path tsv = repoFile("test/json-test-suite/expected.tsv");
        if (tsv == null) {
            t.ok("test/json-test-suite/expected.tsv found from " + System.getProperty("user.dir"), false);
            return;
        }
        List<String> lines = Files.readAllLines(tsv, StandardCharsets.UTF_8);
        int files = 0;
        StringBuilder failures = new StringBuilder();
        for (String line : lines) {
            if (line.isEmpty()) {
                continue;
            }
            String[] col = line.split("\t", -1);
            StringBuilder text = new StringBuilder();
            for (int k = 0; k + 4 <= col[1].length(); k += 4) {
                text.append((char) Integer.parseInt(col[1].substring(k, k + 4), 16));
            }
            Object r = decode(VALUE, text.toString());
            files++;
            if (col[2].equals("REJECT")) {
                if (isOk(r)) {
                    failures.append(" accepted:").append(col[0]);
                }
                continue;
            }
            if (!isOk(r)) {
                failures.append(" rejected:").append(col[0]);
                continue;
            }
            String want = new String(HexFormat.of().parseHex(col[2]), StandardCharsets.UTF_8);
            String got = encode(0, payload(r));
            if (!want.equals(got)) {
                failures.append(" differs:").append(col[0]).append('=').append(got);
            }
        }
        t.eq("JSONTestSuite files", 318, files);
        t.eq("JSONTestSuite failures", "", failures.toString());
    }

    /** The fields of {@code r} as {@code java.util.Arrays.toString} shows them. */
    private static String recordFields(eco.runtime.Record r) {
        Object[] f = new Object[r.arity()];
        for (int i = 0; i < f.length; i++) {
            f[i] = r.get(i);
        }
        return java.util.Arrays.toString(f);
    }
}
