// Test hosts use the JSON driver, test/support/EcoJsonDriver.hpp, to make a program's flags from JSON text, and to turn
// a value of one port's type into a value of another's. It builds a value of a given type from JSON, or refuses the
// JSON with a message, and prints a value as JSON. These tests exist because a fault in it would show up as a failure
// of the program under test, or would hide one. The wording of a refusal matters too: an end-to-end test of a port that
// is sent a wrong value looks for parts of it.
//
// There is no compiled program, so each test registers the hand-made type graph of `Types`, the description of the
// program's types that the driver reads through the embedding API, for its own length. A value is built as an owned
// value, outside the Elm heap, and is never given to a program. Most of the JSON is given as if sent to a port named
// `p`. The rest is given as a program's flags, which changes the first line of a refusal and what type `()` accepts.
//
// What the tests establish:
//
//   - JSON turned into a value and printed again gives the expected text for an Int, a Float, a String, `()`, a Char, a
//     `Maybe Int`, a tuple, a record, a JSON value, a custom type, a Dict and a Dynamic. `4.0` is read as the Int 4.
//     Additional record fields and tuple elements are dropped. A Dict is printed in key order. An unpaired surrogate in
//     a String survives. Flags of type `()` may be any JSON, here an object.
//   - Six refusals have exactly the expected text, among them one with a path into the JSON and one for flags. Of the
//     refusals of invalid JSON and of an unknown constructor, only a part of the text is checked.
//   - A table of JSON texts is accepted or refused as expected for Int, with both ends of its 64-bit range and numbers
//     above it, Float, Bool, String, `()`, a JSON value, and Maybes, Lists, tuples and records, some of them nested.
//
// Among what is not tested:
//
//   - Array, Set and Bytes, printing a List, and printing a Bool that is not part of a record or a JSON value;
//   - refusals for a Char, a Dict or a Dynamic, and for a constructor with missing arguments;
//   - Floats that are infinite or NaN, repeated keys, and `Just Nothing`;
//   - the shortening of long JSON in a refusal;
//   - record types whose fields are laid out in another order than that of their names.

#include "EcoJsonDriverTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"
#include "../support/EcoJsonDriver.hpp"

#include <string>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

