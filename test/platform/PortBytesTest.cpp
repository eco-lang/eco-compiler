// A host exchanges Bytes with an Elm program through ports, and its callbacks can be given pointers into the Elm heap.
// These tests exist because the faults they look for are easy to miss: a collection inside a callback, which could move
// or lose a value; a Bytes value of the wrong form; a port handle that goes stale; and a subscriber destroyed while it
// still runs, or never.
//
// Each test runs in a process of its own, in the isolated `PlatformServices` suite, because `PortRuntime` is a
// singleton. Each sets up a default heap with `initAllocator`. No Elm program runs, so none of the ports named here,
// all `port-bytes-test/...`, is ever registered. A delivery is made by calling `PortRuntime::deliverOutgoing` directly,
// with the constant Unit as the payload.
//
// What the tests establish, by their names after `port-bytes/`:
// - `guard-aborts-minor`, `guard-aborts-major`: a collection of that kind inside a `NoCollectScope` ends the process by
//   `SIGABRT`, with the expected message on `stderr`. Not registered on Windows, which has no `fork`.
// - `guard-ends`: the no-collection region outlasts an inner scope and ends with the outer one, after which a minor and
//   a major collection run.
// - `no-collect-bytes-forms`: `tryAllocByteBufferNoCollect` gives a small or a large value according to the length, on
//   both sides of the large-object threshold, without collecting.
// - `no-collect-bytes-fails-when-full`: it fails once the nursery is full, and succeeds after a minor collection.
// - `no-collect-bytes-survive`: the bytes of one small and one large value are intact after three collections.
// - `handles`: a port's handle stays the same while 10,000 more names are looked up, and an unregistered port refuses
//   an emit, a builder and a buffer.
// - `destroy-after-own-call`, `destroy-waits-for-call-on-another-thread`: a subscriber removed during its own call, by
//   itself or by another thread, is destroyed once that call has returned.
// - `failed-subscribe-keeps-user`: a subscription refused for a null port or a null callback does not call `destroy`.
// - `emit-argument-checks`: an emit is refused for an unregistered port, with a fill and with a null one, and for a
//   null port.
//
// Among what is not tested: any send or emit into a registered port, an owned value sent to an unregistered port, an
// emit made inside a fill, a subscription refused because the port is an incoming one, and payloads kept for a first
// subscriber. Emits into a registered port, nested ones included, are made by the native hosts of
// `PortBytesEmitTest.elm`, in `ElmE2ETestBase.hpp` and `aot_port_host.cpp`.

#include "PortBytesTest.hpp"

#include "../ForkedChild.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/platform/PortRuntime.hpp"

#include <eco/eco_embed.h>

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

using Elm::Allocator;
using Elm::HPointer;
using Elm::NoCollectBytes;
using Elm::NoCollectScope;
using Elm::Platform::PortRuntime;

namespace {

#if !defined(_WIN32)

// ---- A collection inside a no-collection region aborts ----------------------------------------------------------

/// Checks that a major collection, or a minor one if `major` is false, started inside a `NoCollectScope` ends the
/// process by `SIGABRT` with the expected message on `stderr`. The collection is made in a forked child.
void checkGuardAborts(bool major) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([major] {
        initAllocator();
        NoCollectScope scope;
        if (major) {
            Allocator::instance().majorGC();
        } else {
            Allocator::instance().minorGC();
        }
        return 0;
    });
    const bool aborted = WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGABRT;
    if (!aborted || r.stderrText.find("a collection started inside a host callback (HEAP_083)") == std::string::npos) {
        TEST_FAIL(std::string("a ") + (major ? "major" : "minor") +
                  " collection inside a NoCollectScope did not abort with the HEAP_083 message; stderr: " +
                  r.stderrText);
    }
}

/// Checks the abort for a minor collection.
void testGuardAbortsMinor() { checkGuardAborts(false); }
/// Checks the abort for a major collection.
void testGuardAbortsMajor() { checkGuardAborts(true); }

#endif  // !_WIN32

/// Checks that the region is still open when an inner scope has ended and closed when the outer one has, and that a
/// minor and a major collection then run without aborting. It is the control for the two abort tests.
void testGuardEnds() {
    initAllocator();
    {
        NoCollectScope outer;
        {
            NoCollectScope inner;
        }
        TEST_ASSERT(Allocator::instance().getCurrentThreadHeap()->inNoCollect());
    }
    TEST_ASSERT(!Allocator::instance().getCurrentThreadHeap()->inNoCollect());
    Allocator::instance().minorGC();
    Allocator::instance().majorGC();
}

