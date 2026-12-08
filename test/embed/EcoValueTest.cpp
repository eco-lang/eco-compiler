/**
 * Tests for the host's value cursor and type introspection (eco_embed.h "Values", runtime embed/EcoValue.cpp;
 * plans/native-port-values.md step 2).
 *
 * Values are built in the heap in compiled code's forms (TypeGraphFixture.hpp gives the types) and read through
 * the C API twice: borrowed, inside a delivery made by the test hook, and owned, after `eco_value_retain`.
 */

#include "EcoValueTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/DynamicHeap.hpp"
#include "../../runtime/src/allocator/ElmCoreContainers.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/JsonMapping.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/embed/EcoValue.hpp"
#include "../../runtime/include/eco/eco_embed.h"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"

#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

std::string utf8(const eco_value* v) {
    const size_t n = eco_value_string_utf8(v, nullptr, 0);
    std::string out(n, '\0');
    std::vector<char> buf(n + 1);
    eco_value_string_utf8(v, buf.data(), buf.size());
    out.assign(buf.data(), n);
    return out;
}

struct Types {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tChar, tBool, tString, tUnit, tListInt, tRecord, tMaybeInt, tShape, tTupleIS, tValue,
        tBytes, tDyn, tDictIntInt, tColour, tSetInt, tArrayInt, tNullable;
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tChar = fg.prim(EcoPrimKind::Char);
        tBool = fg.prim(EcoPrimKind::Bool);
        tString = fg.prim(EcoPrimKind::String);
        tUnit = fg.prim(EcoPrimKind::Unit);
        tListInt = fg.list(tInt);
        // { age : Int, name : String, ok : Bool } in layout order: the unboxed Int first.
        tRecord = fg.record({{"age", tInt}, {"name", tString}, {"ok", tBool}});
        tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                              EcoBuiltin::Maybe, 0, {tInt});
        tShape = fg.custom("Main.Shape", {{"Circle", 0, {tFloat}}, {"Square", 1, {}}, {"Rect", 2, {tInt, tInt}}});
        tTupleIS = fg.tuple({tInt, tString});
        tValue = fg.custom("Json.Encode.Value", {{"Value", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::JsonValue);
        tBytes = fg.custom("Bytes.Bytes", {}, EcoTypeKind::Custom, EcoBuiltin::Bytes);
        tDyn = fg.custom("Dynamic.Dynamic", {{"Dynamic", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::Dynamic);
        tColour = fg.custom("Dict.NColor", {{"Red", 0, {}}, {"Black", 1, {}}});
        tDictIntInt = fg.reserve();
        fg.customAt(tDictIntInt, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tInt, tDictIntInt, tDictIntInt}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tInt});
        uint32_t tDictIntUnit = fg.reserve();
        fg.customAt(tDictIntUnit, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tUnit, tDictIntUnit, tDictIntUnit}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tUnit});
        tSetInt = fg.custom("Set.Set", {{"Set_elm_builtin", 0, {tDictIntUnit}}}, EcoTypeKind::Custom,
                            EcoBuiltin::Set, 0, {tInt});
        uint32_t tJsArrayInt = fg.custom("Elm.JsArray.JsArray", {{"JsArray", 0, {tInt}}});
        uint32_t tNode = fg.reserve();
        uint32_t tJsArrayNode = fg.custom("Elm.JsArray.JsArray", {{"JsArray", 0, {tNode}}});
        fg.customAt(tNode, "Array.Node", {{"SubTree", 0, {tJsArrayNode}}, {"Leaf", 1, {tJsArrayInt}}});
        tArrayInt = fg.custom("Array.Array", {{"Array_elm_builtin", 0, {tInt, tInt, tJsArrayNode, tJsArrayInt}}},
                              EcoTypeKind::Custom, EcoBuiltin::Array, 0, {tInt});
        tNullable = fg.nullable(tString, "Nothing", "Just", false, 0);
    }
};

// Runs `body` twice: with a borrowed cursor at `v` inside a delivery, and with an owned one after retaining it.
void bothWays(HPointer v, uint32_t type, const std::function<void(const eco_value*)>& body) {
    struct Ctx {
        const std::function<void(const eco_value*)>* body;
        eco_owned_value* owned = nullptr;
    } ctx{&body};
    embedapi::withBorrowedForTest(
        tg::Slot{hpBits(v), 0, type},
        [](const eco_value* c, void* u) {
            auto* x = static_cast<Ctx*>(u);
            (*x->body)(c);
            x->owned = eco_value_retain(c);
        },
        &ctx);
    TEST_ASSERT(ctx.owned != nullptr);
    eco_value root;
    eco_value_root(ctx.owned, &root);
    body(&root);
    eco_value_unref(ctx.owned);
}

