// Native elm/json kernel tests (plans/json-value-native-representation.md, HEAP_093).
//
// Values are built through the exported kernels, as compiled Elm code builds them, and every value a test
// keeps is held in one RootedSlots buffer (`Tree`), because any kernel call may collect. Expected texts are
// what node's JSON.parse and JSON.stringify give (recorded 2026-12-07), except where eco keeps all 64 bits of
// an Int, noted at the row.

#include "JsonKernelTest.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/JsonValue.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "../../elm-kernel-cpp/src/KernelExports.h"
#include "../../elm-kernel-cpp/src/ExportHelpers.hpp"
#include "../../elm-kernel-cpp/src/json/JsonTape.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"
#include "../../runtime/src/allocator/JsonMapping.hpp"
#include "../TestSuite.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace Elm;
namespace Ex = Elm::Kernel::Export;

extern "C" HPtr eco_json_run_on_utf8(HPtr decoder, const char* text, size_t n);
extern "C" char* eco_json_encode_utf8(HPtr value, size_t* len);

namespace {

struct Tree {
    alloc::RootedSlots slots{256};
    size_t keep(HPtr h) {
        slots.push(h.toHPointer());
        return slots.size() - 1;
    }
    size_t keepHP(HPointer h) { return keep(HPtr::fromHPointer(h)); }
    HPtr operator[](size_t i) { return HPtr::fromHPointer(slots[i]); }
    uint64_t bits(size_t i) { return (*this)[i].toBits(); }
};

size_t str(Tree& t, const std::string& utf8) { return t.keepHP(alloc::allocStringFromUTF8(utf8)); }

// A String of UTF-16 units, so the parser's UTF-16 path runs.
size_t wide(Tree& t, const std::string& ascii) {
    std::u16string u(ascii.begin(), ascii.end());
    u.push_back(u'\u00e9');  // forces a UTF-16 String; trimmed again below
    HPointer s = alloc::allocString(u);
    return t.keepHP(s);
}

std::string utf8Of(uint64_t bits) {
    void* p = json::stringObj(bits);
    return p ? StringOps::toStdString(p) : std::string();
}

bool isOk(HPtr result) {
    Custom* r = static_cast<Custom*>(Ex::toPtr(result.toBits()));
    return r != nullptr && r->ctor == 0;
}

HPtr okPayload(HPtr result) {
    TEST_ASSERT(isOk(result));
    return HPtr::fromHPointer(static_cast<Custom*>(Ex::toPtr(result.toBits()))->values[0].p);
}

// Parses `text` with `Decode.value`; fails the test if it does not parse.
size_t parse(Tree& t, const std::string& text) {
    size_t s = str(t, text);
    HPtr result = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s]);
    if (!isOk(result)) TEST_FAIL("did not parse: " + text);
    return t.keepHP(static_cast<Custom*>(Ex::toPtr(result.toBits()))->values[0].p);
}

// The parser's error message for `text`, or "" when it parses.
std::string parseError(Tree& t, const std::string& text) {
    size_t s = str(t, text);
    HPtr result = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s]);
    if (isOk(result)) return "";
    Custom* err = static_cast<Custom*>(Ex::toPtr(result.toBits()));
    Custom* failure = static_cast<Custom*>(Allocator::resolveFast(err->values[0].p));
    return utf8Of(hpBits(failure->values[0].p));
}

std::string encode(Tree& t, size_t v, int64_t indent = 0) {
    HPtr s = Elm_Kernel_Json_encode(indent, t[v]);
    return utf8Of(s.toBits());
}

bool eq(Tree& t, size_t a, size_t b) {
    return alloc::boolValue(Elm_Kernel_Utils_equal(t[a], t[b]).toHPointer());
}

int64_t hashOf(Tree& t, size_t v) { return eco_hash_value(t[v]); }

void expectText(Tree& t, const std::string& in, const std::string& want) {
    size_t v = parse(t, in);
    std::string got = encode(t, v);
    if (got != want) TEST_FAIL("parse+encode `" + in + "`: got `" + got + "`, want `" + want + "`");
    // The host entries agree with the Elm-String ones.
    size_t len = 0;
    char* host = eco_json_encode_utf8(t[v], &len);
    std::string hostText(host, len);
    std::free(host);
    if (hostText != want) TEST_FAIL("eco_json_encode_utf8 `" + in + "`: got `" + hostText + "`");
    HPtr r = eco_json_run_on_utf8(Elm_Kernel_Json_decodeValue(), in.data(), in.size());
    if (!isOk(r)) TEST_FAIL("eco_json_run_on_utf8 rejected `" + in + "`");
}

void* identityEvaluator(void* args[]) { return args[0]; }
HPtr identityClosure() { return eco_alloc_closure_fn(reinterpret_cast<void*>(&identityEvaluator), 1, 0); }

// An encoder that allocates garbage first (a GC point inside `addEntry`'s callback).
void* garbageIdentityEvaluator(void* args[]) {
    HPointer v = HPtr::fromBits(reinterpret_cast<uint64_t>(args[0])).toHPointer();
    {
        Elm::StackRootGuard g(&v);
        allocateGarbageInts(Allocator::instance(), 200);
    }
    return reinterpret_cast<void*>(HPtr::fromHPointer(v).toBits());
}
HPtr garbageIdentityClosure() {
    return eco_alloc_closure_fn(reinterpret_cast<void*>(&garbageIdentityEvaluator), 1, 0);
}

// (a, b) -> a ++ b, through the String kernel; it allocates, so a collection can run inside the callback.
void* appendEvaluator(void* args[]) {
    HPtr a = HPtr::fromBits(reinterpret_cast<uint64_t>(args[0]));
    HPtr b = HPtr::fromBits(reinterpret_cast<uint64_t>(args[1]));
    HPointer bh = b.toHPointer(), ah = a.toHPointer();
    {
        Elm::StackRootGuard g(&ah, &bh);
        allocateGarbageInts(Allocator::instance(), 50);
    }
    return reinterpret_cast<void*>(Elm_Kernel_Utils_append(HPtr::fromHPointer(ah), HPtr::fromHPointer(bh)).toBits());
}

// ---- J1: the parser and the writer against JSON.parse and JSON.stringify ------------------------------

