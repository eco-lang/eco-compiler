// A snapshot is an Elm value kept outside the collected heap, laid out as the heap lays values out, and
// `snapshot::retain` and `snapshot::materialize` (SnapshotSpace.hpp) copy a value into one and back. Both handle each
// form of object by its layout, so a form copied wrongly gives a wrong value, or a pointer into the wrong space, and an
// ordinary build may not notice at the time. These tests are here to notice that.
//
// Most of the values are built in the heap with the runtime's own helpers. `Types` describes some of their types to the
// typed printer, in a type graph built by hand. `roundTrip` copies a value both ways and compares the result with the
// original by Elm's `==`. For the few values that have an expected text it also prints the snapshot, in place, and
// the copy.
//
// What the tests establish:
//
//   - `test_round_trip_forms`: these values come back equal: a record, a `Just`, a `Nothing`, custom values with and
//     without a field, a tuple, a list of 20,000 Ints, Strings (ASCII, non-ASCII, a slice, a rope and a large one),
//     small and large Bytes, a Dynamic and a JSON array. A constructor index in the root word survives both copies, and
//     a raw root gives a snapshot with no objects.
//   - `test_sharing`: a chain of 40 tuples, each holding the one before it twice, takes 41 objects in a snapshot, and
//     the two fields of the outermost tuple of the copy are one object.
//   - `test_materialize_under_collections`: a record and a list come back equal although minor collections run while
//     `materialize` is at work.
//   - `test_lifetimes`: 200 small snapshots add at most two chunks, the pieces in which snapshot space takes memory,
//     and the count of chunks stays within its bounds after they and a large snapshot are dropped.
//   - `test_refuses_functions`: `retain` declines a Dynamic that holds a closure, and its message says "function".
//
// Among what is not tested: lists of chunk views, which `alloc::listFromInts` makes only when `eco_g_list_chunks` is
// set, as nothing here does; large bodies of `SnapshotSpace::kOwnChunkMin` bytes or more, and external bodies; the
// refusal of a Task or a process; sharing below the top of the copy; running out of snapshot space; and two threads
// using one snapshot at the same time.

#include "SnapshotTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/DynamicHeap.hpp"
#include "../../runtime/src/allocator/ElmCoreContainers.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/JsonMapping.hpp"
#include "../../runtime/src/allocator/NurserySpace.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "TestHelpers.hpp"
#include "TypeGraphFixture.hpp"

#include <string>
#include <thread>
#include <vector>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

/// Returns the word `p` as the type that kernel functions take.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
/// Returns whether `a` and `b` are equal by Elm's `==`. Both must be current.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

/// Returns what the typed printer prints for the word `bits`, of a heap or a snapshot value, at the type `type` of the
/// registered graph. Each UTF-16 unit is cut down to a `char`, so only ASCII text comes out right. May collect.
std::string toStringTyped(uint64_t bits, uint32_t type) {
    HPointer s = eco_value_to_string_typed(HPtr::fromBits(bits), static_cast<int64_t>(type)).toHPointer();
    std::string out;
    if (isConstantBits(hpBits(s))) return out;
    void* obj = Allocator::instance().resolve(s);
    StringOps::forEachSegment(obj, [&](const u16* p, u32 n) {
        for (u32 i = 0; i < n; ++i) out.push_back(static_cast<char>(p[i]));
    });
    return out;
}

/// Returns a new String of the UTF-8 text `s`, which must not be null. The result is not rooted. May collect.
HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

/// The type graph of these tests, with the ids of its types.
///
/// `fg` owns the graph, so a `Types` must outlive the `ScopedGraph` that registers it.
struct Types {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tListInt, tRecord, tMaybeInt, tShape, tTupleIS, tValue, tPair;
    /// Adds the types. The graph is not laid out until the test calls `fg.finish()`, and a `ScopedGraph` then
    /// registers it. `tPair` is an id reserved for a type that is never described, and no test uses it.
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tString = fg.prim(EcoPrimKind::String);
        tListInt = fg.list(tInt);
        tRecord = fg.record({{"age", tInt}, {"name", tString}});
        tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                              EcoBuiltin::Maybe, 0, {tInt});
        tShape = fg.custom("Main.Shape", {{"Circle", 0, {tFloat}}, {"Square", 1, {}}});
        tTupleIS = fg.tuple({tInt, tString});
        tValue = fg.custom("Json.Encode.Value", {{"Value", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::JsonValue);
        tPair = fg.reserve();
    }
};

