// Tests that kernel state kept outside the Elm heap starts afresh after a heap reset.
//
// A heap reset (`Allocator::reset`) destroys the heap together with its *root set*, where code registers what the
// collector must treat as live, and raises the heap generation (`Allocator::heapGeneration`). The C++ tables of the
// Time, Http and MVar kernels survive it. They hold words that refer to heap objects, and a *root scanner*, a callback
// in the root set, shows those words to the collector so that it keeps the objects and updates the words when they
// move. After a reset a kernel must therefore forget the words of the old heap and register its scanner in the new root
// set. One that did not would leave its new values unscanned, to be freed or moved without it knowing, or would act on
// old entries.
//
// Each case uses a kernel, resets the heap by calling `initAllocator` or `initLegacyAllocator` again, and uses the
// kernel again. The suite runs each case in a process of its own, so no case sees the state another leaves behind. A
// *hold* is a token that keeps the Scheduler's event loop running; `pendingAsync` counts the live ones and
// `acquireSerial` all that were ever acquired. After a reset the Scheduler and `PlatformRuntime` drop what they kept of
// the old heap before they run anything new, so a case can run new Tasks then. The labels `RESET-02`, `RESET-03` and
// `RESET-12` only name the cases in failure messages.
//
// What each case checks after the reset:
//
//   time-effects-scanner
//       After `onEffects` is given the same `Time.every` interval as before the reset, the scanner "time-effects" is
//       registered and at least one hold has been acquired, as scheduling a tick does. It guards against two faults: a
//       scanner registered only once in the process, and an old entry for the interval that makes the manager take its
//       tick as already scheduled.
//   http-effects-scanner
//       After a request Task is made, the scanner "http-effects" is registered. It guards against a scanner registered
//       only once in the process, which would leave the routers and trackers of tracked requests unscanned.
//   mvar-scanner-and-old-mvars-gone
//       A read of an MVar filled before the reset does not succeed. Once a new MVar has been made, the scanner
//       "eco-mvar" is registered. A string put into the new MVar reads back intact after two minor collections and
//       further allocation. It guards against a scanner missing from the new root set, and against an old MVar that
//       still hands out a word of the dead heap.
//
// Among what is not tested: that a tick fires, that the Time and Http scanners visit the right words, how the read of
// the old MVar fails, and resuming a closure parked before the reset. The Time case needs the hooks of
// `ECO_TEST_HOOKS`, and fails in a build without them. The eco/system tables are tested in
// test/eco-system-core/HeapResetTest.cpp.

#include "HeapResetKernelStateTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../eco-kernel/src/eco-kernel/MVar.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/platform/PlatformRuntime.hpp"
#include "../../runtime/src/platform/Scheduler.hpp"
#include "../../runtime/src/platform/TaskBinding.hpp"
#include "platform/TestHooks.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern "C" void Eco_Kernel_register_all_gc_roots();
extern "C" void eco_register_time_effect_manager();
extern "C" Elm::HPtr Elm_Kernel_Http_toTask(Elm::HPtr router, Elm::HPtr resultToTask, Elm::HPtr request);