void test_round_trips() {
    initAllocator();
    Tree t;
    // Key order: array-index keys first, ascending, then insertion order; a repeated key keeps its first
    // position and takes its last value; __proto__ is an ordinary own key.
    expectText(t, "{\"b\":1,\"a\":2,\"1\":3,\"0\":4}", "{\"0\":4,\"1\":3,\"b\":1,\"a\":2}");
    expectText(t, "{\"a\":1,\"b\":2,\"a\":3}", "{\"a\":3,\"b\":2}");
    expectText(t, "{\"10\":1,\"9\":2,\"01\":3,\"4294967295\":4,\"4294967294\":5}",
               "{\"9\":2,\"10\":1,\"4294967294\":5,\"01\":3,\"4294967295\":4}");
    expectText(t, "{\"__proto__\":1}", "{\"__proto__\":1}");
    expectText(t, "{\"a\":{\"a\":{\"a\":[]}}}", "{\"a\":{\"a\":{\"a\":[]}}}");
    // Numbers.
    expectText(t, "[1.0,-0,-0.0,1e400,-1e400,1.5e-7,1e21,123456789012345678901234567890,0.1,1e-400,5e-324]",
               "[1,0,0,null,null,1.5e-7,1e+21,1.2345678901234568e+29,0.1,0,5e-324]");
    expectText(t, "[3.141592653589793,2.718281828459045e10,1E2,1e+2,-12.5e-1]",
               "[3.141592653589793,27182818284.59045,100,100,-1.25]");
    // eco keeps every Int that fits i64 (JS prints 9223372036854776000); one beyond is a Float.
    expectText(t, "[9223372036854775807,-9223372036854775808,9223372036854775808,1234567890123456789]",
               "[9223372036854775807,-9223372036854775808,9223372036854776000,1234567890123456789]");
    // Strings: escapes, lone surrogates kept, pairs joined, control characters escaped.
    expectText(t, "\"\\/\\b\\f\\n\\r\\t\\\"\\\\\"", "\"/\\b\\f\\n\\r\\t\\\"\\\\\"");
    expectText(t, "[\"\\ud83d\",\"\\ud83d\\ude00\",\"\\ude00\\ud83d\",\"a\\u0000\\u001f\"]",
               "[\"\\ud83d\",\"\xF0\x9F\x98\x80\",\"\\ude00\\ud83d\",\"a\\u0000\\u001f\"]");
    expectText(t, "\"\xC3\xA9\xE2\x82\xAC\"", "\"\xC3\xA9\xE2\x82\xAC\"");
    expectText(t, "{\"\":\"\"}", "{\"\":\"\"}");
    expectText(t, " [ 1 , { } , [ ] , true , false , null ] ", "[1,{},[],true,false,null]");
    // The UTF-16 input path.
    {
        size_t s = wide(t, "{\"k\":[1,\"x\"]}  ");
        HPtr r = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s]);
        TEST_ASSERT(!isOk(r));  // the trailing é is not JSON
        std::u16string u = u"{\"k\":[1,\"\u00e9\\u00e9\"]}";
        size_t s2 = t.keepHP(alloc::allocString(u));
        HPtr r2 = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s2]);
        TEST_ASSERT(isOk(r2));
        size_t v = t.keepHP(static_cast<Custom*>(Ex::toPtr(r2.toBits()))->values[0].p);
        TEST_ASSERT(encode(t, v) == "{\"k\":[1,\"\xC3\xA9\xC3\xA9\"]}");
    }
    // Indentation, as JSON.stringify(v, null, 2).
    {
        size_t v = parse(t, "{\"a\":[1,2],\"b\":{},\"c\":[]}");
        TEST_ASSERT(encode(t, v, 2) == "{\n  \"a\": [\n    1,\n    2\n  ],\n  \"b\": {},\n  \"c\": []\n}");
        TEST_ASSERT(encode(t, v, 99) == encode(t, v, 10));
    }
    // Deep nesting: no recursion in the parser or the writer.
    {
        const int depth = 100000;
        std::string deep(depth, '[');
        deep += std::string(depth, ']');
        size_t v = parse(t, deep);
        TEST_ASSERT(encode(t, v) == deep);
    }
}

// ---- J2: what JSON.parse rejects --------------------------------------------------------------------------

void test_parse_errors() {
    initAllocator();
    Tree t;
    const char* bad[] = {"",        " ",      "{",       "[1,]",    "[1 2]",   "01",     "1.",      ".5",
                         "-",       "+1",     "1e",      "1e+",     "NaN",     "Infinity", "tru",   "nul",
                         "\"a",     "\"\\x\"", "\"\\u12\"", "{\"a\" 1}", "{\"a\":}", "{a:1}", "[1] x", "'a'",
                         "\"a\nb\"", "{\"a\":1,}", "[,]",   "\"\\u12G4\""};
    for (const char* b : bad) {
        std::string e = parseError(t, b);
        if (e.rfind("This is not valid JSON! ", 0) != 0) TEST_FAIL(std::string("accepted or wrong message: `") + b + "`: " + e);
    }
    // Invalid UTF-8 from a host is rejected; the same bytes cannot come from an Elm String.
    const char hostBad[] = "\"\xC3\x28\"";
    TEST_ASSERT(!isOk(eco_json_run_on_utf8(Elm_Kernel_Json_decodeValue(), hostBad, sizeof hostBad - 1)));
    const char overlong[] = "\"\xC0\xAF\"";
    TEST_ASSERT(!isOk(eco_json_run_on_utf8(Elm_Kernel_Json_decodeValue(), overlong, sizeof overlong - 1)));
    const char surrogateUtf8[] = "\"\xED\xA0\x80\"";
    TEST_ASSERT(!isOk(eco_json_run_on_utf8(Elm_Kernel_Json_decodeValue(), surrogateUtf8, sizeof surrogateUtf8 - 1)));
}

// ---- J3: == and the hash on Values ------------------------------------------------------------------------

