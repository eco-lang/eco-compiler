/**
 * Tests for the host's value builder (eco_embed.h "Building", runtime embed/EcoBuilder.cpp and the snapshot store;
 * plans/native-port-values.md step 3).
 *
 * Values are built through the C API into owned values (snapshots), read back with the cursor, copied into the heap
 * with `materialize`, and compared with the same values built in the heap in compiled code's forms.
 */

#include "EcoBuilderTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/embed/EcoValue.hpp"
#include "../../runtime/include/eco/eco_embed.h"
#include "../../elm-kernel-cpp/src/KernelExports.h"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"

#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }
HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

std::string utf8(const eco_value* v) {
    std::vector<char> buf(eco_value_string_utf8(v, nullptr, 0) + 1);
    eco_value_string_utf8(v, buf.data(), buf.size());
    return std::string(buf.data());
}

struct Types {
    FixtureGraph fg;
    uint32_t tInt, tString, tBool, tFloat, tUnit, tListInt, tRecord, tMaybeInt, tTree, tColour, tDictIntInt, tValue,
        tBytes, tDyn, tNever, tPair, tRecBytes;
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tString = fg.prim(EcoPrimKind::String);
        tBool = fg.prim(EcoPrimKind::Bool);
        tFloat = fg.prim(EcoPrimKind::Float);
        tUnit = fg.prim(EcoPrimKind::Unit);
        tListInt = fg.list(tInt);
        tRecord = fg.record({{"age", tInt}, {"name", tString}, {"ok", tBool}});
        tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                              EcoBuiltin::Maybe, 0, {tInt});
        tTree = fg.reserve();
        fg.customAt(tTree, "Main.Tree", {{"Leaf", 0, {}}, {"Node", 1, {tTree, tInt, tTree}}});
        tColour = fg.custom("Dict.NColor", {{"Red", 0, {}}, {"Black", 1, {}}});
        tDictIntInt = fg.reserve();
        fg.customAt(tDictIntInt, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tInt, tDictIntInt, tDictIntInt}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tInt});
        tValue = fg.custom("Json.Encode.Value", {{"Value", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::JsonValue);
        tBytes = fg.custom("Bytes.Bytes", {}, EcoTypeKind::Custom, EcoBuiltin::Bytes);
        tDyn = fg.custom("Dynamic.Dynamic", {{"Dynamic", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::Dynamic);
        tNever = fg.custom("Basics.Never", {});
        tPair = fg.tuple({tRecord, tRecord});
        tRecBytes = fg.record({{"data", tBytes}, {"name", tString}});
    }
};

tg::Slot materialized(eco_owned_value* o) {
    return snapshot::materialize(*reinterpret_cast<snapshot::Snapshot*>(o));
}

void test_records_and_comparison() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    eco_builder* b = eco_builder_new(t.tRecord);
    TEST_ASSERT(eco_begin_record(b) == 0);
    TEST_ASSERT(eco_field(b, "name") == 0 && eco_put_string_utf8(b, "Ann \xF0\x9F\x99\x82", 8) == 0);
    TEST_ASSERT(eco_field(b, "ok") == 0 && eco_put_bool(b, 1) == 0);
    TEST_ASSERT(eco_field(b, "age") == 0 && eco_put_int(b, 42) == 0);
    TEST_ASSERT(eco_end(b) == 0);
    eco_owned_value* o = eco_builder_finish(b);
    TEST_ASSERT(o != nullptr);
    eco_value root, f;
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_field(&root, "age", &f) == 0 && eco_value_int(&f) == 42);
    TEST_ASSERT(eco_value_field(&root, "name", &f) == 0 && utf8(&f) == "Ann \xF0\x9F\x99\x82");
    alloc::RootedSlots keep;
    keep.push(hpFromBits(materialized(o).bits));
    std::vector<Unboxable> vals(3);
    vals[0].i = 42;
    vals[1].p = str("Ann \xF0\x9F\x99\x82");
    vals[2].p = alloc::elmTrue();
    keep.push(alloc::record(vals, std::vector<u8>{1, 0, 0}));
    TEST_ASSERT(equal(keep[0], keep[1]));
    eco_value_unref(o);
}