void test_scalars_and_records() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    std::vector<Unboxable> vals(3);
    vals[0].i = 42;
    vals[1].p = str("Ann \xF0\x9F\x99\x82");
    vals[2].p = alloc::elmTrue();
    HPointer rec = alloc::record(vals, std::vector<u8>{1, 0, 0});
    bothWays(rec, t.tRecord, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_RECORD);
        TEST_ASSERT(eco_value_count(v) == 3);
        eco_value f;
        TEST_ASSERT(eco_value_field(v, "age", &f) == ECO_VALUE_OK && eco_value_int(&f) == 42);
        TEST_ASSERT(eco_value_field(v, "name", &f) == ECO_VALUE_OK && utf8(&f) == "Ann \xF0\x9F\x99\x82");
        TEST_ASSERT(eco_value_string_length(&f) == 6);
        TEST_ASSERT(eco_value_field(v, "ok", &f) == ECO_VALUE_OK && eco_value_bool(&f) == 1);
        TEST_ASSERT(eco_value_field(v, "nope", &f) == ECO_VALUE_NO_SUCH_FIELD);
        // Fields by index are in name order; eco_type_field_index finds them.
        const uint32_t ni = eco_type_field_index(t.tRecord, "name");
        TEST_ASSERT(ni == 1 && eco_value_at(v, ni, &f) == ECO_VALUE_OK && eco_value_kind(&f) == ECO_STRING);
        // A wrong-kind read fails with a status, and the next good read clears it.
        TEST_ASSERT(eco_value_int(&f) == 0 && eco_last_value_status() == ECO_VALUE_WRONG_KIND);
        TEST_ASSERT(eco_value_count(v) == 3 && eco_last_value_status() == ECO_VALUE_OK);
        TEST_ASSERT(eco_value_at(v, 3, &f) == ECO_VALUE_OUT_OF_RANGE);
    });
    bothWays(alloc::tuple2(alloc::unboxedInt(7), Unboxable{.p = str("seven")}, 1), t.tTupleIS,
             [&](const eco_value* v) {
                 TEST_ASSERT(eco_value_kind(v) == ECO_TUPLE && eco_value_count(v) == 2);
                 eco_value a, b;
                 TEST_ASSERT(eco_value_at(v, 0, &a) == 0 && eco_value_int(&a) == 7);
                 TEST_ASSERT(eco_value_at(v, 1, &b) == 0 && utf8(&b) == "seven");
             });
}

void test_custom_maybe_dynamic() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    bothWays(alloc::justKind(alloc::unboxedInt(5), 1), t.tMaybeInt, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_MAYBE);
        eco_value p;
        TEST_ASSERT(eco_value_just(v, &p) == ECO_VALUE_OK && eco_value_int(&p) == 5);
    });
    bothWays(alloc::nothing(), t.tMaybeInt, [&](const eco_value* v) {
        eco_value p;
        TEST_ASSERT(eco_value_just(v, &p) == ECO_VALUE_NOTHING);
    });
    std::vector<Unboxable> rect(2);
    rect[0].i = 3;
    rect[1].i = 4;
    bothWays(alloc::custom(2, rect, std::vector<u8>{1, 1}), t.tShape, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_CUSTOM);
        TEST_ASSERT(std::string(eco_value_ctor_name(v)) == "Rect" && eco_value_ctor_index(v) == 2);
        eco_value a;
        TEST_ASSERT(eco_value_count(v) == 2 && eco_value_at(v, 1, &a) == 0 && eco_value_int(&a) == 4);
    });
    bothWays(hpFromBits(nullConsWordFor(1)), t.tShape, [&](const eco_value* v) {
        TEST_ASSERT(std::string(eco_value_ctor_name(v)) == "Square" && eco_value_count(v) == 0);
    });
    // A nullable Maybe String: Just "t" is the String itself.
    bothWays(str("t"), t.tNullable, [&](const eco_value* v) {
        TEST_ASSERT(std::string(eco_value_ctor_name(v)) == "Just");
        eco_value a;
        TEST_ASSERT(eco_value_at(v, 0, &a) == 0 && utf8(&a) == "t");
    });
    // A Dynamic holding a boxed Float, read at its own type.
    HPointer boxed = alloc::allocFloat(2.5);
    bothWays(dyn::makeDynamic(t.tFloat, boxed), t.tDyn, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_DYNAMIC);
        eco_value p;
        TEST_ASSERT(eco_value_dynamic(v, &p) == 0 && eco_value_type(&p) == t.tFloat && eco_value_float(&p) == 2.5);
    });
}