void test_equality_and_hash() {
    initAllocator();
    Tree t;
    struct Row {
        const char* a;
        const char* b;
        bool equal;
    };
    const Row rows[] = {
        {"{\"a\":1,\"b\":[1,2]}", "{\"b\":[1,2.0],\"a\":1.0}", true},
        {"0", "-0", true},
        {"0", "-0.0", true},
        {"1", "1.5", false},
        {"[1]", "[1,2]", false},
        {"[1,2]", "[1]", false},
        {"{\"a\":1}", "{\"a\":1,\"b\":2}", false},
        {"{\"a\":1,\"b\":2}", "{\"a\":1}", false},
        {"{\"a\":1}", "{\"b\":1}", false},
        {"\"1\"", "1", false},
        {"null", "false", false},
        {"[]", "{}", false},
        {"[]", "5", false},
        {"{}", "\"x\"", false},
        {"[\"a\",\"b\"]", "\"ab\"", false},
        {"{\"0\":1}", "[1]", false},
        {"9007199254740993", "9007199254740992.0", false},
        {"9007199254740992", "9007199254740992.0", true},
        {"1e400", "1e401", true},
        {"1e400", "-1e400", false},
        {"\"\"", "\"\"", true},
        {"{\"x\":{\"y\":[1,{\"z\":null}]}}", "{\"x\":{\"y\":[1.0,{\"z\":null}]}}", true},
        {"{\"x\":{\"y\":[1,{\"z\":null}]}}", "{\"x\":{\"y\":[1.0,{\"z\":false}]}}", false},
    };
    for (const Row& r : rows) {
        size_t a = parse(t, r.a);
        size_t b = parse(t, r.b);
        if (eq(t, a, b) != r.equal || eq(t, b, a) != r.equal)
            TEST_FAIL(std::string("== `") + r.a + "` `" + r.b + "`");
        if (r.equal && hashOf(t, a) != hashOf(t, b)) TEST_FAIL(std::string("hash `") + r.a + "` `" + r.b + "`");
    }
    // Objects with many members (over the hash's budget) in different orders: equal, one hash.
    std::string fwd = "{", rev = "{";
    for (int i = 0; i < 300; ++i) {
        if (i) fwd += ",";
        fwd += "\"k" + std::to_string(i) + "\":[" + std::to_string(i) + ",{\"n\":" + std::to_string(i) + "}]";
    }
    for (int i = 299; i >= 0; --i) {
        if (i != 299) rev += ",";
        rev += "\"k" + std::to_string(i) + "\":[" + std::to_string(i) + ".0,{\"n\":" + std::to_string(i) + "}]";
    }
    fwd += "}";
    rev += "}";
    size_t a = parse(t, fwd), b = parse(t, rev);
    TEST_ASSERT(eq(t, a, b) && eq(t, b, a));
    TEST_ASSERT(hashOf(t, a) == hashOf(t, b));
    for (int n : {3, 20, 32, 33}) {
        std::string x = "{", y = "{";
        for (int i = 0; i < n; ++i) {
            if (i) x += ",";
            x += "\"m" + std::to_string(i) + "\":" + std::to_string(i);
        }
        for (int i = n - 1; i >= 0; --i) {
            if (i != n - 1) y += ",";
            y += "\"m" + std::to_string(i) + "\":" + std::to_string(i) + ".0";
        }
        size_t p = parse(t, x + "}"), q = parse(t, y + "}");
        TEST_ASSERT(eq(t, p, q) && hashOf(t, p) == hashOf(t, q));
    }
    // A Value built by Json.Encode equals the same JSON parsed, whatever the number forms.
    size_t f = t.keep(identityClosure());
    size_t obj = t.keep(Elm_Kernel_Json_emptyObject());
    size_t ka = str(t, "a"), kb = str(t, "b");
    size_t one = t.keep(Elm_Kernel_Json_wrap_Float(1.0));
    size_t arr = t.keep(Elm_Kernel_Json_emptyArray());
    size_t two = t.keep(Elm_Kernel_Json_wrap_Int(2));
    arr = t.keep(Elm_Kernel_Json_addEntry(t[f], t[two], t[arr]));
    arr = t.keep(Elm_Kernel_Json_wrap(t[arr]));
    obj = t.keep(Elm_Kernel_Json_addField(t[kb], t[arr], t[obj]));
    obj = t.keep(Elm_Kernel_Json_addField(t[ka], t[one], t[obj]));
    obj = t.keep(Elm_Kernel_Json_wrap(t[obj]));
    size_t parsed = parse(t, "{\"a\":1,\"b\":[2]}");
    TEST_ASSERT(eq(t, obj, parsed) && hashOf(t, obj) == hashOf(t, parsed));
}

// ---- J4: Json.Encode's builders and wrap -----------------------------------------------------------------

void test_builders_and_wrap() {
    initAllocator();
    Tree t;
    size_t obj = t.keep(Elm_Kernel_Json_emptyObject());
    const char* keys[] = {"b", "a", "b", "1", "0"};
    for (int i = 0; i < 5; ++i) {
        size_t k = str(t, keys[i]);
        size_t v = t.keep(Elm_Kernel_Json_wrap_Int(i + 1));
        obj = t.keep(Elm_Kernel_Json_addField(t[k], t[v], t[obj]));
    }
    obj = t.keep(Elm_Kernel_Json_wrap(t[obj]));
    TEST_ASSERT(encode(t, obj) == "{\"0\":5,\"1\":4,\"b\":3,\"a\":2}");
    // Empty builders.
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap(Elm_Kernel_Json_emptyObject()))) == "{}");
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap(Elm_Kernel_Json_emptyArray()))) == "[]");
    // NaN is null by every Float path; a Char is a one-character String; "" is the Empty constant.
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap_Float(std::nan("")))) == "null");
    size_t boxedNan = t.keepHP(alloc::allocFloat(std::nan("")));
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap(t[boxedNan]))) == "null");
    TEST_ASSERT(Elm_Kernel_Json_wrap_Float(std::nan("")).toBits() == Elm_Kernel_Json_encodeNull().toBits());
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap_Char(0xE9))) == "\"\xC3\xA9\"");
    TEST_ASSERT(encode(t, t.keep(Elm_Kernel_Json_wrap_Char(0x1F600))) == "\"\xF0\x9F\x98\x80\"");
    HPtr emptyV = Elm_Kernel_Json_wrap(HPtr::fromHPointer(alloc::emptyString()));
    TEST_ASSERT(emptyV.toBits() == HPtr::fromHPointer(alloc::emptyString()).toBits());
    TEST_ASSERT(encode(t, t.keep(emptyV)) == "\"\"");
    // A user's nullary constructor and a user Custom pass through wrap unchanged.
    HPtr userConst = HPtr::fromBits(nullConsWordFor(3));
    TEST_ASSERT(Elm_Kernel_Json_wrap(userConst).toBits() == userConst.toBits());
    size_t userCustom = t.keepHP(alloc::custom(7, {alloc::unboxedInt(1)}, 0x1));
    TEST_ASSERT(Elm_Kernel_Json_wrap(t[userCustom]).toBits() == t.bits(userCustom));
    // A Value passes through wrap unchanged.
    TEST_ASSERT(Elm_Kernel_Json_wrap(t[obj]).toBits() == t.bits(obj));
}