/// Copies `v` into a snapshot and back, drops the snapshot, and checks that the copy equals `v` by Elm's `==`. Returns
/// the copy, which is not rooted.
///
/// If `expect` is not null, also checks that the typed printer gives that text at the type `type`, both for the
/// snapshot and, once the snapshot is dropped, for the copy. `v` must be current. May collect.
HPointer roundTrip(HPointer v, uint32_t type, const char* expect = nullptr) {
    alloc::RootedSlots keep;
    keep.push(v);
    std::string err;
    snapshot::Snapshot* s = snapshot::retain(tg::Slot{hpBits(v), 0, type}, &err);
    TEST_ASSERT(s != nullptr);
    if (expect) {
        TEST_ASSERT(toStringTyped(s->root.bits, type) == expect);
    }
    tg::Slot m = snapshot::materialize(*s);
    keep.push(hpFromBits(m.bits));
    snapshot::unref(s);
    TEST_ASSERT(equal(keep[0], keep[1]));
    if (expect) {
        TEST_ASSERT(toStringTyped(hpBits(keep[1]), type) == expect);
    }
    return keep[1];
}

/// Checks `roundTrip` on one value after another, and then two roots by hand: a word with a constructor index, whose
/// index alone is checked, and a raw Int.
void test_round_trip_forms() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());

    std::vector<Unboxable> vals(2);
    vals[0].i = 42;
    vals[1].p = str("Ann");
    roundTrip(alloc::record(vals, std::vector<u8>{1, 0}), t.tRecord, "{ age = 42, name = \"Ann\" }");
    roundTrip(alloc::justKind(alloc::unboxedInt(5), 1), t.tMaybeInt, "Just 5");
    roundTrip(alloc::nothing(), t.tMaybeInt, "Nothing");
    roundTrip(alloc::custom1(0, Unboxable{.f = 1.5}, 2), t.tShape, "Circle 1.5");
    roundTrip(hpFromBits(nullConsWordFor(1)), t.tShape, "Square");
    roundTrip(alloc::tuple2(alloc::unboxedInt(7), Unboxable{.p = str("seven")}, 1), t.tTupleIS, "(7,\"seven\")");

    // A long list, of cells unless something has set `eco_g_list_chunks`.
    std::vector<i64> ints;
    for (i64 i = 0; i < 20000; ++i) ints.push_back(i * 3);
    roundTrip(alloc::listFromInts(ints), t.tListInt);

    // Strings. The slice is long enough not to be copied into a String of its own, and the large one has a header
    // object and a separate body.
    roundTrip(str("hello"), t.tString, "\"hello\"");
    roundTrip(alloc::allocString(std::u16string(u"é漢\U0001F642z")), t.tString);
    {
        alloc::RootedSlots s;
        s.push(alloc::allocString(std::u16string(400, u'q')));
        s.push(StringOps::slice(Allocator::instance().resolve(s[0]), 3, 300));
        roundTrip(s[1], t.tString);
        s.push(StringOps::appendRope(s[0], s[0]));
        roundTrip(s[2], t.tString);
    }
    {
        const size_t n = Allocator::instance().getLargeObjectThreshold();   // In units: twice the threshold in bytes.
        std::u16string big(n, u'x');
        for (size_t i = 0; i < n; i += 97) big[i] = u'é';
        HPointer large = alloc::allocString(big);
        TEST_ASSERT(getHeader(Allocator::instance().resolve(large))->tag == Tag_LargeStringHeader);
        roundTrip(large, t.tString);
    }
    {
        std::vector<u8> b(100);
        for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<u8>(i * 7);
        roundTrip(alloc::allocByteBuffer(b.data(), b.size()), tg::kNoType);
        std::vector<u8> big(Allocator::instance().getLargeObjectThreshold() * 3);
        for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<u8>(i * 13);
        HPointer large = alloc::allocByteBuffer(big.data(), big.size());
        TEST_ASSERT(getHeader(Allocator::instance().resolve(large))->tag == Tag_LargeByteHeader);
        roundTrip(large, tg::kNoType);
    }
    roundTrip(dyn::makeDynamic(t.tString, str("dyn")), tg::kNoType);
    {
        alloc::RootedSlots s;
        s.push(json::makeInt(3));
        s.push(str("x"));
        HPointer arr = json::buildArrayForm(s, 0, 2);
        roundTrip(arr, t.tValue);
    }
    // Bits 43-52 of the word below hold a constructor index, 1, and the bits above them are 0.
    {
        HPointer s = str("tagged");
        const uint64_t word = hpBits(s) | (1ULL << 43);
        snapshot::Snapshot* snap = snapshot::retain(tg::Slot{word, 0, tg::kNoType}, nullptr);
        TEST_ASSERT(snap && (snap->root.bits >> 43) == 1);
        tg::Slot m = snapshot::materialize(*snap);
        TEST_ASSERT((m.bits >> 43) == 1);
        snapshot::unref(snap);
    }
    snapshot::Snapshot* u = snapshot::retain(tg::Slot{static_cast<uint64_t>(-9), 1, t.tInt}, nullptr);
    TEST_ASSERT(u && u->objects.empty() && snapshot::materialize(*u).bits == static_cast<uint64_t>(-9));
    snapshot::unref(u);
}