void test_long_and_deep() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    // A list of a million Ints.
    eco_builder* b = eco_builder_new(t.tListInt);
    TEST_ASSERT(eco_begin_list(b) == 0);
    for (int64_t i = 0; i < 1000000; ++i) TEST_ASSERT(eco_put_int(b, i) == 0);
    TEST_ASSERT(eco_end(b) == 0);
    eco_owned_value* o = eco_builder_finish(b);
    TEST_ASSERT(o != nullptr);
    eco_value root;
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_count(&root) == 1000000);
    tg::Slot m = materialized(o);
    TEST_ASSERT(m.kind == 0);
    eco_value_unref(o);
    // A tree ten thousand nodes deep down its left spine: Node (Node (... Leaf ...) 2 Leaf) 1 Leaf.
    const int depth = 10000;
    b = eco_builder_new(t.tTree);
    for (int i = 0; i < depth; ++i) TEST_ASSERT(eco_begin_ctor(b, "Node") == 0);
    TEST_ASSERT(eco_put_ctor(b, "Leaf") == 0);
    for (int i = depth; i > 0; --i) {
        TEST_ASSERT(eco_put_int(b, i) == 0);
        TEST_ASSERT(eco_put_ctor(b, "Leaf") == 0);
        TEST_ASSERT(eco_end(b) == 0);
    }
    o = eco_builder_finish(b);
    TEST_ASSERT(o != nullptr);
    eco_value_root(o, &root);
    eco_value cur = root, left;
    int seen = 0;
    while (std::string(eco_value_ctor_name(&cur)) == "Node") {
        eco_value n;
        TEST_ASSERT(eco_value_at(&cur, 1, &n) == 0 && eco_value_int(&n) == seen + 1);
        TEST_ASSERT(eco_value_at(&cur, 0, &left) == 0);
        cur = left;
        ++seen;
    }
    TEST_ASSERT(seen == depth);
    materialized(o);
    eco_value_unref(o);
}

void test_dicts_maybe_dynamic_json() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    // Unsorted keys, one given twice: the last value wins, and the entries come out in key order.
    eco_builder* b = eco_builder_new(t.tDictIntInt);
    TEST_ASSERT(eco_begin_dict(b) == 0);
    const int64_t kv[][2] = {{5, 50}, {1, 10}, {3, 30}, {1, 11}};
    for (auto& e : kv) TEST_ASSERT(eco_put_int(b, e[0]) == 0 && eco_put_int(b, e[1]) == 0);
    TEST_ASSERT(eco_end(b) == 0);
    eco_owned_value* o = eco_builder_finish(b);
    eco_value root, k, v;
    eco_value_root(o, &root);
    eco_iter* it = eco_iter_new(&root);
    std::vector<std::pair<int64_t, int64_t>> got;
    while (eco_iter_next(it, &k, &v) == 1) got.emplace_back(eco_value_int(&k), eco_value_int(&v));
    eco_iter_free(it);
    TEST_ASSERT((got == std::vector<std::pair<int64_t, int64_t>>{{1, 11}, {3, 30}, {5, 50}}));
    eco_value_unref(o);

    b = eco_builder_new(t.tMaybeInt);
    TEST_ASSERT(eco_begin_just(b) == 0 && eco_put_int(b, 7) == 0 && eco_end(b) == 0);
    o = eco_builder_finish(b);
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_just(&root, &v) == 0 && eco_value_int(&v) == 7);
    eco_value_unref(o);

    b = eco_builder_new(t.tDyn);
    TEST_ASSERT(eco_begin_dynamic(b, t.tString) == 0 && eco_put_string_utf8(b, "dyn", 3) == 0 && eco_end(b) == 0);
    o = eco_builder_finish(b);
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_dynamic(&root, &v) == 0 && eco_value_type(&v) == t.tString && utf8(&v) == "dyn");
    eco_value_unref(o);

    // A JSON object with a key given twice and array-index keys, which JavaScript puts first, ascending.
    b = eco_builder_new(t.tValue);
    TEST_ASSERT(eco_json_begin_object(b) == 0);
    TEST_ASSERT(eco_json_key_utf8(b, "b", 1) == 0 && eco_json_int(b, 1) == 0);
    TEST_ASSERT(eco_json_key_utf8(b, "1", 1) == 0 && eco_json_bool(b, 1) == 0);
    TEST_ASSERT(eco_json_key_utf8(b, "a", 1) == 0 && eco_json_begin_array(b) == 0 && eco_json_null(b) == 0 &&
                eco_json_float(b, 2.5) == 0 && eco_json_string_utf8(b, "s", 1) == 0 && eco_end(b) == 0);
    TEST_ASSERT(eco_json_key_utf8(b, "b", 1) == 0 && eco_json_int(b, 2) == 0);
    TEST_ASSERT(eco_json_key_utf8(b, "0", 1) == 0 && eco_put_string_utf8(b, "zero", 4) == 0);
    TEST_ASSERT(eco_end(b) == 0);
    o = eco_builder_finish(b);
    TEST_ASSERT(o != nullptr);
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_json_kind(&root) == ECO_JSON_OBJECT);
    it = eco_iter_new(&root);
    std::string keys;
    while (eco_iter_next(it, &k, &v) == 1) keys += utf8(&k) + ",";
    eco_iter_free(it);
    TEST_ASSERT(keys == "0,1,b,a,");
    TEST_ASSERT(eco_value_field(&root, "b", &v) == 0 && eco_value_int(&v) == 2);
    TEST_ASSERT(eco_value_field(&root, "a", &v) == 0 && eco_value_count(&v) == 3);
    eco_value e;
    TEST_ASSERT(eco_value_at(&v, 0, &e) == 0 && eco_value_json_kind(&e) == ECO_JSON_NULL);
    eco_value_unref(o);
}