// ---- J5: decoding the one representation -----------------------------------------------------------------

void test_decoding() {
    initAllocator();
    Tree t;
    auto decodeOn = [&](HPtr decoder, const std::string& text) -> HPtr {
        size_t s = str(t, text);
        return Elm_Kernel_Json_runOnString(decoder, t[s]);
    };
    // Decode.int on integral floats; -0 through Decode.float keeps its sign.
    for (const char* text : {"5.0", "1e3", "-0"}) TEST_ASSERT(isOk(decodeOn(Elm_Kernel_Json_decodeInt(), text)));
    TEST_ASSERT(!isOk(decodeOn(Elm_Kernel_Json_decodeInt(), "1.5")));
    TEST_ASSERT(!isOk(decodeOn(Elm_Kernel_Json_decodeInt(), "1e19")));
    HPtr f = decodeOn(Elm_Kernel_Json_decodeFloat(), "-0");
    TEST_ASSERT(isOk(f));
    TEST_ASSERT(std::signbit(static_cast<Custom*>(Ex::toPtr(f.toBits()))->values[0].f));
    // Decode.field finds a key in any String form, "" included.
    size_t fieldName = str(t, "");
    HPtr fieldDec = Elm_Kernel_Json_decodeField(t[fieldName], Elm_Kernel_Json_decodeInt());
    size_t fd = t.keep(fieldDec);
    HPtr r = decodeOn(t[fd], "{\"a\":1,\"\":7}");
    TEST_ASSERT(isOk(r) && static_cast<Custom*>(Ex::toPtr(r.toBits()))->values[0].i == 7);
    // Decode.string on "" gives the Empty constant.
    HPtr s = decodeOn(Elm_Kernel_Json_decodeString(), "\"\"");
    TEST_ASSERT(isOk(s));
    TEST_ASSERT(alloc::isEmptyString(static_cast<Custom*>(Ex::toPtr(s.toBits()))->values[0].p));
    // decodeValue on a Json.Encode Value returns it unconverted.
    size_t v = t.keep(Elm_Kernel_Json_wrap_Int(3));
    HPtr rv = Elm_Kernel_Json_run(Elm_Kernel_Json_decodeValue(), t[v]);
    TEST_ASSERT(isOk(rv) && hpBits(static_cast<Custom*>(Ex::toPtr(rv.toBits()))->values[0].p) == t.bits(v));
    // keyValuePairs in JS order.
    size_t kvd = t.keep(Elm_Kernel_Json_decodeKeyValuePairs(Elm_Kernel_Json_decodeInt()));
    HPtr kv = decodeOn(t[kvd], "{\"b\":1,\"0\":2}");
    TEST_ASSERT(isOk(kv));
    alloc::ListCursor c(static_cast<Custom*>(Ex::toPtr(kv.toBits()))->values[0].p);
    Tuple2* first = static_cast<Tuple2*>(Allocator::resolveFast(c.current().p));
    TEST_ASSERT(utf8Of(hpBits(first->a.p)) == "0" && first->b.i == 2);
}

// ---- J6: the tape (port payload checks and heap configs) -------------------------------------------------

void test_tape() {
    JsonTape::Document d;
    std::string err;
    const char* text = "{\"a\":[1,2.5,\"x\"],\"a\":true}";
    TEST_ASSERT(d.parse(text, std::strlen(text), err));
    const JsonTape::Node& root = d.root();
    TEST_ASSERT(root.type == JsonTape::Type::Object && root.count == 2);
    TEST_ASSERT(d.at(d.member(root, "a")).type == JsonTape::Type::Bool);  // the last of a repeated key
    TEST_ASSERT(d.print(0, 0) == "{\"a\":[1,2.5,\"x\"],\"a\":true}");
    TEST_ASSERT(!d.parse("{", 1, err) && err.find("end of JSON") != std::string::npos);
    std::string deep(50000, '[');
    deep += std::string(50000, ']');
    TEST_ASSERT(d.parse(deep.data(), deep.size(), err));
}

// ---- J7: GC pressure --------------------------------------------------------------------------------------

// A random JSON text in the writer's canonical form (unique non-index keys, so the text round-trips).
std::string randomJson(std::mt19937& rng, int depth) {
    std::uniform_int_distribution<int> kind(0, depth > 4 ? 4 : 6);
    switch (kind(rng)) {
    case 0: return "null";
    case 1: return rng() % 2 ? "true" : "false";
    case 2: return std::to_string(static_cast<int64_t>(rng()) - 2147483648LL);
    case 3: {
        std::string s = "\"";
        const int n = static_cast<int>(rng() % 12);
        for (int i = 0; i < n; ++i) s.push_back(static_cast<char>('a' + rng() % 26));
        return s + "\"";
    }
    case 4: return std::to_string(rng() % 1000) + ".5";
    case 5: {
        std::string s = "[";
        const int n = static_cast<int>(rng() % 8);
        for (int i = 0; i < n; ++i) s += (i ? "," : "") + randomJson(rng, depth + 1);
        return s + "]";
    }
    default: {
        std::string s = "{";
        const int n = static_cast<int>(rng() % 8);
        for (int i = 0; i < n; ++i) s += std::string(i ? "," : "") + "\"k" + std::to_string(i) + "\":" + randomJson(rng, depth + 1);
        return s + "}";
    }
    }
}