// ---- Bytes allocated without collecting --------------------------------------------------------------------------

/// Checks the Bytes value that `tryAllocByteBufferNoCollect` makes for each of five lengths, among them the longest
/// that is still small and one 8 bytes longer, which is large.
///
/// The tag must be the one for the size, by the rule `allocByteBuffer` uses. The length must be right, and the first
/// and last bytes written must read back. A collection during the allocation would abort, because of the scope around
/// it.
void testNoCollectBytesForms() {
    initAllocator();
    Allocator& a = Allocator::instance();
    const size_t lot = a.getLargeObjectThreshold();
    const size_t lastSmall = lot - sizeof(Elm::ByteBuffer) - 8;
    const size_t firstLarge = lot - sizeof(Elm::ByteBuffer);
    for (size_t len : {size_t{1}, size_t{100}, lastSmall, firstLarge, size_t{100000}}) {
        NoCollectBytes b{};
        {
            NoCollectScope scope;
            b = a.tryAllocByteBufferNoCollect(len);
        }
        TEST_ASSERT(b.bytes != nullptr);
        std::memset(b.bytes, 0x5A, len);
        void* obj = a.resolve(b.hp);
        const Elm::u32 tag = static_cast<Elm::Header*>(obj)->tag;
        const bool large = ((sizeof(Elm::ByteBuffer) + len + 7) & ~size_t{7}) >= lot;
        TEST_ASSERT(tag == static_cast<Elm::u32>(large ? Elm::Tag_LargeByteHeader : Elm::Tag_ByteBuffer));
        Elm::alloc::ByteBufferView v = Elm::alloc::byteBufferView(obj);
        TEST_ASSERT(v.length == len);
        TEST_ASSERT(v.data[0] == 0x5A && v.data[len - 1] == 0x5A);
    }
}

/// Checks that `tryAllocByteBufferNoCollect` of 16 bytes comes to fail as the nursery fills, fails again when repeated,
/// and succeeds after a minor collection. A collection before that one would abort, because of the scope.
///
/// Only a small value is tried. If the function never failed, the loop would not end.
void testNoCollectBytesFailsWhenFull() {
    initAllocator();
    Allocator& a = Allocator::instance();
    {
        NoCollectScope scope;
        // Whole objects with headers, not rooted, until the nursery's limit.
        while (a.tryAllocByteBufferNoCollect(16).bytes != nullptr) {
        }
        NoCollectBytes b = a.tryAllocByteBufferNoCollect(16);
        TEST_ASSERT(b.bytes == nullptr);
    }
    a.minorGC();
    NoCollectBytes b = a.tryAllocByteBufferNoCollect(16);
    TEST_ASSERT(b.bytes != nullptr);
}

/// Checks that a rooted value from `tryAllocByteBufferNoCollect` keeps its length and all its bytes through a minor, a
/// major and another minor collection, for a small value of 40 bytes and a large one of 50,000.
void testNoCollectBytesSurvive() {
    initAllocator();
    Allocator& a = Allocator::instance();
    for (size_t len : {size_t{40}, size_t{50000}}) {
        NoCollectBytes b = a.tryAllocByteBufferNoCollect(len);
        TEST_ASSERT(b.bytes != nullptr);
        for (size_t i = 0; i < len; ++i) b.bytes[i] = static_cast<uint8_t>(i * 13);
        HPointer hp = b.hp;
        Elm::StackRootGuard guard(&hp);
        a.minorGC();
        a.majorGC();
        a.minorGC();
        Elm::alloc::ByteBufferView v = Elm::alloc::byteBufferView(a.resolve(hp));
        TEST_ASSERT(v.length == len);
        for (size_t i = 0; i < len; ++i) TEST_ASSERT(v.data[i] == static_cast<uint8_t>(i * 13));
    }
}

// ---- Port handles -----------------------------------------------------------------------------------------------

/// A fill function for emits that must be refused: records in the `bool` at `user` that it was called, and writes
/// nothing. `user` may be null only if it is not called.
size_t neverFill(uint8_t*, size_t, void* user) {
    *static_cast<bool*>(user) = true;
    return 0;
}