void test_refusals() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    eco_builder* b = eco_builder_new(t.tRecord);
    TEST_ASSERT(eco_begin_record(b) == 0 && eco_field(b, "age") == 0);
    TEST_ASSERT(eco_put_string_utf8(b, "x", 1) == ECO_BUILD_TYPE);
    TEST_ASSERT(std::string(eco_builder_error(b)).find("_.age") != std::string::npos);
    // Spent: every later call fails the same way.
    TEST_ASSERT(eco_put_int(b, 1) == ECO_BUILD_TYPE && eco_builder_status(b) == ECO_BUILD_TYPE);
    TEST_ASSERT(eco_builder_finish(b) == nullptr && eco_last_build_status() == ECO_BUILD_TYPE);

    b = eco_builder_new(t.tRecord);
    TEST_ASSERT(eco_begin_record(b) == 0 && eco_field(b, "age") == 0 && eco_put_int(b, 1) == 0);
    TEST_ASSERT(eco_end(b) == ECO_BUILD_INCOMPLETE);
    eco_builder_free(b);

    // A type with no constructors cannot be built; nor can a nullary constructor be begun.
    b = eco_builder_new(t.tNever);
    TEST_ASSERT(eco_put_ctor(b, "Anything") == ECO_BUILD_TYPE);
    eco_builder_free(b);
    b = eco_builder_new(t.tTree);
    TEST_ASSERT(eco_begin_ctor(b, "Leaf") == ECO_BUILD_TYPE);
    eco_builder_free(b);
    // JSON calls outside a Json.Value position.
    b = eco_builder_new(t.tInt);
    TEST_ASSERT(eco_json_int(b, 1) == ECO_BUILD_TYPE);
    eco_builder_free(b);
}

