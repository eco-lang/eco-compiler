// A host that answers an outgoing port may build the Elm value it sends back straight in the Elm heap, with a *direct
// builder* (`eco_builder_new_direct`), while the delivery is still in progress. A call that allocates may collect.
// If the collector missed a part already built, or the host could go on using a cursor to an object that has moved, the
// value sent would be corrupt. These tests look for that, and check that a direct builder is refused where it must not
// be used.
//
// Each test makes a `World`: a hand-built type graph with a record type of five fields, an incoming and an outgoing
// port of that type, an incoming Bytes port, and a subscriber to the outgoing port. The test sends a record with
// `PortRuntime::deliverOutgoing`, and its subscriber builds during that delivery. No Elm program runs, so what is
// queued is not delivered to anything. The tests that check a queued value read it back with
// `PortRuntime::takeQueuedHeapForTest`.
//
// What the tests establish:
//
//   - `testDirectEqualsSnapshot`: with collections forced throughout the direct build, the record it queues equals the
//     same record made by a snapshot builder, which builds outside the heap, and copied into the heap. A list put with
//     `eco_put_value` is the payload's own list, not a copy. After a forced collection, an earlier cursor is
//     `ECO_VALUE_STALE`, and a pin and `eco_callback_payload` still lead to the right Int.
//   - `testIntRootQueuedRaw`: an Int sent as the whole value is queued raw, without a box, and is still 42 when it is
//     taken from the queue after a minor and a major collection.
//   - `testExpiryAndOutOfOrderFrees`: a builder kept after its delivery is `ECO_BUILD_EXPIRED`. After two builders have
//     been freed, the first made first, a minor and a major collection run without a crash.
//   - `testRefusals`: a call from a fill function of `eco_port_emit` or from a string segment callback gives
//     `ECO_BUILD_IN_FILL`. A builder made on another thread, or outside a delivery, has the status
//     `ECO_BUILD_NOT_IN_CALLBACK`. Sending a builder to a port other than its own returns 2.
//
// Among what is not tested: direct builds of tuples, Arrays, Dicts, Sets, Maybes, Dynamics, JSON values, Floats, Chars
// and Bools; lent contents and the fill functions of a builder; a builder made in a delivery and then used on another
// thread, or used inside its own fill; a collection after one of two builders that existed at once has been freed,
// while the other is still in use; and the delivery of the queued value to a running program.

#include "PortDirectTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../allocator/TypeGraphFixture.hpp"

#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/DynamicBuilder.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/embed/EcoValue.hpp"
#include "../../runtime/src/platform/PortRuntime.hpp"
#include "../../elm-kernel/src/KernelExports.h"

#include <eco/eco_embed.h>

#include <functional>
#include <string>
#include <thread>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;
using Elm::Platform::PortRuntime;

