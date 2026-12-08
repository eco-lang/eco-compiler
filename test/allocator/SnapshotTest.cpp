/**
 * Tests for snapshot space, `snapshot::retain` and `snapshot::materialize` (runtime SnapshotSpace.hpp,
 * plans/native-port-values.md step 1, HEAP_095).
 *
 * Each value is built in the heap in the form compiled code gives it, copied into a snapshot, read there
 * through the typed printer (which reads snapshot objects with the same code as heap ones), copied back into
 * the heap, and compared with the original.
 */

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
#include "../../elm-kernel-cpp/src/KernelExports.h"
#include "TestHelpers.hpp"
#include "TypeGraphFixture.hpp"

#include <string>
#include <thread>
#include <vector>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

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

HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

struct Types {
    FixtureGraph fg;
    uint32_t tInt, tFloat, tString, tListInt, tRecord, tMaybeInt, tShape, tTupleIS, tValue, tPair;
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

// Retains `v`, reads the snapshot through the typed printer, materializes it and compares. Returns the copy.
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

    // A long list, in the chunked form listFromInts makes.
    std::vector<i64> ints;
    for (i64 i = 0; i < 20000; ++i) ints.push_back(i * 3);
    roundTrip(alloc::listFromInts(ints), t.tListInt);

    // Strings: ASCII, non-ASCII, a slice, a rope and a large one (split header and body).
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
        const size_t n = Allocator::instance().getLargeObjectThreshold();   // units, so twice that in bytes
        std::u16string big(n, u'x');
        for (size_t i = 0; i < n; i += 97) big[i] = u'é';
        HPointer large = alloc::allocString(big);
        TEST_ASSERT(getHeader(Allocator::instance().resolve(large))->tag == Tag_LargeStringHeader);
        roundTrip(large, t.tString);
    }
    // Bytes, small and large.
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
    // A Dynamic, and a Json.Value array of an Int and a String.
    roundTrip(dyn::makeDynamic(t.tString, str("dyn")), tg::kNoType);
    {
        alloc::RootedSlots s;
        s.push(json::makeInt(3));
        s.push(str("x"));
        HPointer arr = json::buildArrayForm(s, 0, 2);
        roundTrip(arr, t.tValue);
    }
    // A tagged word keeps its tag bits through both copies.
    {
        HPointer s = str("tagged");
        const uint64_t word = hpBits(s) | (1ULL << 43);
        snapshot::Snapshot* snap = snapshot::retain(tg::Slot{word, 0, tg::kNoType}, nullptr);
        TEST_ASSERT(snap && (snap->root.bits >> 43) == 1);
        tg::Slot m = snapshot::materialize(*snap);
        TEST_ASSERT((m.bits >> 43) == 1);
        snapshot::unref(snap);
    }
    // An unboxed root has no objects.
    snapshot::Snapshot* u = snapshot::retain(tg::Slot{static_cast<uint64_t>(-9), 1, t.tInt}, nullptr);
    TEST_ASSERT(u && u->objects.empty() && snapshot::materialize(*u).bits == static_cast<uint64_t>(-9));
    snapshot::unref(u);
}

// A DAG: pair_k = (pair_{k-1}, pair_{k-1}). Its object count is linear in both copies, and the copy is a DAG.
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

// Collections between materialize's allocations move the copies made so far; the result is still right.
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

// Snapshots dropped in any order and on other threads give their memory back; small ones share chunks.
void test_lifetimes() {
    initAllocator();
    SnapshotSpace& space = SnapshotSpace::instance();
    const size_t chunks0 = space.liveChunks();
    std::vector<snapshot::Snapshot*> small;
    for (int i = 0; i < 200; ++i) {
        HPointer v = str("small value");
        small.push_back(snapshot::retain(tg::Slot{hpBits(v), 0, tg::kNoType}, nullptr));
    }
    TEST_ASSERT(space.liveChunks() <= chunks0 + 2);   // 200 small snapshots in one or two shared chunks
    // Free out of order: odd ones first, on another thread, then the rest.
    std::thread th([&] {
        for (size_t i = 1; i < small.size(); i += 2) snapshot::unref(small[i]);
    });
    th.join();
    for (size_t i = 0; i < small.size(); i += 2) snapshot::unref(small[i]);
    // A big one takes its own run and gives it back.
    std::vector<i64> ints(50000, 7);
    HPointer list = alloc::listFromInts(ints);
    snapshot::Snapshot* big = snapshot::retain(tg::Slot{hpBits(list), 0, tg::kNoType}, nullptr);
    TEST_ASSERT(big != nullptr);
    snapshot::ref(big);
    snapshot::unref(big);
    TEST_ASSERT(space.liveChunks() >= chunks0 + 1);
    snapshot::unref(big);
    // The shared small chunk the space still holds may remain.
    TEST_ASSERT(space.liveChunks() <= chunks0 + 1);
}

// A Dynamic whose payload is a closure cannot leave the program.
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
