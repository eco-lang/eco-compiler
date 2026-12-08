/**
 * Tests for the test-only JSON driver (test/support/EcoJsonDriver.hpp, plans/native-port-values.md step 3.6): its
 * acceptance rules, its refusal texts (which are the payload check's of PORT_009, so the E2E and embed tests that
 * pin them keep passing), the native-only conventions, and rendering back.
 */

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

struct Types {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tBool, tUnit, tChar, tRecord, tTupleIS, tMaybeInt, tListRecord, tShape, tColour,
        tDictIntInt, tValue, tDyn;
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

// Round trip: JSON in, value built, JSON out.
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
    TEST_ASSERT(roundTrip(t.tUnit, R"({"any":"thing"})", {}) == "null");   // flags of type ()
    TEST_ASSERT(roundTrip(t.tValue, R"({"a":[1,2.5,null,"s",{"b":false}]})") ==
                R"({"a":[1,2.5,null,"s",{"b":false}]})");
    TEST_ASSERT(roundTrip(t.tChar, R"("é")") == R"("é")");
    TEST_ASSERT(roundTrip(t.tShape, R"({"$":"Circle","a":[1.5]})") == R"({"$":"Circle","a":[1.5]})");
    TEST_ASSERT(roundTrip(t.tShape, R"({"$":"Square"})") == R"({"$":"Square"})");
    TEST_ASSERT(roundTrip(t.tDictIntInt, "[[3,30],[1,10]]") == "[[1,10],[3,30]]");
    TEST_ASSERT(roundTrip(t.tDyn, R"({"type":"Int","value":7})") == R"({"type":"Int","value":7})");
    // A lone surrogate survives both ways.
    TEST_ASSERT(roundTrip(t.tString, R"("a\ud800b")") == R"("a\ud800b")");
}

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

// What the driver accepts is what the native decoders the payload check of PORT_009 mirrored accepted (its K20
// cases, kept when the check was deleted): Int is an integer or an integral float in the i64 range, a tuple an
// array of at least its arity, a record an object with every field.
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
