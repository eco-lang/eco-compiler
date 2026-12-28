// A host process that embeds an Elm program makes values for it through the builder functions of eco_embed.h: it gives
// the parts of a value one at a time, and each part is checked against the program's description of its types, the type
// graph. These tests exist because a fault there would hand the program a value that is wrong or badly formed, or
// would let a host's mistake pass.
//
// Every builder here is a snapshot builder. It writes an *owned value*, which lies outside the Elm heap, belongs to the
// host until `eco_value_unref`, and is read with an `eco_value` cursor. `snapshot::materialize` copies an owned value
// into the heap.
//
// There is no compiled program, so each test registers the hand-made type graph of `Types` for its own length. Each
// also starts with an empty heap.
//
// What the tests establish:
//
//   - A record given its fields out of order reads back as given, and its copy in the heap equals a record made there.
//   - A list of a million Ints has that count, and the Int in every node of a tree 10,000 deep reads back.
//   - A Dict is in key order and keeps the last value of a repeated key. A Just and a Dynamic read back. A JSON object
//     has its keys in JavaScript's order, and a repeated key has its last value.
//   - A type that the compiler stores as its one field is built by its constructor's name, by that constructor's index,
//     or by the field alone, also one inside another. All three give the same value.
//   - Several mistakes are refused with the right code: a part of the wrong type, a missing record field, a constructor
//     of a type that has none, beginning a constructor that takes no arguments, and a JSON part for an Int.
//   - Bytes written by a host function may be shorter than the capacity. Cancelling, and claiming more than the
//     capacity, are refused.
//   - A value can be built on a thread other than the one that runs Elm code, and an owned value put twice into another
//     is one shared object in the heap.
//
// Among what is not tested:
//
//   - the contents of the list, the tree and the large Bytes after `materialize`;
//   - `materialize` of a Dict, a Maybe, a Dynamic, a JSON value or a small Bytes;
//   - Array, Set, Char, Float and unit parts, and a `Nothing`;
//   - text and Bytes in memory lent by the host;
//   - direct builders, which write into the heap, and sending a built value to a port.

#include "EcoBuilderTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/embed/EcoValue.hpp"
#include "../../runtime/include/eco/eco_embed.h"
#include "../../elm-kernel/src/KernelExports.h"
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

/// Returns `p` in the form in which kernel functions take a heap word.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
/// Returns whether the heap values `a` and `b` are equal as Elm's `==` has it.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }
/// Returns a new String in the heap with the text `s`, which is UTF-8. May collect, and the result is not rooted.
HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

/// Returns the text of the String or JSON string at `v` as UTF-8, cut at its first NUL character. Returns an empty text
/// if `v` cannot be read as a string.
std::string utf8(const eco_value* v) {
    std::vector<char> buf(eco_value_string_utf8(v, nullptr, 0) + 1);
    eco_value_string_utf8(v, buf.data(), buf.size());
    return std::string(buf.data());
}

/// The type graph that the tests build values for, with the id of each type in it.
///
/// `fg` holds the graph's arrays. `fg.finish()`, which must be called once, returns a pointer into it, so a `Types`
/// must outlive the `ScopedGraph` that registers that graph.
struct Types {
    FixtureGraph fg;
    uint32_t tInt, tString, tBool, tFloat, tUnit, tListInt, tRecord, tMaybeInt, tTree, tColour, tDictIntInt, tValue,
        tBytes, tDyn, tNever, tPair, tRecBytes, tAge, tOuter, tHeld;
    /// Describes the types to `fg`. The graph is not complete until `fg.finish()`.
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
        tAge = fg.custom("Main.Age", {{"Age", 0, {tInt}}}, EcoTypeKind::Wrapper);
        tOuter = fg.custom("Main.Outer", {{"Outer", 0, {tAge}}}, EcoTypeKind::Wrapper);
        tHeld = fg.record({{"age", tOuter}, {"name", tString}});
    }
};