void test_containers() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    std::vector<i64> ints;
    for (i64 i = 0; i < 1000; ++i) ints.push_back(i * 2);
    bothWays(alloc::listFromInts(ints), t.tListInt, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_LIST && eco_value_count(v) == 1000);
        eco_iter* it = eco_iter_new(v);
        eco_value e;
        i64 i = 0;
        int rc;
        while ((rc = eco_iter_next(it, &e, nullptr)) == 1) {
            TEST_ASSERT(eco_value_int(&e) == i * 2);
            ++i;
        }
        TEST_ASSERT(rc == 0 && i == 1000);
        eco_iter_free(it);
    });
    alloc::RootedElems elems;
    for (size_t i = 0; i < 1100; ++i) elems.push(alloc::unboxedInt(static_cast<i64>(i)), 1);
    bothWays(alloc::buildElmArray(elems, 1), t.tArrayInt, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_ARRAY && eco_value_count(v) == 1100);
        eco_value e;
        for (uint32_t i : {0u, 1u, 31u, 32u, 33u, 1023u, 1024u, 1099u}) {
            TEST_ASSERT(eco_value_at(v, i, &e) == 0 && eco_value_int(&e) == static_cast<i64>(i));
        }
        TEST_ASSERT(eco_value_at(v, 1100, &e) == ECO_VALUE_OUT_OF_RANGE);
    });
    alloc::RootedElems kv;
    for (size_t i = 0; i < 100; ++i) {
        kv.push(alloc::unboxedInt(static_cast<i64>(i * 2)), 1);
        kv.push(alloc::unboxedInt(static_cast<i64>(i * 10)), 1);
    }
    bothWays(alloc::dictFromSorted(kv, 0, 100), t.tDictIntInt, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_DICT && eco_value_count(v) == 100);
        eco_iter* it = eco_iter_new(v);
        eco_value k, val;
        i64 i = 0;
        while (eco_iter_next(it, &k, &val) == 1) {
            TEST_ASSERT(eco_value_int(&k) == i * 2 && eco_value_int(&val) == i * 10);
            ++i;
        }
        TEST_ASSERT(i == 100);
        eco_iter_free(it);
    });
}

void test_strings_bytes_json() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    // A lone surrogate reads as U+FFFD in UTF-8 and as itself in the UTF-16 segments.
    std::u16string s16 = u"a\xD800" u"b\U0001F642";
    bothWays(alloc::allocString(s16), t.tString, [&](const eco_value* v) {
        TEST_ASSERT(utf8(v) == "a\xEF\xBF\xBD" "b\xF0\x9F\x99\x82");
        TEST_ASSERT(eco_value_string_length(v) == 5);
        std::u16string back;
        eco_value_string_segments(
            v,
            [](const void* p, size_t n, int enc, void* u) {
                auto* out = static_cast<std::u16string*>(u);
                if (enc == ECO_ENC_UTF16) out->append(static_cast<const char16_t*>(p), n);
                return 0;
            },
            &back);
        TEST_ASSERT(back == s16);
    });
    bothWays(str("plain ascii"), t.tString, [&](const eco_value* v) {
        int enc = -1;
        eco_value_string_segments(
            v,
            [](const void*, size_t, int e, void* u) {
                *static_cast<int*>(u) = e;
                return 0;
            },
            &enc);
        TEST_ASSERT(enc == ECO_ENC_ASCII || enc == ECO_ENC_UTF16);
        TEST_ASSERT(utf8(v) == "plain ascii");
    });
    std::vector<u8> b(300);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<u8>(i);
    bothWays(alloc::allocByteBuffer(b.data(), b.size()), t.tBytes, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_BYTES);
        const uint8_t* d;
        size_t n;
        eco_value_bytes(v, &d, &n);
        TEST_ASSERT(n == 300 && std::memcmp(d, b.data(), n) == 0);
    });
    // JSON: {"a": 1, "b": [true, "x", 2.5]}.
    alloc::RootedSlots s;
    s.push(alloc::elmTrue());
    s.push(str("x"));
    s.push(json::makeFloat(2.5));
    HPointer arr = json::buildArrayForm(s, 0, 3);
    s.truncate(0);
    s.push(json::makeInt(1));
    s.push(arr);
    s.push(str("a"));
    s.push(str("b"));
    HPointer obj = json::buildObjectForm(s, 0, 2);
    bothWays(obj, t.tValue, [&](const eco_value* v) {
        TEST_ASSERT(eco_value_kind(v) == ECO_JSON && eco_value_json_kind(v) == ECO_JSON_OBJECT);
        TEST_ASSERT(eco_value_count(v) == 2);
        eco_value a, bb, e;
        TEST_ASSERT(eco_value_field(v, "a", &a) == 0 && eco_value_json_kind(&a) == ECO_JSON_INT &&
                    eco_value_int(&a) == 1);
        TEST_ASSERT(eco_value_field(v, "b", &bb) == 0 && eco_value_json_kind(&bb) == ECO_JSON_ARRAY);
        TEST_ASSERT(eco_value_at(&bb, 0, &e) == 0 && eco_value_bool(&e) == 1);
        TEST_ASSERT(eco_value_at(&bb, 1, &e) == 0 && utf8(&e) == "x");
        TEST_ASSERT(eco_value_at(&bb, 2, &e) == 0 && eco_value_float(&e) == 2.5);
        eco_iter* it = eco_iter_new(v);
        eco_value k, val;
        std::string keys;
        while (eco_iter_next(it, &k, &val) == 1) keys += utf8(&k);
        TEST_ASSERT(keys == "ab");
        eco_iter_free(it);
        // A synthetic node cannot be retained on its own; a Value word can.
        eco_owned_value* o = eco_value_retain(&bb);
        TEST_ASSERT(o != nullptr);
        eco_value_unref(o);
    });
}