/// Checks that shared objects are copied once. The value is a String inside 40 tuples, each holding the one before it
/// in both fields, so without sharing it would have more than 2^40 objects.
///
/// The snapshot must have 41 objects. Of the copy in the heap, only the outermost tuple is looked at: its two fields
/// must be the same word.
void test_sharing() {
    initAllocator();
    alloc::RootedSlots s;
    s.push(str("leaf"));
    for (int k = 0; k < 40; ++k) {
        HPointer p = alloc::tuple2(Unboxable{.p = s[0]}, Unboxable{.p = s[0]}, 0);
        s[0] = p;
    }
    snapshot::Snapshot* snap = snapshot::retain(tg::Slot{hpBits(s[0]), 0, tg::kNoType}, nullptr);
    TEST_ASSERT(snap && snap->objects.size() == 41);
    tg::Slot m = snapshot::materialize(*snap);
    snapshot::unref(snap);
    auto* t = static_cast<Tuple2*>(Allocator::instance().resolve(hpFromBits(m.bits)));
    TEST_ASSERT(hpBits(t->a.p) == hpBits(t->b.p));
}

/// Checks that `materialize` gives equal values when collections, which may move the copies it has made so far, run
/// between its allocations.
///
/// A hook asks for a minor collection before each object is copied. At least four must have run by the time both values
/// are copied. A major collection follows, and only then are the copies compared.
void test_materialize_under_collections() {
    Allocator& a = initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    alloc::RootedSlots keep;
    std::vector<i64> ints;
    for (i64 i = 0; i < 3000; ++i) ints.push_back(i);
    std::vector<Unboxable> vals(2);
    vals[0].i = 1;
    vals[1].p = str("rec");
    keep.push(alloc::record(vals, std::vector<u8>{1, 0}));
    keep.push(alloc::listFromInts(ints));
    snapshot::Snapshot* s1 = snapshot::retain(tg::Slot{hpBits(keep[0]), 0, t.tRecord}, nullptr);
    snapshot::Snapshot* s2 = snapshot::retain(tg::Slot{hpBits(keep[1]), 0, t.tListInt}, nullptr);

    NurserySpace* nursery = AllocatorTestAccess::getNursery(a);
    const uint64_t seq0 = nursery->minorSeq();
    snapshot::setMaterializeHookForTest([](void* n) { static_cast<NurserySpace*>(n)->requestMinor(); }, nursery);
    keep.push(hpFromBits(snapshot::materialize(*s1).bits));
    keep.push(hpFromBits(snapshot::materialize(*s2).bits));
    snapshot::setMaterializeHookForTest(nullptr, nullptr);
    TEST_ASSERT(nursery->minorSeq() > seq0 + 3);
    a.majorGC();
    TEST_ASSERT(equal(keep[0], keep[2]));
    TEST_ASSERT(equal(keep[1], keep[3]));
    TEST_ASSERT(toStringTyped(hpBits(keep[2]), t.tRecord) == "{ age = 1, name = \"rec\" }");
    snapshot::unref(s1);
    snapshot::unref(s2);
}