namespace {

using Elm::HPointer;
using Elm::Platform::Scheduler;
using Elm::Platform::detail::decodeBits;
using Elm::Platform::detail::encodeBits;

// ---- Running a Task to completion and reading its value -------------------------------------------------

/// The encoded value that the Task of the latest `runTask` succeeded with, or 0 if it has not succeeded. It is not a
/// root, so a collection may leave it stale.
uint64_t g_taskValue = 0;
/// Whether the Task of the latest `runTask` has succeeded.
bool g_taskDone = false;

/// Records `args[0]`, the value a Task succeeded with, in `g_taskValue`, sets `g_taskDone`, and returns a Task that
/// succeeds with Unit. It is the evaluator of the callback that `runTask` chains to its Task.
void* recordValueEval(void* args[]) {
    g_taskValue = reinterpret_cast<uint64_t>(args[0]);
    g_taskDone = true;
    return reinterpret_cast<void*>(encodeBits(Scheduler::instance().taskSucceed(Elm::alloc::unit())));
}

/// Runs `task` in a new process, drains the Scheduler's run queue, and returns the encoded value `task` succeeded with.
///
/// If `task` failed, or is still parked when the queue is empty, it returns 0 and leaves `g_taskDone` false. The word
/// is not rooted from the moment the value is recorded, so any later collection, even one before this function returns,
/// may leave it stale.
uint64_t runTask(HPointer task) {
    auto& s = Scheduler::instance();
    g_taskDone = false;
    g_taskValue = 0;
    HPointer cb = Elm::alloc::listNil();
    Elm::StackRootGuard g(&task, &cb);
    cb = Elm::alloc::allocClosure(&recordValueEval, 1);
    HPointer chained = s.taskAndThen(cb, task);
    (void)s.rawSpawn(chained);
    s.drain();
    return g_taskValue;
}

/// Returns whether a root scanner called `name` is in the calling thread's current root set.
bool hasScanner(const char* name) {
    for (const char* n : Elm::Allocator::instance().getRootSet().getExternalRootScannerNames()) {
        if (n != nullptr && std::strcmp(n, name) == 0) return true;
    }
    return false;
}

/// Returns the names of the root scanners in the calling thread's current root set, separated by commas, or "(none)".
/// A scanner without a name appears as "(null)".
std::string scannerNames() {
    std::string out;
    for (const char* n : Elm::Allocator::instance().getRootSet().getExternalRootScannerNames()) {
        if (!out.empty()) out += ",";
        out += n ? n : "(null)";
    }
    return out.empty() ? std::string("(none)") : out;
}

/// Returns whether `tag` is the tag of one of the forms a String has in the heap.
bool isStringTag(unsigned tag) {
    return tag == Elm::Tag_String || tag == Elm::Tag_StringRope || tag == Elm::Tag_StringSlice ||
           tag == Elm::Tag_StringUtf8View || tag == Elm::Tag_StringUtf8Leaf || tag == Elm::Tag_LargeStringHeader;
}

// ---- The Time manager after a reset ------------------------------------------------------------------------

/// Returns Unit, ignoring its argument. It is the evaluator of the tagger in the test's subscription.
void* ignoreEval(void*[]) {
    return reinterpret_cast<void*>(encodeBits(Elm::alloc::unit()));
}

/// Calls the registered Time manager's `onEffects` with one subscription, `Time.every 1.0e9 tagger`.
///
/// The interval is over eleven days, so no tick fires during the test. The router is Unit, since only a tick would use
/// it. Fails the test if no Time manager is registered, or if the build has no test hooks.
void timeOnEffectsEvery1e9() {
#if ECO_TEST_HOOKS
    const auto* info = Elm::Platform::PlatformRuntime::instance().findManagerForTest("Time");
    TEST_ASSERT(info != nullptr);
    HPointer tagger = Elm::alloc::listNil(), sub = Elm::alloc::listNil(), subs = Elm::alloc::listNil();
    Elm::StackRootGuard g({&tagger, &sub, &subs});
    tagger = Elm::alloc::allocClosure(&ignoreEval, 1);
    // An `Every` value, in the layout the Time kernel gives it: constructor 0, a raw Float interval and a boxed tagger.
    std::vector<Elm::Unboxable> values(2);
    values[0].f = 1.0e9;
    values[1].p = tagger;
    sub = Elm::alloc::custom(0, values, 0b10);
    subs = Elm::alloc::cons(Elm::alloc::boxed(sub), Elm::alloc::listNil(), true);
    HPointer router = Elm::alloc::unit();
    (void)Scheduler::callClosure4(decodeBits(info->onEffects), router, Elm::alloc::listNil(), subs,
                                  Elm::alloc::listNil());
#else
    TEST_FAIL("RESET-02 needs ECO_TEST_HOOKS (PlatformRuntime::findManagerForTest)");
#endif
}

/// Checks that after a reset the scanner "time-effects" is registered once `onEffects` has been called, and that the
/// call acquires a hold, although the same interval was subscribed before the reset.
///
/// Before the reset it checks that the scanner is registered and that the first tick's hold is the only one live. The
/// failure message says "want 1", but any number of new holds above 0 passes.
void testTimeScannerAfterReset() {
    initAllocator();
    auto& s = Scheduler::instance();
    eco_register_time_effect_manager();
    timeOnEffectsEvery1e9();
    TEST_ASSERT(hasScanner("time-effects"));
    TEST_ASSERT(s.pendingAsync() == 1);

    initAllocator();                     // The heap reset.
    eco_register_time_effect_manager();  // Managers are dropped after a reset: their closures were in the old heap.
    const uint64_t serialBefore = s.acquireSerial();
    timeOnEffectsEvery1e9();
    const uint64_t acquired = s.acquireSerial() - serialBefore;
    const bool scanner = hasScanner("time-effects");
    const bool defect = !scanner || acquired == 0;
    if (defect)
        TEST_FAIL(std::string("RESET-02: after the reset: time-effects scanner ") + (scanner ? "present" : "absent") +
                  " (scanners: " + scannerNames() + "); holds acquired by the post-reset onEffects: " +
                  std::to_string(acquired) + " (want 1, a fresh tick); pendingAsync " +
                  std::to_string(s.pendingAsync()));
}

// ---- The Http kernel after a reset -------------------------------------------------------------------------

/// Makes an Http request Task and drops it without running it. Making one is enough for the kernel to register its
/// scanner. It only stores the three arguments, so Unit stands in for each.
void makeHttpTask() {
    const Elm::HPtr u = Elm::HPtr::fromBits(encodeBits(Elm::alloc::unit()));
    (void)Elm_Kernel_Http_toTask(u, u, u);
}

/// Checks that making a request Task registers the scanner "http-effects", both on the first heap and after a reset.
void testHttpScannerAfterReset() {
    initAllocator();
    (void)Scheduler::instance();
    makeHttpTask();
    TEST_ASSERT(hasScanner("http-effects"));

    initAllocator();   // The heap reset.
    (void)Scheduler::instance();
    makeHttpTask();
    if (!hasScanner("http-effects"))
        TEST_FAIL("RESET-12: after the reset no http-effects scanner on the new RootSet (scanners: " +
                  scannerNames() + ")");
}

// ---- MVars after a reset -----------------------------------------------------------------------------------

namespace MVar = Eco::Kernel::MVar;

/// Checks that after a reset an MVar of the old heap cannot be read, that the scanner "eco-mvar" is registered by the
/// time a new MVar has been made, and that a string in the new MVar survives two minor collections.
///
/// Before the reset it checks that the scanner is registered and that the old MVar can be read, so it was full. A read
/// that parked would also pass as "gone", because only success is noticed. It uses the semi-space nursery, whose minor
/// collections move small live objects such as that string, so a word that the collector did not update would be stale.
void testMVarAfterReset() {
    Elm::Allocator& a0 = initLegacyAllocator();
    (void)a0;
    (void)Scheduler::instance();
    Eco_Kernel_register_all_gc_roots();
    const int64_t oldId = MVar::newEmpty();
    {
        HPointer str = Elm::alloc::allocStringFromUTF8("old");
        Elm::StackRootGuard g(&str);
        (void)runTask(decodeBits(MVar::put(static_cast<uint64_t>(oldId), encodeBits(str), 0)));
        TEST_ASSERT(g_taskDone);
    }
    TEST_ASSERT(hasScanner("eco-mvar"));
    (void)runTask(decodeBits(MVar::read(static_cast<uint64_t>(oldId))));
    TEST_ASSERT(g_taskDone);

    // The heap reset. `Eco_Kernel_register_all_gc_roots` is deliberately not called again: the MVar kernel must
    // register its scanner by itself.
    Elm::Allocator& alloc = initLegacyAllocator();
    (void)Scheduler::instance();

    // The read should fail, and then the callback that sets `g_taskDone` does not run.
    (void)runTask(decodeBits(MVar::read(static_cast<uint64_t>(oldId))));
    const bool oldStillThere = g_taskDone;

    const int64_t id = MVar::newEmpty();
    const bool scanner = hasScanner("eco-mvar");
    {
        HPointer str = Elm::alloc::allocStringFromUTF8("x");
        Elm::StackRootGuard g(&str);
        (void)runTask(decodeBits(MVar::put(static_cast<uint64_t>(id), encodeBits(str), 0)));
        TEST_ASSERT(g_taskDone);
    }
    alloc.minorGC();
    alloc.minorGC();
    // Garbage, meant to overwrite the place where the string was, so that a stale word would not still find an "x".
    for (int j = 0; j < 4096; j++) (void)Elm::alloc::allocInt(-1);
    const uint64_t got = runTask(decodeBits(MVar::read(static_cast<uint64_t>(id))));
    TEST_ASSERT(g_taskDone);
    std::string what;
    bool intact = false;
    void* obj = alloc.resolve(decodeBits(got));
    if (obj == nullptr) {
        what = "the MVar's word no longer resolves";
    } else if (!isStringTag(Elm::getHeader(obj)->tag)) {
        what = "the MVar's word now points at an object with tag " + std::to_string(Elm::getHeader(obj)->tag);
    } else {
        std::string text = Elm::StringOps::toStdString(obj);
        intact = text == "x";
        what = "the MVar's string reads \"" + text + "\"";
    }
    if (oldStillThere || !scanner || !intact)
        TEST_FAIL(std::string("RESET-03: after the reset: old MVar ") + (oldStillThere ? "still readable" : "gone") +
                  "; eco-mvar scanner " + (scanner ? "present" : "absent") + " (scanners: " + scannerNames() +
                  "); " + what + " after two minor GCs and garbage");
}

}  // namespace

void registerHeapResetKernelStateTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("heap-reset/time-effects-scanner", testTimeScannerAfterReset));
    suite.add(Testing::TestCase("heap-reset/http-effects-scanner", testHttpScannerAfterReset));
    suite.add(Testing::TestCase("heap-reset/mvar-scanner-and-old-mvars-gone", testMVarAfterReset));
}