void test_gc_pressure() {
    initAllocator(pressureHeapConfig());
    Testing::rcCheck([](uint32_t seed) {
        Tree t;
        std::mt19937 rng(seed);
        std::string text = "[";
        for (int i = 0; i < 400; ++i) text += (i ? "," : "") + randomJson(rng, 0);
        text += "]";
        size_t v = parse(t, text);
        allocateGarbageInts(Allocator::instance(), 5000);
        RC_ASSERT(encode(t, v) == text);
        size_t w = parse(t, text);
        RC_ASSERT(eq(t, v, w) && hashOf(t, v) == hashOf(t, w));
    });
    // A long array (chunked) built through addEntry with a callback that collects, then finished by wrap.
    Tree t;
    size_t f = t.keep(garbageIdentityClosure());
    size_t arr = t.keep(Elm_Kernel_Json_emptyArray());
    const int n = 3000;
    for (int i = 0; i < n; ++i) {
        size_t e = t.keep(Elm_Kernel_Json_wrap_Int(i));
        arr = t.keep(Elm_Kernel_Json_addEntry(t[f], t[e], t[arr]));
    }
    arr = t.keep(Elm_Kernel_Json_wrap(t[arr]));
    std::string want = "[";
    for (int i = 0; i < n; ++i) want += (i ? "," : "") + std::to_string(i);
    want += "]";
    TEST_ASSERT(encode(t, arr) == want);
    // A large document parsed under pressure (chunked arrays, large Strings).
    std::string big = "{\"rows\":[";
    for (int i = 0; i < 50000; ++i)
        big += std::string(i ? "," : "") + "{\"id\":" + std::to_string(i) + ",\"name\":\"n" + std::to_string(i) + "\"}";
    big += "],\"blob\":\"" + std::string(100000, 'x') + "\"}";
    size_t bv = parse(t, big);
    TEST_ASSERT(encode(t, bv) == big);
}

// ---- J8: the JSONTestSuite corpus against JSON.parse and JSON.stringify -----------------------------------

std::vector<uint8_t> unhex(const std::string& h) {
    std::vector<uint8_t> out(h.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(std::stoul(h.substr(2 * i, 2), nullptr, 16));
    return out;
}

// test/json-test-suite/expected.tsv, recorded by record.js: each file's text as JavaScript reads it, and
// JSON.parse's answer. The text is given to `Json.Decode.decodeString Json.Decode.value` as a String, and an
// accepted one is written back with `Json.Encode.encode 0`.
void test_json_test_suite() {
    initAllocator();
    std::ifstream in(std::string(REPO_ROOT) + "/test/json-test-suite/expected.tsv");
    TEST_ASSERT(in.is_open());
    std::string line, failures;
    int files = 0;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        const std::string name = line.substr(0, t1), units = line.substr(t1 + 1, t2 - t1 - 1),
                          want = line.substr(t2 + 1);
        std::u16string text(units.size() / 4, u'\0');
        for (size_t i = 0; i < text.size(); ++i)
            text[i] = static_cast<char16_t>(std::stoul(units.substr(4 * i, 4), nullptr, 16));
        Tree t;
        size_t s = t.keepHP(alloc::allocString(text));
        HPtr result = Elm_Kernel_Json_runOnString(Elm_Kernel_Json_decodeValue(), t[s]);
        ++files;
        if (want == "REJECT") {
            if (isOk(result)) failures += " accepted:" + name;
            continue;
        }
        if (!isOk(result)) {
            failures += " rejected:" + name;
            continue;
        }
        size_t v = t.keepHP(static_cast<Custom*>(Ex::toPtr(result.toBits()))->values[0].p);
        const std::vector<uint8_t> w = unhex(want);
        if (encode(t, v) != std::string(w.begin(), w.end()))
            failures += " differs:" + name + "=" + encode(t, v);
    }
    TEST_ASSERT(files == 318);
    if (!failures.empty()) TEST_FAIL("JSONTestSuite:" + failures);
}

// ---- J9: JSON views (Json.Auto) through the mapping, under GC pressure -------------------------------

// A list of `n` records { age : Int, name : String }, rooted in `t`.
size_t personList(Tree& t, int n) {
    alloc::RootedSlots recs(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        std::vector<Unboxable> vals(2);
        vals[0].i = i;
        vals[1].p = alloc::allocStringFromUTF8("n" + std::to_string(i));
        recs.push(alloc::record(vals, std::vector<u8>{1, 0}));
    }
    return t.keepHP(alloc::listFromPointers(recs));
}