void test_validity() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    HPointer v = str("borrowed");
    eco_value kept;
    embedapi::withBorrowedForTest(
        tg::Slot{hpBits(v), 0, t.tString},
        [](const eco_value* c, void* u) {
            *static_cast<eco_value*>(u) = *c;
            TEST_ASSERT(eco_value_status(c) == ECO_VALUE_OK);
            // A cursor whose epoch is not the heap's is stale.
            eco_value stale = *c;
            stale.w[6] ^= 1;
            TEST_ASSERT(eco_value_status(&stale) == ECO_VALUE_STALE);
            TEST_ASSERT(eco_value_kind(&stale) == 0 && eco_last_value_status() == ECO_VALUE_STALE);
        },
        &kept);
    // After its delivery, the cursor is refused.
    TEST_ASSERT(eco_value_status(&kept) == ECO_VALUE_EXPIRED);
    TEST_ASSERT(eco_value_string_length(&kept) == 0 && eco_last_value_status() == ECO_VALUE_EXPIRED);
    static_assert(sizeof(eco_value) == 64, "eco_value is 64 bytes");
}

void test_types() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    const uint32_t n = eco_type_count();
    TEST_ASSERT(n > 10);
    for (uint32_t i = 0; i < n; ++i) {
        char buf[256];
        const size_t len = eco_type_print(i, buf, sizeof buf);
        TEST_ASSERT(len < sizeof buf);
        const eco_type back = eco_type_lookup(buf);
        // Two ids may print alike (the fixture reuses names); the lookup gives one with the same text.
        char again[256];
        eco_type_print(back, again, sizeof again);
        TEST_ASSERT(std::string(buf) == again);
    }
    TEST_ASSERT(eco_type_kind(t.tRecord) == ECO_RECORD && eco_type_field_count(t.tRecord) == 3);
    TEST_ASSERT(std::string(eco_type_field_name(t.tRecord, 2)) == "ok" && eco_type_field(t.tRecord, 2) == t.tBool);
    TEST_ASSERT(eco_type_kind(t.tShape) == ECO_CUSTOM && eco_type_ctor_count(t.tShape) == 3);
    TEST_ASSERT(eco_type_ctor_index(t.tShape, "Rect") == 2 && eco_type_ctor_arity(t.tShape, 2) == 2);
    TEST_ASSERT(eco_type_ctor_arg(t.tShape, 0, 0) == t.tFloat);
    TEST_ASSERT(eco_type_kind(t.tMaybeInt) == ECO_MAYBE && eco_type_kind(t.tDictIntInt) == ECO_DICT);
    TEST_ASSERT(eco_type_kind(t.tSetInt) == ECO_SET && eco_type_kind(t.tArrayInt) == ECO_ARRAY);
    TEST_ASSERT(eco_type_kind(t.tValue) == ECO_JSON && eco_type_kind(t.tBytes) == ECO_BYTES);
    TEST_ASSERT(eco_type_arg_count(t.tListInt) == 1 && eco_type_arg(t.tListInt, 0) == t.tInt);
    TEST_ASSERT(std::string(eco_type_name(t.tShape)) == "Main.Shape" && eco_type_name(t.tRecord) == nullptr);
    // A nullable type's two constructors: the value one first for Maybe-shaped types without a null-cons word.
    TEST_ASSERT(eco_type_ctor_count(t.tNullable) == 2 && std::string(eco_type_ctor_name(t.tNullable, 0)) == "Just");
}

}  // namespace

void registerEcoValueTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoValue: records, tuples and scalars, borrowed and owned", test_scalars_and_records));
    suite.add(Testing::TestCase("EcoValue: constructors, Maybe, nullable and Dynamic", test_custom_maybe_dynamic));
    suite.add(Testing::TestCase("EcoValue: List, Array (by index) and Dict", test_containers));
    suite.add(Testing::TestCase("EcoValue: Strings, Bytes and Json.Value", test_strings_bytes_json));
    suite.add(Testing::TestCase("EcoValue: expired and stale cursors are refused", test_validity));
    suite.add(Testing::TestCase("EcoValue: type introspection", test_types));
}