/// The type graph that the tests build values for, with the id of each type in it.
///
/// The members named `t...` are type ids, set by the constructor. A test may add types to `fg` before it calls
/// `fg.finish()`, which must be called once. The graph that call returns points into `fg`, so a `Types` must outlive
/// the `ScopedGraph` that registers it.
struct Types {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tBool, tUnit, tChar, tRecord, tTupleIS, tMaybeInt, tListRecord, tShape, tColour,
        tDictIntInt, tValue, tDyn;
    /// Adds the types to `fg`, and leaves it unfinished. `tColour` is there only as the type of a Dict node's colour.
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tString = fg.prim(EcoPrimKind::String);
        tBool = fg.prim(EcoPrimKind::Bool);
        tUnit = fg.prim(EcoPrimKind::Unit);
        tChar = fg.prim(EcoPrimKind::Char);
        tRecord = fg.record({{"age", tInt}, {"name", tString}, {"ok", tBool}});
        tTupleIS = fg.tuple({tInt, tString});
        tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                              EcoBuiltin::Maybe, 0, {tInt});
        tListRecord = fg.list(tRecord);
        tShape = fg.custom("Main.Shape", {{"Circle", 0, {tFloat}}, {"Square", 1, {}}});
        tColour = fg.custom("Dict.NColor", {{"Red", 0, {}}, {"Black", 1, {}}});
        tDictIntInt = fg.reserve();
        fg.customAt(tDictIntInt, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tInt, tDictIntInt, tDictIntInt}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tInt});
        tValue = fg.custom("Json.Encode.Value", {{"Value", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::JsonValue);
        tDyn = fg.custom("Dynamic.Dynamic", {{"Dynamic", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::Dynamic);
    }
};

/// Builds a value of type `t` from `json` and returns it printed as JSON, or returns `ERR:` and the driver's message if
/// it is refused.
///
/// `ctx` says where the value is going: to a port named `p` unless it is given, and to the program's flags if it is
/// `{}`.
std::string roundTrip(eco_type t, const char* json, ecojson::Context ctx = {"p"}) {
    std::string err;
    eco_owned_value* o = ecojson::fromJson(t, json, &err, ctx);
    if (!o) return "ERR:" + err;
    eco_value root;
    eco_value_root(o, &root);
    std::string out = ecojson::toJson(&root);
    eco_value_unref(o);
    return out;
}

/// Checks the text that comes back for JSON of each of twelve types, including those that only native programs can take
/// through a port: a Char, a custom type, a Dict and a Dynamic.
void test_accepts() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    TEST_ASSERT(roundTrip(t.tInt, "42") == "42");
    TEST_ASSERT(roundTrip(t.tInt, "4.0") == "4");
    TEST_ASSERT(roundTrip(t.tFloat, "3") == "3");
    TEST_ASSERT(roundTrip(t.tRecord, R"({"ok":true,"name":"é🙂","age":7,"extra":1})") ==
                "{\"age\":7,\"name\":\"é\xF0\x9F\x99\x82\",\"ok\":true}");
    TEST_ASSERT(roundTrip(t.tTupleIS, R"([1,"x",99])") == R"([1,"x"])");
    TEST_ASSERT(roundTrip(t.tMaybeInt, "null") == "null");
    TEST_ASSERT(roundTrip(t.tMaybeInt, "5") == "5");
    TEST_ASSERT(roundTrip(t.tUnit, "null") == "null");
    TEST_ASSERT(roundTrip(t.tUnit, R"({"any":"thing"})", {}) == "null");   // As flags, not for a port.
    TEST_ASSERT(roundTrip(t.tValue, R"({"a":[1,2.5,null,"s",{"b":false}]})") ==
                R"({"a":[1,2.5,null,"s",{"b":false}]})");
    TEST_ASSERT(roundTrip(t.tChar, R"("é")") == R"("é")");
    TEST_ASSERT(roundTrip(t.tShape, R"({"$":"Circle","a":[1.5]})") == R"({"$":"Circle","a":[1.5]})");
    TEST_ASSERT(roundTrip(t.tShape, R"({"$":"Square"})") == R"({"$":"Square"})");
    TEST_ASSERT(roundTrip(t.tDictIntInt, "[[3,30],[1,10]]") == "[[1,10],[3,30]]");
    TEST_ASSERT(roundTrip(t.tDyn, R"({"type":"Int","value":7})") == R"({"type":"Int","value":7})");
    // An unpaired surrogate, which UTF-8 cannot carry, is printed as an escape again.
    TEST_ASSERT(roundTrip(t.tString, R"("a\ud800b")") == R"("a\ud800b")");
}

/// Checks the messages of eight refusals. The first six are compared whole. For JSON that does not parse, only the
/// beginning is compared, and for an unknown constructor only the words that name the type.
void test_refusals() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    TEST_ASSERT(roundTrip(t.tInt, "4.5") ==
                "ERR:Trying to send an unexpected type of value through port `p`:\n"
                "Problem with the given value:\n\n    4.5\n\nExpecting an INT");
    TEST_ASSERT(roundTrip(t.tRecord, R"({"age":1,"ok":true})") ==
                "ERR:Trying to send an unexpected type of value through port `p`:\n"
                "Problem with the given value:\n\n    {\n        \"age\": 1,\n        \"ok\": true\n    }\n\n"
                "Expecting an OBJECT with a field named `name`");
    TEST_ASSERT(roundTrip(t.tListRecord, R"([{"age":"x","name":"n","ok":true}])") ==
                "ERR:Trying to send an unexpected type of value through port `p`:\n"
                "Problem with the value at json[0].age:\n\n    \"x\"\n\nExpecting an INT");
    TEST_ASSERT(roundTrip(t.tTupleIS, "[1]") ==
                "ERR:Trying to send an unexpected type of value through port `p`:\n"
                "Problem with the given value:\n\n    [\n        1\n    ]\n\n"
                "Expecting a LONGER array. Need index 1 but only see 1 entries");
    TEST_ASSERT(roundTrip(t.tUnit, "1") ==
                "ERR:Trying to send an unexpected type of value through port `p`:\n"
                "Problem with the given value:\n\n    1\n\nExpecting null");
    TEST_ASSERT(roundTrip(t.tRecord, "null", {}) ==
                "ERR:Problem with the flags given to your Elm program on initialization.\n\n"
                "Problem with the given value:\n\n    null\n\nExpecting an OBJECT with a field named `age`");
    TEST_ASSERT(roundTrip(t.tInt, "{").rfind("ERR:Trying to send an unexpected type of value through port `p`:\n"
                                             "This is not valid JSON! ",
                                             0) == 0);
    TEST_ASSERT(roundTrip(t.tShape, R"({"$":"Triangle"})").find("Expecting a constructor of Main.Shape") !=
                std::string::npos);
}