/// Copies the owned value `o`, which must not be null, into the heap, and returns the copy. May collect, and the result
/// is not rooted. `o` keeps its references.
tg::Slot materialized(eco_owned_value* o) {
    return snapshot::materialize(*reinterpret_cast<snapshot::Snapshot*>(o));
}

/// Builds a record of an Int, a String with a character outside the Basic Multilingual Plane, and a Bool, giving the
/// fields in another order than the type's. Checks the Int and the String with the cursor, and that the copy in the
/// heap equals a record made there with the same three values.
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

/// Builds two large values.
///
/// Checks the count of a list of a million Ints, but no element. Its copy in the heap is checked only to be a heap
/// word, meaning a reference or a constant and not a raw number.
///
/// The tree is `Node (Node (... Leaf ...) 2 Leaf) 1 Leaf`, 10,000 nodes deep down its left side. Checks the depth and
/// the Int of every node. The tree is then copied into the heap, and nothing about the copy is checked.
void test_long_and_deep() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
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

/// Builds a Dict, a Maybe, a Dynamic and a JSON object, and reads each with the cursor only.
///
/// The Dict's keys are given unsorted, one of them twice. Checks that its entries come in key order and that the
/// repeated key has its last value. Checks the payload of a `Just`, and the type and the text of a String in a Dynamic.
///
/// The JSON object is given the keys `b`, `1`, `a`, `b`, `0`. Checks that they come as `0`, `1`, `b`, `a`: the array
/// indexes first, ascending, and then the others in the order in which each was first given. Checks that `b` has its
/// last value and that the array at `a` has three elements, the first of them null. The other JSON values are not read.
void test_dicts_maybe_dynamic_json() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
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

/// Builds `{ age = Outer (Age 7), name = "n" }`, where `Outer` and `Age` are stored as their one field, in three ways:
/// with the names of the constructors, with their indexes, and with the Int alone. Checks that each gives the same
/// value. A constructor that neither type has is refused, and so is a second one by index.
void test_erased_constructors() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    for (int way = 0; way < 3; ++way) {
        eco_builder* b = eco_builder_new(t.tHeld);
        TEST_ASSERT(eco_begin_record(b) == 0 && eco_field(b, "age") == 0);
        if (way == 0) TEST_ASSERT(eco_begin_ctor(b, "Outer") == 0 && eco_begin_ctor(b, "Age") == 0);
        if (way == 1) TEST_ASSERT(eco_begin_ctor_index(b, 0) == 0 && eco_begin_ctor_index(b, 0) == 0);
        TEST_ASSERT(eco_put_int(b, 7) == 0);
        if (way < 2) TEST_ASSERT(eco_end(b) == 0 && eco_end(b) == 0);
        TEST_ASSERT(eco_field(b, "name") == 0 && eco_put_string_utf8(b, "n", 1) == 0 && eco_end(b) == 0);
        eco_owned_value* o = eco_builder_finish(b);
        TEST_ASSERT(o != nullptr);
        eco_value root, outer, age, n;
        eco_value_root(o, &root);
        TEST_ASSERT(eco_value_field(&root, "age", &outer) == 0 && std::string(eco_value_ctor_name(&outer)) == "Outer");
        TEST_ASSERT(eco_value_at(&outer, 0, &age) == 0 && std::string(eco_value_ctor_name(&age)) == "Age");
        TEST_ASSERT(eco_value_at(&age, 0, &n) == 0 && eco_value_int(&n) == 7);
        eco_value_unref(o);
    }
    eco_builder* b = eco_builder_new(t.tAge);
    TEST_ASSERT(eco_begin_ctor(b, "Years") == ECO_BUILD_TYPE);
    eco_builder_free(b);
    b = eco_builder_new(t.tAge);
    TEST_ASSERT(eco_begin_ctor_index(b, 1) == ECO_BUILD_TYPE);
    eco_builder_free(b);
}