/// Checks the lookup of port handles, and what an unregistered port answers.
///
/// A null name gives a null handle, whose kind is -1. A name gives the same handle each time, before and after 10,000
/// other names are looked up, and the handle keeps its name. The unregistered port has no type, and refuses an emit
/// without calling its fill, a null value, a builder and a buffer. The null value would be refused by any port. An emit
/// of 8 GiB gets the same code as the first, which does not show whether its size or the port was the reason, and
/// `called` is not checked after it.
void testHandles() {
    initAllocator();
    TEST_ASSERT(eco_port_get(nullptr) == nullptr);
    TEST_ASSERT(eco_port_kind(nullptr) == -1);
    eco_port* p = eco_port_get("port-bytes-test/a");
    TEST_ASSERT(p != nullptr && p == eco_port_get("port-bytes-test/a"));
    TEST_ASSERT(std::string(eco_port_get_name(p)) == "port-bytes-test/a");
    TEST_ASSERT(eco_port_kind(p) == Elm::Platform::kPortUnregistered);

    bool called = false;
    TEST_ASSERT(eco_port_emit(p, 8, neverFill, &called) == Elm::Platform::kEmitNotAPort);
    TEST_ASSERT(!called);
    TEST_ASSERT(eco_port_send_value(p, nullptr) == 1);
    TEST_ASSERT(eco_port_type(p) == ECO_TYPE_NONE);
    eco_builder* b = eco_builder_for_port(p);
    TEST_ASSERT(b != nullptr && eco_builder_status(b) == ECO_BUILD_NOT_A_PORT);
    TEST_ASSERT(eco_port_send_builder(p, b) == 1);
    const uint8_t one = 1;
    TEST_ASSERT(eco_port_send_buffer(p, &one, 1, nullptr, nullptr) == 1);
    TEST_ASSERT(eco_port_emit(p, size_t{1} << 33, neverFill, &called) == Elm::Platform::kEmitNotAPort);

    // Enough entries to make the registry's hash table grow.
    for (int i = 0; i < 10000; ++i) eco_port_get(("port-bytes-test/n" + std::to_string(i)).c_str());
    TEST_ASSERT(eco_port_get("port-bytes-test/a") == p);
    TEST_ASSERT(std::string(eco_port_get_name(p)) == "port-bytes-test/a");
}

// ---- Subscriber lifetime ----------------------------------------------------------------------------------------

/// How many times `countDestroy` has run since a test last set this to 0. Atomic because a delivery on another thread
/// may run it.
std::atomic<int> destroyed{0};
/// How many times `removeSelf` has been called since the test set this to 0.
std::atomic<int> calls{0};

/// Counts, in `destroyed`, a subscriber's destruction. The `destroy` function of the subscriptions below.
void countDestroy(void*) { destroyed.fetch_add(1); }

/// The `user` data of `removeSelf`.
struct SelfRemover {
    eco_port* port;  ///< The port it is subscribed to. Not null, and valid for the rest of the process.
};

/// A subscriber that removes its own subscription, and checks that there was one to remove and that `destroy` has not
/// yet run. `user` points to its `SelfRemover`.
void removeSelf(const eco_value*, void* user) {
    calls.fetch_add(1);
    SelfRemover* self = static_cast<SelfRemover*>(user);
    TEST_ASSERT(eco_port_unsubscribe_value(self->port, removeSelf, user) == 0);
    // The delivery that made this call still refers to the subscriber.
    TEST_ASSERT(destroyed.load() == 0);
}

/// Checks that a subscriber which removes itself during its own call is not destroyed in that call, has been destroyed
/// once when the delivery returns, and is neither called nor destroyed again by a second delivery.
void testDestroyAfterOwnCall() {
    initAllocator();
    destroyed = 0;
    calls = 0;
    PortRuntime& rt = PortRuntime::instance();
    eco_port* p = eco_port_get("port-bytes-test/self");
    SelfRemover self{p};
    TEST_ASSERT(eco_port_subscribe_value(p, removeSelf, &self, countDestroy) == 0);
    const HPointer payload = Elm::alloc::unit();
    rt.deliverOutgoing(p, payload);
    TEST_ASSERT(calls.load() == 1);
    TEST_ASSERT(destroyed.load() == 1);
    rt.deliverOutgoing(p, payload);
    TEST_ASSERT(calls.load() == 1);
    TEST_ASSERT(destroyed.load() == 1);
}

/// Guards `entered` and `released` while the delivering thread runs.
std::mutex latchMutex;
/// Signalled when `entered` or `released` is set.
std::condition_variable latchCv;
/// Whether `blockingSubscriber` has been called.
bool entered = false;
/// Whether `blockingSubscriber` may return.
bool released = false;

/// A subscriber that checks that its payload can be read, sets `entered`, and does not return until `released` is set.
///
/// It is called on a thread that catches nothing, so a failed check ends the process.
void blockingSubscriber(const eco_value* payload, void*) {
    TEST_ASSERT(payload != nullptr && eco_value_status(payload) == ECO_VALUE_OK);
    std::unique_lock<std::mutex> lock(latchMutex);
    entered = true;
    latchCv.notify_all();
    latchCv.wait(lock, [] { return released; });
}