/// Checks which JSON texts are accepted and which refused, for a table of types and texts.
///
/// In the table, an accepted Int is a number with an integral value in the 64-bit range, an accepted tuple an array
/// with at least as many elements as the type, and an accepted record an object with every field. The value built
/// from an accepted text is not looked at. The reason for a refusal is checked only for the last two: a wrong type
/// deep inside a record, whose message must hold the path and `Expecting a FLOAT`, and JSON that does not parse.
void test_accepts_like_the_decoders() {
    initAllocator();
    Types t;
    FixtureGraph& fg = t.fg;
    const uint32_t tListS = fg.list(t.tString);
    const uint32_t tMaybeMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {t.tMaybeInt}}, {"Nothing", 1, {}}},
                                              EcoTypeKind::Custom, EcoBuiltin::Maybe, 0, {t.tMaybeInt});
    const uint32_t tListMaybeInt = fg.list(t.tMaybeInt);
    const uint32_t tTupleBFS = fg.tuple({t.tBool, t.tFloat, t.tString});
    const uint32_t tIdTags = fg.record({{"id", t.tInt}, {"tags", tListS}});
    const uint32_t tM = fg.record({{"M", tMaybeMaybeInt}});
    const uint32_t tL = fg.record({{"L", tM}});
    const uint32_t tMInt = fg.record({{"M", t.tInt}});
    const uint32_t tLInt = fg.record({{"L", tMInt}});
    const uint32_t tDeep = fg.record({{"deep", fg.list(fg.tuple({t.tBool, t.tFloat}))}});
    const uint32_t tInner = fg.record({{"inner", tDeep}});
    ScopedGraph scope(fg.finish());
    // Returns whether `json` is accepted for a port of type `ty`. `*why`, if given, is set to the message of a refusal,
    // or to an empty string.
    auto ok = [](uint32_t ty, const char* json, std::string* why = nullptr) {
        std::string err;
        eco_owned_value* o = ecojson::fromJson(ty, json, &err, {"p"});
        if (why) *why = err;
        if (o) eco_value_unref(o);
        return o != nullptr;
    };
    TEST_ASSERT(ok(t.tInt, "7") && ok(t.tInt, "1.0") && ok(t.tInt, "-0.0") && ok(t.tInt, "1e3"));
    TEST_ASSERT(ok(t.tInt, "9223372036854775807") && ok(t.tInt, "-9223372036854775808"));
    TEST_ASSERT(!ok(t.tInt, "9223372036854775808") && !ok(t.tInt, "1e19") && !ok(t.tInt, "1.5"));
    TEST_ASSERT(!ok(t.tInt, "\"7\"") && !ok(t.tInt, "null"));
    TEST_ASSERT(ok(t.tFloat, "7") && ok(t.tFloat, "1.5e300") && !ok(t.tFloat, "true"));
    TEST_ASSERT(ok(t.tBool, "false") && !ok(t.tBool, "0"));
    TEST_ASSERT(ok(t.tString, "\"\\u00e9\"") && !ok(t.tString, "[]"));
    TEST_ASSERT(ok(t.tUnit, "null") && !ok(t.tUnit, "0") && !ok(t.tUnit, "{}"));
    TEST_ASSERT(ok(t.tValue, "{\"any\":[1,null]}"));
    TEST_ASSERT(ok(t.tMaybeInt, "null") && ok(t.tMaybeInt, "3") && !ok(t.tMaybeInt, "\"3\""));
    TEST_ASSERT(ok(tListMaybeInt, "[1,null,2]") && !ok(tListMaybeInt, "[1,true]"));
    TEST_ASSERT(ok(tListS, "[]") && !ok(tListS, "{}"));
    TEST_ASSERT(ok(t.tTupleIS, "[1,\"a\"]") && ok(t.tTupleIS, "[1,\"a\",true]"));
    TEST_ASSERT(!ok(t.tTupleIS, "[1]") && !ok(t.tTupleIS, "{}"));
    TEST_ASSERT(ok(tTupleBFS, "[true,2,\"z\"]") && !ok(tTupleBFS, "[true,2]"));
    TEST_ASSERT(ok(tIdTags, "{\"id\":1,\"tags\":[],\"extra\":{}}"));
    TEST_ASSERT(!ok(tIdTags, "{\"id\":1}") && !ok(tIdTags, "[1,[]]"));
    TEST_ASSERT(ok(tL, "{\"L\":{\"M\":null}}"));
    TEST_ASSERT(!ok(tLInt, "{\"L\":{\"M\":null}}"));
    TEST_ASSERT(ok(tInner, "{\"inner\":{\"deep\":[[true,1.5],[false,2]]}}"));
    std::string why;
    TEST_ASSERT(!ok(tInner, "{\"inner\":{\"deep\":[[true,\"x\"]]}}", &why));
    TEST_ASSERT(why.find("json.inner.deep[0][1]") != std::string::npos);
    TEST_ASSERT(why.find("Expecting a FLOAT") != std::string::npos);
    TEST_ASSERT(!ok(t.tValue, "{", &why));
    TEST_ASSERT(why.find("not valid JSON") != std::string::npos);
}

}  // namespace

void registerEcoJsonDriverTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoJsonDriver: JSON in by type, JSON out, native-only conventions", test_accepts));
    suite.add(Testing::TestCase("EcoJsonDriver: refusals in the JS backend's words", test_refusals));
    suite.add(Testing::TestCase("EcoJsonDriver: accepts what the native port decoders accepted", test_accepts_like_the_decoders));
}