/// Makes five mistakes, each with a builder of its own, and checks the code that each gets.
///
/// A String for the Int field `age` gives `ECO_BUILD_TYPE`, and the error text names the place, `_.age`. That builder
/// is spent: an Int, which would have been right, fails with the same code, and finishing it gives null and leaves the
/// code in `eco_last_build_status`. The other four are not used again after their mistake: ending a record that lacks
/// two fields (`ECO_BUILD_INCOMPLETE`), naming a constructor of a type that has none, beginning `Leaf`, which takes no
/// arguments, and giving a JSON number where an Int is expected (`ECO_BUILD_TYPE` for these three).
void test_refusals() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    eco_builder* b = eco_builder_new(t.tRecord);
    TEST_ASSERT(eco_begin_record(b) == 0 && eco_field(b, "age") == 0);
    TEST_ASSERT(eco_put_string_utf8(b, "x", 1) == ECO_BUILD_TYPE);
    TEST_ASSERT(std::string(eco_builder_error(b)).find("_.age") != std::string::npos);
    TEST_ASSERT(eco_put_int(b, 1) == ECO_BUILD_TYPE && eco_builder_status(b) == ECO_BUILD_TYPE);
    TEST_ASSERT(eco_builder_finish(b) == nullptr && eco_last_build_status() == ECO_BUILD_TYPE);

    b = eco_builder_new(t.tRecord);
    TEST_ASSERT(eco_begin_record(b) == 0 && eco_field(b, "age") == 0 && eco_put_int(b, 1) == 0);
    TEST_ASSERT(eco_end(b) == ECO_BUILD_INCOMPLETE);
    eco_builder_free(b);

    b = eco_builder_new(t.tNever);
    TEST_ASSERT(eco_put_ctor(b, "Anything") == ECO_BUILD_TYPE);
    eco_builder_free(b);
    b = eco_builder_new(t.tTree);
    TEST_ASSERT(eco_begin_ctor(b, "Leaf") == ECO_BUILD_TYPE);
    eco_builder_free(b);
    b = eco_builder_new(t.tInt);
    TEST_ASSERT(eco_json_int(b, 1) == ECO_BUILD_TYPE);
    eco_builder_free(b);
}

/// Builds records with a Bytes field that a host function writes.
///
/// A function that returns 600 of a capacity of 1000 gives 600 bytes, of which the last is checked. One that cancels
/// gives `ECO_BUILD_CANCELLED`, and one that returns 11 of a capacity of 10 gives `ECO_BUILD_OVERRUN`.
///
/// The last value is twice the size from which the heap stores the contents of a Bytes apart from its header. It is
/// copied into the heap, and the copy is checked only to be a heap word. It is not large enough to have a chunk of
/// snapshot memory of its own, so the case where the heap shares such a chunk is not reached.
void test_bytes() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    // Builds the record with a function that writes all `cap` bytes and returns `ret`, whatever that is. Sets `*rc` to
    // the code of the Bytes part. Returns null if that or the finish failed, and otherwise the value, for the caller
    // to unref.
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
    const size_t big = Allocator::instance().getLargeObjectThreshold() * 2;
    o = build(big, big, &rc);
    TEST_ASSERT(o && rc == 0);
    tg::Slot m = materialized(o);
    TEST_ASSERT(m.kind == 0);
    eco_value_unref(o);
}

/// Builds a record on another thread, which has no Elm heap, and then a pair that holds that record twice.
///
/// Checks that both halves of the pair's copy in the heap are the same object, and that it equals a record made there
/// with the values the thread gave. Checks that the record is refused, with `ECO_BUILD_TYPE`, as an element of a list
/// of Ints.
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
    // Making the String and the record may have moved the pair.
    tup = static_cast<Tuple2*>(Allocator::instance().resolve(keep[0]));
    TEST_ASSERT(equal(tup->a.p, keep[1]));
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
    suite.add(Testing::TestCase("EcoBuilder: the constructor of an erased type, by name, by index and left out",
                                test_erased_constructors));
    suite.add(Testing::TestCase("EcoBuilder: refusals carry a path and spend the builder", test_refusals));
    suite.add(Testing::TestCase("EcoBuilder: Bytes fills, short, cancelled, overrun and large", test_bytes));
    suite.add(Testing::TestCase("EcoBuilder: built on another thread; put_value shares", test_other_thread_and_sharing));
}