void test_bytes() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    auto build = [&](size_t cap, size_t ret, int* rc) {
        eco_builder* b = eco_builder_new(t.tRecBytes);
        eco_begin_record(b);
        eco_field(b, "name");
        eco_put_string_utf8(b, "n", 1);
        eco_field(b, "data");
        struct C {
            size_t ret;
        } c{ret};
        *rc = eco_put_bytes_fill(
            b, cap,
            [](uint8_t* out, size_t capacity, void* u) -> size_t {
                for (size_t i = 0; i < capacity; ++i) out[i] = static_cast<uint8_t>(i);
                return static_cast<C*>(u)->ret;
            },
            &c);
        if (*rc != 0) {
            eco_builder_free(b);
            return static_cast<eco_owned_value*>(nullptr);
        }
        eco_end(b);
        return eco_builder_finish(b);
    };
    int rc;
    eco_owned_value* o = build(1000, 600, &rc);
    TEST_ASSERT(o && rc == 0);
    eco_value root, d;
    eco_value_root(o, &root);
    TEST_ASSERT(eco_value_field(&root, "data", &d) == 0);
    const uint8_t* p;
    size_t n;
    eco_value_bytes(&d, &p, &n);
    TEST_ASSERT(n == 600 && p[599] == static_cast<uint8_t>(599));
    eco_value_unref(o);
    TEST_ASSERT(build(10, ECO_FILL_CANCEL, &rc) == nullptr && rc == ECO_BUILD_CANCELLED);
    TEST_ASSERT(build(10, 11, &rc) == nullptr && rc == ECO_BUILD_OVERRUN);
    // A large one (split header and body) survives materialize.
    const size_t big = Allocator::instance().getLargeObjectThreshold() * 2;
    o = build(big, big, &rc);
    TEST_ASSERT(o && rc == 0);
    tg::Slot m = materialized(o);
    TEST_ASSERT(m.kind == 0);
    eco_value_unref(o);
}

void test_other_thread_and_sharing() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    eco_owned_value* fromThread = nullptr;
    std::thread th([&] {
        eco_builder* b = eco_builder_new(t.tRecord);
        eco_begin_record(b);
        eco_field(b, "age");
        eco_put_int(b, 9);
        eco_field(b, "name");
        eco_put_string_utf8(b, "thread", 6);
        eco_field(b, "ok");
        eco_put_bool(b, 0);
        eco_end(b);
        fromThread = eco_builder_finish(b);
    });
    th.join();
    TEST_ASSERT(fromThread != nullptr);
    // (r, r) from the same owned value twice: one copy, shared.
    eco_value r;
    eco_value_root(fromThread, &r);
    eco_builder* b = eco_builder_new(t.tPair);
    TEST_ASSERT(eco_begin_tuple(b) == 0 && eco_put_value(b, &r) == 0 && eco_put_value(b, &r) == 0 && eco_end(b) == 0);
    eco_owned_value* pair = eco_builder_finish(b);
    TEST_ASSERT(pair != nullptr);
    alloc::RootedSlots keep;
    keep.push(hpFromBits(materialized(pair).bits));
    auto* tup = static_cast<Tuple2*>(Allocator::instance().resolve(keep[0]));
    TEST_ASSERT(hpBits(tup->a.p) == hpBits(tup->b.p));
    std::vector<Unboxable> vals(3);
    vals[0].i = 9;
    vals[1].p = str("thread");
    vals[2].p = alloc::elmFalse();
    keep.push(alloc::record(vals, std::vector<u8>{1, 0, 0}));
    tup = static_cast<Tuple2*>(Allocator::instance().resolve(keep[0]));
    TEST_ASSERT(equal(tup->a.p, keep[1]));
    // A value of the wrong type is refused.
    b = eco_builder_new(t.tListInt);
    TEST_ASSERT(eco_begin_list(b) == 0 && eco_put_value(b, &r) == ECO_BUILD_TYPE);
    eco_builder_free(b);
    eco_value_unref(pair);
    eco_value_unref(fromThread);
}

}  // namespace

void registerEcoBuilderTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoBuilder: a record built by parts equals the heap's", test_records_and_comparison));
    suite.add(Testing::TestCase("EcoBuilder: a million-element list and a ten-thousand-deep tree", test_long_and_deep));
    suite.add(Testing::TestCase("EcoBuilder: Dict order and last-wins, Maybe, Dynamic, JSON objects",
                                test_dicts_maybe_dynamic_json));
    suite.add(Testing::TestCase("EcoBuilder: refusals carry a path and spend the builder", test_refusals));
    suite.add(Testing::TestCase("EcoBuilder: Bytes fills, short, cancelled, overrun and large", test_bytes));
    suite.add(Testing::TestCase("EcoBuilder: built on another thread; put_value shares", test_other_thread_and_sharing));
}