/// Checks that a subscriber removed by this thread, while another thread is inside its call, is not destroyed by the
/// removal, and has been destroyed once when the delivering thread has ended.
///
/// The latch keeps the call in progress until the first of these checks is done, so the order does not depend on
/// timing. If a check fails between the start of `deliverer` and the `join`, destroying the thread object ends the
/// process.
void testDestroyWaitsForCallOnAnotherThread() {
    initAllocator();
    destroyed = 0;
    entered = false;
    released = false;
    eco_port* p = eco_port_get("port-bytes-test/cross");
    TEST_ASSERT(eco_port_subscribe_value(p, blockingSubscriber, nullptr, countDestroy) == 0);
    std::thread deliverer([p] {
        // This thread stands for the eco thread but has no heap, so the payload must be a constant.
        const HPointer payload = Elm::alloc::unit();
        PortRuntime::instance().deliverOutgoing(p, payload);
    });
    {
        std::unique_lock<std::mutex> lock(latchMutex);
        latchCv.wait(lock, [] { return entered; });
    }
    TEST_ASSERT(eco_port_unsubscribe_value(p, blockingSubscriber, nullptr) == 0);
    TEST_ASSERT(destroyed.load() == 0);
    {
        std::lock_guard<std::mutex> lock(latchMutex);
        released = true;
    }
    latchCv.notify_all();
    deliverer.join();
    TEST_ASSERT(destroyed.load() == 1);
}

/// Checks that a subscription with a null port, and one with a null callback, are refused without calling `destroy`.
void testFailedSubscribeKeepsUser() {
    initAllocator();
    destroyed = 0;
    TEST_ASSERT(eco_port_subscribe_value(nullptr, blockingSubscriber, nullptr, countDestroy) == 1);
    TEST_ASSERT(eco_port_subscribe_value(eco_port_get("port-bytes-test/x"), nullptr, nullptr, countDestroy) == 1);
    TEST_ASSERT(destroyed.load() == 0);
}

/// A fill function that would make an emit inside a fill, storing its result in the `int` at `user`. It is not called
/// here, because the one emit it is given to is refused first.
size_t nestingFill(uint8_t*, size_t, void* user) {
    *static_cast<int*>(user) = eco_port_emit(eco_port_get("port-bytes-test/a"), 0, neverFill, nullptr);
    return 0;
}

/// Checks that an emit returns `kEmitNotAPort` for an unregistered port, for a null fill on such a port and for a null
/// port, and that the first of these does not call its fill.
///
/// Despite the function's name, no nested emit is made, so the refusal of one is not tested here.
void testNestedEmitRefused() {
    initAllocator();
    eco_port* p = eco_port_get("port-bytes-test/a");
    int inner = -1;
    TEST_ASSERT(eco_port_emit(p, 4, nestingFill, &inner) == Elm::Platform::kEmitNotAPort);
    TEST_ASSERT(inner == -1);
    TEST_ASSERT(eco_port_emit(p, 4, nullptr, nullptr) == Elm::Platform::kEmitNotAPort);
    TEST_ASSERT(eco_port_emit(nullptr, 4, neverFill, nullptr) == Elm::Platform::kEmitNotAPort);
}

}  // namespace

void registerPortBytesTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("port-bytes/guard-aborts-minor", testGuardAbortsMinor));
    suite.add(Testing::TestCase("port-bytes/guard-aborts-major", testGuardAbortsMajor));
#endif
    suite.add(Testing::TestCase("port-bytes/guard-ends", testGuardEnds));
    suite.add(Testing::TestCase("port-bytes/no-collect-bytes-forms", testNoCollectBytesForms));
    suite.add(Testing::TestCase("port-bytes/no-collect-bytes-fails-when-full", testNoCollectBytesFailsWhenFull));
    suite.add(Testing::TestCase("port-bytes/no-collect-bytes-survive", testNoCollectBytesSurvive));
    suite.add(Testing::TestCase("port-bytes/handles", testHandles));
    suite.add(Testing::TestCase("port-bytes/destroy-after-own-call", testDestroyAfterOwnCall));
    suite.add(Testing::TestCase("port-bytes/destroy-waits-for-call-on-another-thread",
                                testDestroyWaitsForCallOnAnotherThread));
    suite.add(Testing::TestCase("port-bytes/failed-subscribe-keeps-user", testFailedSubscribeKeepsUser));
    suite.add(Testing::TestCase("port-bytes/emit-argument-checks", testNestedEmitRefused));
}