void test_json_views() {
    initAllocator(pressureHeapConfig());
    fixture::FixtureGraph fg;
    const uint32_t tInt = fg.prim(EcoPrimKind::Int);
    const uint32_t tFloat = fg.prim(EcoPrimKind::Float);
    const uint32_t tString = fg.prim(EcoPrimKind::String);
    const uint32_t tRecord = fg.record({{"age", tInt}, {"name", tString}});
    const uint32_t tList = fg.list(tRecord);
    const uint32_t tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                                         EcoBuiltin::Maybe, 0, {tInt});
    const uint32_t tShape = fg.custom("Main.Shape", {{"Circle", 0, {tFloat}}, {"Rect", 1, {tInt, tInt}}, {"Dot", 2, {}}});
    const uint32_t tFn = fg.function({tInt}, tInt);
    const uint32_t tRecFn = fg.record({{"f", tFn}, {"n", tInt}});
    const uint32_t tListInt = fg.list(tInt);
    // Optimised forms (step 7.2): an erased wrapper over Int and a tagged union with a bare and a boxed constructor.
    const uint32_t tUserId = fg.custom("Main.UserId", {{"UserId", 0, {tInt}}}, EcoTypeKind::Wrapper);
    const uint32_t tMsg = fg.custom("Main.Msg", {{"Click", 0, {}}, {"Named", 1, {tString}, true}, {"Moved", 2, {tInt, tInt}}},
                                    EcoTypeKind::Tagged);
    const uint32_t tOpt = fg.record({{"id", tUserId}, {"msg", tMsg}});
    const uint32_t tListOpt = fg.list(tOpt);
    fixture::ScopedGraph scope(fg.finish());
    Tree t;

    // A list of records: a view, written as the mapping says, equal to and hashing like its parsed text.
    const int n = 3000;
    size_t people = personList(t, n);
    size_t view = t.keepHP(json::fromTyped(tg::Slot{t.bits(people), 0, tList}));
    TEST_ASSERT(json::classify(t.bits(view)) == json::Kind::View);
    std::string want = "[";
    for (int i = 0; i < n; ++i)
        want += std::string(i ? "," : "") + "{\"age\":" + std::to_string(i) + ",\"name\":\"n" + std::to_string(i) + "\"}";
    want += "]";
    TEST_ASSERT(encode(t, view) == want);
    size_t parsed = parse(t, want);
    allocateGarbageInts(Allocator::instance(), 20000);
    TEST_ASSERT(eq(t, view, parsed) && eq(t, parsed, view));
    TEST_ASSERT(hashOf(t, view) == hashOf(t, parsed));

    // The Json.Auto decoder: the view of its own type at once; the parsed text through the tape and the builder.
    size_t dec = t.keepHP(alloc::custom1(json::kDecAuto, alloc::unboxedInt(tList), 1));
    HPtr same = Elm_Kernel_Json_run(t[dec], t[view]);
    TEST_ASSERT(isOk(same) && hpBits(static_cast<Custom*>(Ex::toPtr(same.toBits()))->values[0].p) == t.bits(people));
    HPtr built = Elm_Kernel_Json_run(t[dec], t[parsed]);
    TEST_ASSERT(isOk(built));
    size_t rebuilt = t.keepHP(static_cast<Custom*>(Ex::toPtr(built.toBits()))->values[0].p);
    TEST_ASSERT(alloc::boolValue(Elm_Kernel_Utils_equal(t[rebuilt], t[people]).toHPointer()));
    size_t s = str(t, want);
    HPtr fromText = Elm_Kernel_Json_runOnString(t[dec], t[s]);
    TEST_ASSERT(isOk(fromText));
    size_t fromTextV = t.keep(okPayload(fromText));
    TEST_ASSERT(alloc::boolValue(Elm_Kernel_Utils_equal(t[fromTextV], t[people]).toHPointer()));
    // Members out of field-name order and a repeated key take the slower lookup, with the same result.
    std::string shuffled = "[";
    for (int i = 0; i < n; ++i)
        shuffled += std::string(i ? "," : "") + "{\"name\":\"n" + std::to_string(i) + "\",\"age\":-1,\"age\":" + std::to_string(i) + "}";
    shuffled += "]";
    size_t sh = str(t, shuffled);
    size_t fromShuffled = t.keep(okPayload(Elm_Kernel_Json_runOnString(t[dec], t[sh])));
    TEST_ASSERT(alloc::boolValue(Elm_Kernel_Utils_equal(t[fromShuffled], t[people]).toHPointer()));

    // Handwritten decoders read a view one level at a time.
    size_t idx = t.keep(Elm_Kernel_Json_decodeIndex(2999, Elm_Kernel_Json_decodeField(t[str(t, "name")], Elm_Kernel_Json_decodeString())));
    HPtr nameOf = Elm_Kernel_Json_run(t[idx], t[view]);
    TEST_ASSERT(isOk(nameOf));
    TEST_ASSERT(utf8Of(hpBits(static_cast<Custom*>(Ex::toPtr(nameOf.toBits()))->values[0].p)) == "n2999");
    size_t listDec = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeValue()));
    TEST_ASSERT(isOk(Elm_Kernel_Json_run(t[listDec], t[view])));

    // Decoders read the view in place (step 7.3): each gives what it gives on the view's parsed text, failures
    // included (the Results are compared with ==, which compares the Values inside errors as JSON).
    auto sameOnBoth = [&](size_t decoder, size_t viewV, size_t parsedV) {
        HPtr a = Elm_Kernel_Json_run(t[decoder], t[viewV]);
        size_t ak = t.keep(a);
        HPtr b = Elm_Kernel_Json_run(t[decoder], t[parsedV]);
        size_t bk = t.keep(b);
        return alloc::boolValue(Elm_Kernel_Utils_equal(t[ak], t[bk]).toHPointer());
    };
    size_t nameF = str(t, "name"), ageF = str(t, "age"), noF = str(t, "nope");
    size_t dNames = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeField(t[nameF], Elm_Kernel_Json_decodeString())));
    size_t dAges = t.keep(Elm_Kernel_Json_decodeArray(Elm_Kernel_Json_decodeField(t[ageF], Elm_Kernel_Json_decodeInt())));
    size_t dKv = t.keep(Elm_Kernel_Json_decodeIndex(7, Elm_Kernel_Json_decodeKeyValuePairs(Elm_Kernel_Json_decodeValue())));
    size_t dMissing = t.keep(Elm_Kernel_Json_decodeIndex(5, Elm_Kernel_Json_decodeField(t[noF], Elm_Kernel_Json_decodeInt())));
    size_t dWrongType = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeField(t[nameF], Elm_Kernel_Json_decodeInt())));
    size_t dOutOfRange = t.keep(Elm_Kernel_Json_decodeIndex(n, Elm_Kernel_Json_decodeValue()));
    for (size_t d : {dNames, dAges, dKv, dMissing, dWrongType, dOutOfRange}) TEST_ASSERT(sameOnBoth(d, view, parsed));
    // A collecting callback between the reads of two fields of every row.
    size_t join = t.keep(eco_alloc_closure_fn(reinterpret_cast<void*>(&appendEvaluator), 2, 0));
    size_t dJoined = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_map2(
        t[join], Elm_Kernel_Json_decodeField(t[nameF], Elm_Kernel_Json_decodeString()),
        Elm_Kernel_Json_decodeField(t[nameF], Elm_Kernel_Json_decodeString()))));
    TEST_ASSERT(sameOnBoth(dJoined, view, parsed));
    // A long List Int view decoded element by element, with no Value per element.
    std::vector<i64> nums(100000);
    for (size_t i = 0; i < nums.size(); ++i) nums[i] = static_cast<i64>(i) * 3;
    size_t numList = t.keepHP(alloc::listFromInts(nums));
    size_t numView = t.keepHP(json::fromTyped(tg::Slot{t.bits(numList), 0, tListInt}));
    size_t numParsed = parse(t, encode(t, numView));
    size_t dInts = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeInt()));
    TEST_ASSERT(sameOnBoth(dInts, numView, numParsed));
    size_t ints = t.keep(okPayload(Elm_Kernel_Json_run(t[dInts], t[numView])));
    TEST_ASSERT(alloc::boolValue(Elm_Kernel_Utils_equal(t[ints], t[numList]).toHPointer()));

    // Optimised forms written and read back by Json.Auto: { id = UserId k, msg = Click | Named "k" | Moved k k }.
    {
        alloc::RootedSlots recs(32);
        for (int k = 0; k < 30; ++k) {
            HPointer msg;
            if (k % 3 == 0) {
                msg = hpFromBits(nullConsWordFor(0));
            } else if (k % 3 == 1) {
                msg = hpFromBits(hpBits(alloc::allocStringFromUTF8(std::to_string(k))) | (1ULL << 43));
            } else {
                msg = hpFromBits(hpBits(alloc::custom(2, {alloc::unboxedInt(k), alloc::unboxedInt(-k)}, 0x5)) | (2ULL << 43));
            }
            std::vector<Unboxable> fv(2);
            fv[0].i = k;  // the erased UserId: its Int, unboxed
            fv[1].p = msg;
            recs.push(alloc::record(fv, std::vector<u8>{1, 0}));
        }
        size_t opts = t.keepHP(alloc::listFromPointers(recs));
        size_t optView = t.keepHP(json::fromTyped(tg::Slot{t.bits(opts), 0, tListOpt}));
        const std::string optText = encode(t, optView);
        TEST_ASSERT(optText.rfind("[{\"id\":{\"tag\":\"UserId\",\"contents\":0},\"msg\":{\"tag\":\"Click\"}}", 0) == 0);
        size_t optDec = t.keepHP(alloc::custom1(json::kDecAuto, alloc::unboxedInt(tListOpt), 1));
        size_t optStr = str(t, optText);
        size_t back = t.keep(okPayload(Elm_Kernel_Json_runOnString(t[optDec], t[optStr])));
        TEST_ASSERT(alloc::boolValue(Elm_Kernel_Utils_equal(t[back], t[opts]).toHPointer()));
    }

    // Scalars are plain forms; customs, Maybe and the sentinel as the mapping says.
    size_t just = t.keepHP(alloc::justKind(alloc::unboxedInt(5), 1));
    TEST_ASSERT(encode(t, t.keepHP(json::fromTyped(tg::Slot{t.bits(just), 0, tMaybeInt}))) == "5");
    size_t nothingV = t.keepHP(json::fromTyped(tg::Slot{hpBits(alloc::nothing()), 0, tMaybeInt}));
    TEST_ASSERT(json::isNull(t.bits(nothingV)));
    size_t rect = t.keepHP(alloc::custom(1, {alloc::unboxedInt(3), alloc::unboxedInt(4)}, 0x5));
    size_t rectView = t.keepHP(json::fromTyped(tg::Slot{t.bits(rect), 0, tShape}));
    TEST_ASSERT(encode(t, rectView) == "{\"tag\":\"Rect\",\"contents\":[3,4]}");
    size_t rectParsed = parse(t, "{\"contents\":[3,4.0],\"tag\":\"Rect\"}");
    TEST_ASSERT(eq(t, rectView, rectParsed) && hashOf(t, rectView) == hashOf(t, rectParsed));
    size_t dot = t.keepHP(hpFromBits(nullConsWordFor(2)));
    TEST_ASSERT(encode(t, t.keepHP(json::fromTyped(tg::Slot{t.bits(dot), 0, tShape}))) == "{\"tag\":\"Dot\"}");
    size_t cF = str(t, "contents");
    size_t dContents = t.keep(Elm_Kernel_Json_decodeField(t[cF], Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeInt())));
    TEST_ASSERT(sameOnBoth(dContents, rectView, rectParsed));
    size_t tagF = str(t, "tag");
    size_t dTag = t.keep(Elm_Kernel_Json_decodeField(t[tagF], Elm_Kernel_Json_decodeString()));
    TEST_ASSERT(sameOnBoth(dTag, rectView, rectParsed));
    size_t expanded = t.keepHP(json::expandView(t.bits(rectView)));
    TEST_ASSERT(json::classify(t.bits(expanded)) == json::Kind::Object && eq(t, expanded, rectView));
    std::vector<Unboxable> rf(2);
    rf[0].p = hpFromBits(nullConsWordFor(0));  // stands for the function: never read
    rf[1].i = 1;
    size_t withFn = t.keepHP(alloc::record(rf, std::vector<u8>{0, 1}));
    TEST_ASSERT(encode(t, t.keepHP(json::fromTyped(tg::Slot{t.bits(withFn), 0, tRecFn}))) ==
                "{\"f\":{\"$eco\":\"Json.Auto cannot encode Int -> Int\"},\"n\":1}");
    size_t fnDec = t.keepHP(alloc::custom1(json::kDecAuto, alloc::unboxedInt(tRecFn), 1));
    TEST_ASSERT(!isOk(Elm_Kernel_Json_run(t[fnDec], t[parse(t, "{\"n\":1}")])));
}

