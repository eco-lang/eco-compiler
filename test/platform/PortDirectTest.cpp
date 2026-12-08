/**
 * Unit tests for direct builders (plans/native-port-values.md step 8, EcoDirectBuilderTest in the plan), each in its
 * own process: a registered incoming and outgoing port of a fixture type, a delivery made with
 * PortRuntime::deliverOutgoing, and a subscriber that builds straight into the heap.
 *
 *   - every form a direct build makes equals the same value built by a snapshot builder and materialized, with a
 *     minor collection before every allocation and after every call and a major one every other time;
 *   - a borrowed cursor read after such a collection is ECO_VALUE_STALE, and eco_callback_payload and a pin give
 *     fresh ones (an Int payload part included);
 *   - put_value from the payload shares the payload's object;
 *   - a builder kept past its delivery is EXPIRED; two builders freed out of order leave the scanned stacks intact;
 *   - a direct builder is refused inside an emit fill and a string segment callback (IN_FILL), off the eco thread and
 *     outside a delivery (NOT_IN_CALLBACK), and sent to another port (WRONG_PORT).
 */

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
#include "../../elm-kernel-cpp/src/KernelExports.h"

#include <eco/eco_embed.h>

#include <functional>
#include <string>
#include <thread>

using namespace Elm;
using fixture::FixtureGraph;
using fixture::ScopedGraph;
using Elm::Platform::PortRuntime;

namespace {

// { bytes : Bytes, count : Int, label : String, nums : List Int, shape : Shape }, Shape = Dot | Box Int String,
// and a Bytes-typed port for the emit test.
struct Types {
    FixtureGraph fg;
    uint32_t tInt, tString, tBytes, tListInt, tShape, tRec;
    Types() {
        tInt = fg.prim(EcoPrimKind::Int);
        tString = fg.prim(EcoPrimKind::String);
        tBytes = fg.custom("Bytes.Bytes", {{"Bytes", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::Bytes);
        tListInt = fg.list(tInt);
        tShape = fg.custom("Main.Shape", {{"Dot", 0, {}}, {"Box", 1, {tInt, tString}}});
        tRec = fg.record({{"count", tInt}, {"bytes", tBytes}, {"label", tString}, {"nums", tListInt}, {"shape", tShape}});
    }
};

// The world of one test: the graph, the ports, and the subscriber the test sets.
struct World {
    Types t;
    ScopedGraph scope;
    eco_port* in;
    eco_port* out;
    eco_port* bytesIn;
    std::function<void(const eco_value*)> onPayload;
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

// Writes the record the tests build, from plain values, into `b` (either kind of builder); with `shareNums`, its
// list is the pinned value, read fresh just before it is put (any earlier call may have collected).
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

// A heap payload of the record type, built with the heap builder, kept in `slots[0]`.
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

bool equalValues(HPointer a, HPointer b) {
    return alloc::boolValue(
        Elm_Kernel_Utils_equal(HPtr::fromBits(hpBits(a)), HPtr::fromBits(hpBits(b))).toHPointer());
}

void deliver(World& w, alloc::RootedSlots& slots) { PortRuntime::instance().deliverOutgoing(w.out, slots[0]); }

// Every form, built directly with collections everywhere, equals the snapshot-built value; put_value shares; the
// payload and a pin stay readable across collections while an old cursor goes stale.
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
        eco_begin_record(b);   // collects (the test hook)
        staleStatus = eco_value_status(&count);
        eco_value fresh;
        TEST_ASSERT(eco_handle_value(hCount, &fresh) == ECO_VALUE_OK);
        pinnedCount = static_cast<int>(eco_value_int(&fresh));
        eco_value again, againCount;
        TEST_ASSERT(eco_callback_payload(&again) == ECO_VALUE_OK);
        eco_value_field(&again, "count", &againCount);
        payloadCount = static_cast<int>(eco_value_int(&againCount));
        eco_builder_free(b);
        // The whole record, the list shared from the payload.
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
    // The same record from a snapshot builder, its list built afresh.
    eco_builder* s = eco_builder_new(w.t.tRec);
    writeRecord(s, nullptr);
    eco_owned_value* o = eco_builder_finish(s);
    TEST_ASSERT(o != nullptr);
    const tg::Slot m = snapshot::materialize(*reinterpret_cast<snapshot::Snapshot*>(o));
    eco_value_unref(o);
    slots.push(hpFromBits(m.bits));
    TEST_ASSERT(equalValues(slots[1], slots[2]));
    // The direct build's list is the payload's own object (moved by the collections, so compared by content and by
    // being the same object as the payload's list now).
    Record* direct = static_cast<Record*>(Allocator::resolveFast(slots[1]));
    Record* payload = static_cast<Record*>(Allocator::resolveFast(slots[0]));
    (void)sharedNums;
    (void)payloadNums;
    // Field order in layout: count (Int) first, then bytes, label, nums, shape: nums is slot 3.
    TEST_ASSERT(hpBits(direct->values[3].p) == hpBits(payload->values[3].p));
}

// A direct builder whose whole payload is an Int queues it raw (plans/primitive-boxing-elimination.md step 8):
// the queued Heap item has kind 1, no box is made from the build to the queue, and a collection while it is
// queued leaves the raw word as it was (the scanner evacuates only kind 0).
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
    // The test accessor boxes, its contract being an HPointer.
    slots.push(PortRuntime::instance().takeQueuedHeapForTest());
    TEST_ASSERT(static_cast<ElmInt*>(Allocator::resolveFast(slots[1]))->value == 42);
}

// A builder kept past its delivery is expired; two builders freed out of order leave the lists intact.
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
        eco_builder_free(a);   // first made, freed first
        kept = b;
    };
    deliver(w, slots);
    TEST_ASSERT(eco_put_int(kept, 1) == ECO_BUILD_EXPIRED);
    eco_builder_free(kept);
    // The scanned-stack list is empty and intact: collections run.
    Allocator::instance().minorGC();
    Allocator::instance().majorGC();
}

size_t fillCallingBuilder(uint8_t*, size_t, void* user) {
    *static_cast<int*>(static_cast<void**>(user)[1]) = eco_put_int(static_cast<eco_builder*>(static_cast<void**>(user)[0]), 1);
    return 0;
}

int segmentCallingBuilder(const void*, size_t, int, void* user) {
    *static_cast<int*>(static_cast<void**>(user)[1]) = eco_put_int(static_cast<eco_builder*>(static_cast<void**>(user)[0]), 1);
    return 1;
}

// Refusals: in an emit fill and a segment callback (IN_FILL), off the eco thread and outside a delivery
// (NOT_IN_CALLBACK), to another port (WRONG_PORT, a refused send).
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