/// Checks the number of live chunks while 200 small snapshots exist, while a large one does, and after all are dropped.
/// Half of the small ones are dropped on another thread, which ends before the rest are dropped here.
///
/// The space keeps a reference of its own on the chunk that small snapshots share, so the count does not show whether
/// each small snapshot was freed. The last bound allows for that chunk even if it was counted at the start, and then a
/// chunk that the large snapshot failed to give back would go unnoticed too.
void test_lifetimes() {
    initAllocator();
    SnapshotSpace& space = SnapshotSpace::instance();
    const size_t chunks0 = space.liveChunks();
    std::vector<snapshot::Snapshot*> small;
    for (int i = 0; i < 200; ++i) {
        HPointer v = str("small value");
        small.push_back(snapshot::retain(tg::Slot{hpBits(v), 0, tg::kNoType}, nullptr));
    }
    TEST_ASSERT(space.liveChunks() <= chunks0 + 2);
    std::thread th([&] {
        for (size_t i = 1; i < small.size(); i += 2) snapshot::unref(small[i]);
    });
    th.join();
    for (size_t i = 0; i < small.size(); i += 2) snapshot::unref(small[i]);
    // Too large for a shared chunk, so it takes one of its own.
    std::vector<i64> ints(50000, 7);
    HPointer list = alloc::listFromInts(ints);
    snapshot::Snapshot* big = snapshot::retain(tg::Slot{hpBits(list), 0, tg::kNoType}, nullptr);
    TEST_ASSERT(big != nullptr);
    snapshot::ref(big);
    snapshot::unref(big);
    TEST_ASSERT(space.liveChunks() >= chunks0 + 1);
    snapshot::unref(big);
    // One more than at the start, for the shared chunk that the space may still hold.
    TEST_ASSERT(space.liveChunks() <= chunks0 + 1);
}

/// Checks that `retain` returns null for a Dynamic whose payload is a closure in the heap, with a message that contains
/// "function".
void test_refuses_functions() {
    initAllocator();
    Types t;
    ScopedGraph scope(t.fg.finish());
    void* mem = Allocator::instance().allocate(sizeof(Closure) + sizeof(Unboxable), Tag_Closure);
    auto* cl = static_cast<Closure*>(mem);
    cl->n_values = 0;
    cl->max_values = 1;
    cl->evaluator = nullptr;
    HPointer fn = Allocator::instance().wrap(mem);
    HPointer d = dyn::makeDynamic(t.tInt, fn);
    std::string err;
    TEST_ASSERT(snapshot::retain(tg::Slot{hpBits(d), 0, tg::kNoType}, &err) == nullptr);
    TEST_ASSERT(err.find("function") != std::string::npos);
}

}  // namespace

void registerSnapshotTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("Snapshot: retain and materialize keep every form, read through the type graph",
                                test_round_trip_forms));
    suite.add(Testing::TestCase("Snapshot: a DAG stays a DAG of linear size both ways", test_sharing));
    suite.add(Testing::TestCase("Snapshot: materialize survives collections between its allocations",
                                test_materialize_under_collections));
    suite.add(Testing::TestCase("Snapshot: memory comes back, freed out of order and on other threads",
                                test_lifetimes));
    suite.add(Testing::TestCase("Snapshot: a value holding a function is refused", test_refuses_functions));
}