// ---- J10: shapes, seeded keys and the field cache (step 7.1) ------------------------------------------

uint64_t keysWord(Tree& t, size_t obj) {
    const Custom* c = nullptr;
    TEST_ASSERT(json::classify(t.bits(obj), &c) == json::Kind::Object);
    return hpBits(c->values[0].p);
}

// The elements of the List `list` as UTF-8, in order.
std::vector<std::string> stringsOf(uint64_t list) {
    std::vector<std::string> out;
    for (alloc::ListCursor c(hpFromBits(list)); !c.done(); c.next()) out.push_back(utf8Of(hpBits(c.current().p)));
    return out;
}

void test_shapes_and_field_cache() {
    initAllocator(pressureHeapConfig());
    Tree t;
    // Shapes: one keys array per final key sequence.
    size_t rows = parse(t, "[{\"id\":1,\"name\":\"a\"},{\"id\":2,\"name\":\"b\"},{\"id\":3,\"name\":\"c\"}]");
    const Custom* arr = nullptr;
    json::classify(t.bits(rows), &arr);
    std::vector<size_t> objs;
    for (u32 i = 0; i < 3; ++i) objs.push_back(t.keep(HPtr::fromBits(json::arrayAt(arr, i))));
    TEST_ASSERT(keysWord(t, objs[0]) == keysWord(t, objs[1]) && keysWord(t, objs[1]) == keysWord(t, objs[2]));
    auto sharesWithin = [&](const std::string& a, const std::string& b) {
        size_t v = parse(t, "[" + a + "," + b + "]");
        const Custom* c = nullptr;
        json::classify(t.bits(v), &c);
        size_t x = t.keep(HPtr::fromBits(json::arrayAt(c, 0))), y = t.keep(HPtr::fromBits(json::arrayAt(c, 1)));
        return keysWord(t, x) == keysWord(t, y);
    };
    TEST_ASSERT(sharesWithin("{\"b\":1,\"0\":2}", "{\"0\":3,\"b\":4}"));  // same final order
    TEST_ASSERT(sharesWithin("{\"a\":1}", "{\"a\":1,\"a\":2}"));
    TEST_ASSERT(!sharesWithin("{\"a\":1,\"b\":2}", "{\"b\":1,\"a\":2}"));
    TEST_ASSERT(sharesWithin("{}", "{}"));
    // More distinct shapes than are recorded: still parsed and written exactly.
    std::string many = "[";
    for (int i = 0; i < 5000; ++i) many += std::string(i ? "," : "") + "{\"k" + std::to_string(i) + "\":" + std::to_string(i) + "}";
    many += "]";
    TEST_ASSERT(encode(t, parse(t, many)) == many);

    // Seeded keys: decodeString gives what decodeValue gives on the parsed text.
    std::string text = "[";
    std::vector<std::string> names;
    for (int i = 0; i < 2000; ++i) {
        names.push_back("n" + std::to_string(i));
        // Two alternating shapes: every lookup of the second misses the cache's entry for the first.
        if (i % 2) text += std::string(i ? "," : "") + "{\"name\":\"n" + std::to_string(i) + "\",\"id\":" + std::to_string(i) + "}";
        else text += std::string(i ? "," : "") + "{\"id\":" + std::to_string(i) + ",\"name\":\"n" + std::to_string(i) + "\"}";
    }
    text += "]";
    size_t nameKey = str(t, "name");
    size_t dec = t.keep(Elm_Kernel_Json_decodeList(Elm_Kernel_Json_decodeField(t[nameKey], Elm_Kernel_Json_decodeString())));
    size_t s = str(t, text);
    TEST_ASSERT(stringsOf(okPayload(Elm_Kernel_Json_runOnString(t[dec], t[s])).toBits()) == names);
    size_t parsed = parse(t, text);
    TEST_ASSERT(stringsOf(okPayload(Elm_Kernel_Json_run(t[dec], t[parsed])).toBits()) == names);
    // Encode-built objects: no shared keys, the search still answers.
    size_t f = t.keep(identityClosure());
    size_t built = t.keep(Elm_Kernel_Json_emptyArray());
    for (int i = 0; i < 50; ++i) {
        size_t o = t.keep(Elm_Kernel_Json_emptyObject());
        size_t v = str(t, names[static_cast<size_t>(i)]);
        o = t.keep(Elm_Kernel_Json_addField(t[nameKey], t[v], t[o]));
        o = t.keep(Elm_Kernel_Json_wrap(t[o]));
        built = t.keep(Elm_Kernel_Json_addEntry(t[f], t[o], t[built]));
    }
    built = t.keep(Elm_Kernel_Json_wrap(t[built]));
    std::vector<std::string> first50(names.begin(), names.begin() + 50);
    TEST_ASSERT(stringsOf(okPayload(Elm_Kernel_Json_run(t[dec], t[built])).toBits()) == first50);

    // 40 field decoders over one shape (more than the cache's 32 entries) joined by a collecting callback.
    const int nk = 40, nrows = 60;
    std::string wide = "[";
    for (int r = 0; r < nrows; ++r) {
        wide += r ? ",{" : "{";
        for (int k = 0; k < nk; ++k)
            wide += std::string(k ? "," : "") + "\"k" + std::to_string(k) + "\":\"" + std::to_string(r) + "_" + std::to_string(k) + ";\"";
        wide += "}";
    }
    wide += "]";
    size_t join = t.keep(eco_alloc_closure_fn(reinterpret_cast<void*>(&appendEvaluator), 2, 0));
    size_t k39 = str(t, "k39");
    size_t row = t.keep(Elm_Kernel_Json_decodeField(t[k39], Elm_Kernel_Json_decodeString()));
    for (int k = nk - 2; k >= 0; --k) {
        size_t kn = str(t, "k" + std::to_string(k));
        size_t fk = t.keep(Elm_Kernel_Json_decodeField(t[kn], Elm_Kernel_Json_decodeString()));
        row = t.keep(Elm_Kernel_Json_map2(t[join], t[fk], t[row]));
    }
    size_t wideDec = t.keep(Elm_Kernel_Json_decodeList(t[row]));
    size_t ws = str(t, wide);
    std::vector<std::string> want;
    for (int r = 0; r < nrows; ++r) {
        std::string w;
        for (int k = 0; k < nk; ++k) w += std::to_string(r) + "_" + std::to_string(k) + ";";
        want.push_back(w);
    }
    TEST_ASSERT(stringsOf(okPayload(Elm_Kernel_Json_runOnString(t[wideDec], t[ws])).toBits()) == want);
}

}  // namespace

void registerJsonKernelTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("JsonKernel J1 parse and write round trips", test_round_trips));
    suite.add(Testing::UnitTest("JsonKernel J2 parse errors", test_parse_errors));
    suite.add(Testing::UnitTest("JsonKernel J3 equality and hash", test_equality_and_hash));
    suite.add(Testing::UnitTest("JsonKernel J4 builders and wrap", test_builders_and_wrap));
    suite.add(Testing::UnitTest("JsonKernel J5 decoding", test_decoding));
    suite.add(Testing::UnitTest("JsonKernel J6 tape", test_tape));
    suite.add(Testing::UnitTest("JsonKernel J7 GC pressure", test_gc_pressure));
    suite.add(Testing::UnitTest("JsonKernel J8 JSONTestSuite corpus", test_json_test_suite));
    suite.add(Testing::UnitTest("JsonKernel J9 JSON views (Json.Auto) under GC pressure", test_json_views));
    suite.add(Testing::UnitTest("JsonKernel J10 shapes, seeded keys and the field cache", test_shapes_and_field_cache));
}