namespace {

/// The types the tests use, and the graph they are in.
///
/// `tShape` is `type Shape = Dot | Box Int String`. `tRec` is the record type of the payloads and of the records built,
/// with its fields in heap layout order: `count`, `bytes`, `label`, `nums`, `shape`. The members named `t...` are type
/// numbers in `fg`, which owns the graph.
struct Types {
    FixtureGraph fg;
    uint32_t tInt, tString, tBytes, tListInt, tShape, tRec;
    /// Adds the types to `fg`. The caller must still call `fg.finish()`, once, to get the graph.
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tString = fg.prim(EcoPrimKind::String);
        tBytes = fg.custom("Bytes.Bytes", {{"Bytes", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::Bytes);
        tListInt = fg.list(tInt);
        tShape = fg.custom("Main.Shape", {{"Dot", 0, {}}, {"Box", 1, {tInt, tString}}});
        tRec = fg.record({{"count", tInt}, {"bytes", tBytes}, {"label", tString}, {"nums", tListInt}, {"shape", tShape}});
    }
};

/// What one test runs in: the type graph, registered while the object lives, three ports, and one subscriber.
///
/// The subscription keeps the address of the object and is never removed, so no payload may be delivered on `out` once
/// the object is destroyed.
struct World {
    Types t;
    ScopedGraph scope;
    // The ports, which `PortRuntime` owns and which last as long as the process.
    eco_port* in;       ///< Incoming, of type `Types::tRec`.
    eco_port* out;      ///< Outgoing, of type `Types::tRec`.
    eco_port* bytesIn;  ///< Incoming, of type Bytes.
    /// Called with each payload delivered on `out`. A test must set it before it delivers one.
    std::function<void(const eco_value*)> onPayload;
    /// Registers the graph and the ports, whose names begin with `tag`, and subscribes to `out`.
    explicit World(const char* tag) : scope(t.fg.finish()) {
        const std::string n(tag);
        PortRuntime::instance().registerIncoming(n + "In", t.tRec);
        PortRuntime::instance().registerOutgoing(n + "Out", t.tRec);
        PortRuntime::instance().registerIncoming(n + "BytesIn", t.tBytes);
        in = eco_port_get((n + "In").c_str());
        out = eco_port_get((n + "Out").c_str());
        bytesIn = eco_port_get((n + "BytesIn").c_str());
        eco_port_subscribe_value(
            out, [](const eco_value* p, void* u) { static_cast<World*>(u)->onPayload(p); }, this, nullptr);
    }
};

/// Puts a whole record of type `Types::tRec` into `b`, a builder of either kind for that type.
///
/// If `shareNums` is null, the `nums` list is built from the numbers 0 to 49. Otherwise it is the value pinned as
/// `*shareNums`, and the call must be inside the delivery that pinned it. The builder's codes are not looked at, so the
/// caller must check its status.
void writeRecord(eco_builder* b, const eco_handle* shareNums) {
    eco_begin_record(b);
    eco_field(b, "count");
    eco_put_int(b, 42);
    eco_field(b, "bytes");
    eco_put_bytes(b, reinterpret_cast<const uint8_t*>("abcdef"), 6);
    eco_field(b, "label");
    eco_put_string_utf8(b, "héllo", 6);
    eco_field(b, "nums");
    if (shareNums) {
        // Read only now, because each builder call above may have collected.
        eco_value fresh;
        eco_handle_value(*shareNums, &fresh);
        eco_put_value(b, &fresh);
    } else {
        eco_begin_list(b);
        for (int i = 0; i < 50; ++i) eco_put_int(b, i);
        eco_end(b);
    }
    eco_field(b, "shape");
    eco_begin_ctor(b, "Box");
    eco_put_int(b, 7);
    eco_put_string_utf8(b, "box", 3);
    eco_end(b);
    eco_end(b);
}

/// Builds a record of type `t.tRec` in the heap and appends it to `slots`. Its `count` is 1 and its `nums` are the
/// numbers 0 to 49. The other fields differ from those `writeRecord` puts. The graph of `t` must be registered.
void makePayload(const Types& t, alloc::RootedSlots& slots) {
    dyn::Builder b(dyn::HeapStore{}, t.tRec);
    b.beginRecord(tg::kNoType);
    b.selectField("count");
    b.putInt(1);
    b.selectField("bytes");
    b.putBytes(reinterpret_cast<const uint8_t*>("xyz"), 3);
    b.selectField("label");
    b.putStringUtf8("payload", 7);
    b.selectField("nums");
    b.beginList(tg::kNoType);
    for (int i = 0; i < 50; ++i) b.putInt(i);
    b.end();
    b.selectField("shape");
    b.putCtor("Dot");
    b.end();
    HPointer v;
    TEST_ASSERT(b.finish(&v));
    slots.push(v);
}

/// Returns whether `a` and `b` are equal as Elm's `==` compares them.
bool equalValues(HPointer a, HPointer b) {
    return alloc::boolValue(
        Elm_Kernel_Utils_equal(HPtr::fromBits(hpBits(a)), HPtr::fromBits(hpBits(b))).toHPointer());
}

/// Delivers `slots[0]`, a record of type `Types::tRec`, on `w.out`. `w.onPayload` has run when this returns.
void deliver(World& w, alloc::RootedSlots& slots) { PortRuntime::instance().deliverOutgoing(w.out, slots[0]); }

/// Checks that one record built directly, while collections are forced, equals the same record built by a snapshot
/// builder, and that its `nums` is the payload's own list.
///
/// The forced collections are those of `embedapi::setDirectCollectForTest(2)`: each is a minor one, and every second is
/// followed by a major one. A first builder, freed unfinished, is there to cause one. After it, the cursor read before
/// must be stale, while the pinned `count` and the one read from a new payload cursor must both be 1.
///
/// Both records come from `writeRecord`, so a mistake that both kinds of builder make alike is not seen.
void testDirectEqualsSnapshot() {
    initAllocator();
    World w("pdEq");
    alloc::RootedSlots slots(4);
    makePayload(w.t, slots);
    embedapi::setDirectCollectForTest(2);
    int staleStatus = -1, pinnedCount = -1, payloadCount = -1;
    uint64_t sharedNums = 0, payloadNums = 0;
    w.onPayload = [&](const eco_value* p) {
        eco_value count, nums;
        eco_value_field(p, "count", &count);
        eco_value_field(p, "nums", &nums);
        payloadNums = nums.w[0];
        eco_handle hCount = 0, hNums = 0;
        TEST_ASSERT(eco_value_pin(&count, &hCount) == ECO_VALUE_OK);
        TEST_ASSERT(eco_value_pin(&nums, &hNums) == ECO_VALUE_OK);
        eco_builder* b = eco_builder_new_direct(w.in);
        // Allocates nothing in the Elm heap. The collection forced after the call makes `count` stale.
        eco_begin_record(b);
        staleStatus = eco_value_status(&count);
        eco_value fresh;
        TEST_ASSERT(eco_handle_value(hCount, &fresh) == ECO_VALUE_OK);
        pinnedCount = static_cast<int>(eco_value_int(&fresh));
        eco_value again, againCount;
        TEST_ASSERT(eco_callback_payload(&again) == ECO_VALUE_OK);
        eco_value_field(&again, "count", &againCount);
        payloadCount = static_cast<int>(eco_value_int(&againCount));
        eco_builder_free(b);
        eco_builder* d = eco_builder_new_direct(w.in);
        writeRecord(d, &hNums);
        TEST_ASSERT(eco_builder_status(d) == ECO_BUILD_OK);
        TEST_ASSERT(eco_port_send_builder(w.in, d) == 0);
    };
    deliver(w, slots);
    embedapi::setDirectCollectForTest(0);
    TEST_ASSERT(staleStatus == ECO_VALUE_STALE);
    TEST_ASSERT(pinnedCount == 1 && payloadCount == 1);
    slots.push(PortRuntime::instance().takeQueuedHeapForTest());
    eco_builder* s = eco_builder_new(w.t.tRec);
    writeRecord(s, nullptr);
    eco_owned_value* o = eco_builder_finish(s);
    TEST_ASSERT(o != nullptr);
    const tg::Slot m = snapshot::materialize(*reinterpret_cast<snapshot::Snapshot*>(o));
    eco_value_unref(o);
    slots.push(hpFromBits(m.bits));
    TEST_ASSERT(equalValues(slots[1], slots[2]));
    // Compared as the two records hold it now, because the collections may have moved the list since it was put.
    Record* direct = static_cast<Record*>(Allocator::resolveFast(slots[1]));
    Record* payload = static_cast<Record*>(Allocator::resolveFast(slots[0]));
    (void)sharedNums;
    (void)payloadNums;
    // `nums` is slot 3 in the layout order of `Types::tRec`.
    TEST_ASSERT(hpBits(direct->values[3].p) == hpBits(payload->values[3].p));
}

/// Checks that an Int sent as the whole value of a direct builder is queued raw, with slot kind 1, and that the box
/// census counts no box between the start of the delivery and its end.
///
/// It then runs a minor and a major collection with the Int queued, and checks that the value taken from the queue is
/// 42. That does not show that the collector left the word alone: as an address, 42 is outside the heap, and a
/// collection passes over such a word even if it is reported as a root.
void testIntRootQueuedRaw() {
    initAllocator();
    World w("pdInt");
    PortRuntime::instance().registerIncoming("pdIntNum", w.t.tInt);
    eco_port* num = eco_port_get("pdIntNum");
    alloc::RootedSlots slots(2);
    makePayload(w.t, slots);
    eco_box_census_start();
    uint64_t boxes[3];
    eco_box_census_totals(boxes);
    const uint64_t before = boxes[0] + boxes[1] + boxes[2];
    w.onPayload = [&](const eco_value*) {
        eco_builder* b = eco_builder_new_direct(num);
        eco_put_int(b, 42);
        TEST_ASSERT(eco_port_send_builder(num, b) == 0);
    };
    deliver(w, slots);
    eco_box_census_totals(boxes);
    TEST_ASSERT(boxes[0] + boxes[1] + boxes[2] == before);
    TEST_ASSERT(PortRuntime::instance().queuedHeapKindForTest() == 1);
    Allocator::instance().minorGC();
    Allocator::instance().majorGC();
    // This boxes the Int, so it must come after the census is read.
    slots.push(PortRuntime::instance().takeQueuedHeapForTest());
    TEST_ASSERT(static_cast<ElmInt*>(Allocator::resolveFast(slots[1]))->value == 42);
}

/// Checks that a builder kept after its delivery refuses a call with `ECO_BUILD_EXPIRED`, and that a minor and a major
/// collection run without a crash after two builders have been freed, the first made first.
///
/// The collector finds the parts of direct builders through a list with the newest first, and freeing the older of two
/// unlinks it from behind the newer. The collections come only when both builders are gone, so they would meet a stale
/// entry left in the list, but do not scan the newer builder alone.
void testExpiryAndOutOfOrderFrees() {
    initAllocator();
    World w("pdExp");
    alloc::RootedSlots slots(2);
    makePayload(w.t, slots);
    eco_builder* kept = nullptr;
    w.onPayload = [&](const eco_value*) {
        eco_builder* a = eco_builder_new_direct(w.in);
        eco_builder* b = eco_builder_new_direct(w.in);
        eco_begin_record(a);
        eco_begin_record(b);
        eco_builder_free(a);   // The first made is freed first.
        kept = b;
    };
    deliver(w, slots);
    TEST_ASSERT(eco_put_int(kept, 1) == ECO_BUILD_EXPIRED);
    eco_builder_free(kept);
    Allocator::instance().minorGC();
    Allocator::instance().majorGC();
}

/// Puts an Int into a builder from inside a fill function, for `eco_port_emit`, and reports 0 bytes written.
///
/// `user` must point to an array of two `void*`: the `eco_builder`, and an `int` that receives the code of the call.
size_t fillCallingBuilder(uint8_t*, size_t, void* user) {
    *static_cast<int*>(static_cast<void**>(user)[1]) = eco_put_int(static_cast<eco_builder*>(static_cast<void**>(user)[0]), 1);
    return 0;
}

/// Puts an Int into a builder from inside a segment callback, for `eco_value_string_segments`, and stops the walk.
/// `user` is as for `fillCallingBuilder`.
int segmentCallingBuilder(const void*, size_t, int, void* user) {
    *static_cast<int*>(static_cast<void**>(user)[1]) = eco_put_int(static_cast<eco_builder*>(static_cast<void**>(user)[0]), 1);
    return 1;
}

/// Checks the refusals of a direct builder: `ECO_BUILD_IN_FILL` for a call from an emit's fill function and from a
/// segment callback, `ECO_BUILD_NOT_IN_CALLBACK` for a builder made on another thread and for one made after the
/// delivery, and a result of 2 for a complete record sent to a port other than the builder's own.
///
/// The send also returns 2 for a builder that has failed. Neither the builder's status nor the error text is checked
/// there, so the test does not tell the two apart.
void testRefusals() {
    initAllocator();
    World w("pdRef");
    alloc::RootedSlots slots(2);
    makePayload(w.t, slots);
    int inFill = -1, inSegment = -1, offThread = -1, wrongPort = -1;
    w.onPayload = [&](const eco_value* p) {
        eco_builder* a = eco_builder_new_direct(w.in);
        eco_begin_record(a);
        eco_field(a, "count");
        void* ctx[2] = {a, &inFill};
        eco_port_emit(w.bytesIn, 4, fillCallingBuilder, ctx);
        eco_builder_free(a);

        eco_builder* b = eco_builder_new_direct(w.in);
        eco_begin_record(b);
        eco_field(b, "count");
        eco_value label;
        eco_value_field(p, "label", &label);
        void* ctx2[2] = {b, &inSegment};
        eco_value_string_segments(&label, segmentCallingBuilder, ctx2);
        eco_builder_free(b);

        std::thread([&] {
            eco_builder* c = eco_builder_new_direct(w.in);
            offThread = eco_builder_status(c);
            eco_builder_free(c);
        }).join();

        eco_builder* d = eco_builder_new_direct(w.in);
        writeRecord(d, nullptr);
        wrongPort = eco_port_send_builder(w.bytesIn, d);
    };
    deliver(w, slots);
    TEST_ASSERT(inFill == ECO_BUILD_IN_FILL);
    TEST_ASSERT(inSegment == ECO_BUILD_IN_FILL);
    TEST_ASSERT(offThread == ECO_BUILD_NOT_IN_CALLBACK);
    TEST_ASSERT(wrongPort == 2);
    eco_builder* outside = eco_builder_new_direct(w.in);
    TEST_ASSERT(eco_builder_status(outside) == ECO_BUILD_NOT_IN_CALLBACK);
    eco_builder_free(outside);
}

}  // namespace

void registerPortDirectTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("port-direct/equals-snapshot-with-collections", testDirectEqualsSnapshot));
    suite.add(Testing::TestCase("port-direct/expiry-and-out-of-order-frees", testExpiryAndOutOfOrderFrees));
    suite.add(Testing::TestCase("port-direct/refusals", testRefusals));
    suite.add(Testing::TestCase("port-direct/int-root-queued-raw", testIntRootQueuedRaw));
}
