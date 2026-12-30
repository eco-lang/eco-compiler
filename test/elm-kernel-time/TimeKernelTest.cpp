// The collector may move any nursery object when a collection runs, and C++ code that keeps an object's old address
// across one may read whatever is put there next. The `Time` effect manager, which runs `Time.every` subscriptions,
// holds heap words across allocations, among other places when it registers itself, and when a tick (one firing of an
// interval) calls the program's taggers, the functions of type `Posix -> msg`. A program need not collect at just those
// allocations, so without these tests a missing root there could go unnoticed.
//
// Each test is a scenario that runs in a process of its own. The scenario makes a minor collection, one of the
// nursery, happen at one chosen allocation. During that collection an extra root scanner fills the object's old copy
// with 0xDD, once the roots known to the collector have been updated, so code that still holds the old address does not
// find the object there. The scenario then checks that the collection ran and that the old copy was overwritten. If
// not, it reports that it never reached the case, which fails the test but is not taken for the fault itself.
//
// Each scenario runs twice: on the nursery the process gets by default, normally the region nursery, and with a
// configuration that asks for the semi-space nursery and one minor-collection thread.
//
// What the tests check:
//
// - tick-tagger-across-minor: a tick's first allocation collects, after the tick has read the subscription's tagger
//   and before it applies it. The tagger must be called exactly once, and the program must get exactly one message. The
//   fault is a tick that copies the encoded words out of the manager's table and roots them only after allocating.
// - register-across-minor: the second closure allocation in `eco_register_time_effect_manager` collects. The
//   registered `init` word must not hold the first closure's old address, and `setupEffects`, which calls `init`, must
//   return. The fault is a registration that keeps the closures in unrooted locals. This test needs a build with
//   `ECO_TEST_HOOKS` and fails without it.
//
// Among what is not tested: the rooting of the router in a tick, whose old copy the scanner does not overwrite, so that
// a fault there can go unnoticed; a tick with several taggers, or a collection at any later allocation in a tick; the
// rooting of the other three closures of the registration; the manager's `onEffects` and `subMap` functions under a
// collection; and the time in the `Posix` that the tagger is given.

#include "TimeKernelTest.hpp"

#include "KernelExports.h"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/NurserySpace.hpp"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/PlatformRuntime.hpp"
#include "platform/Scheduler.hpp"
#include "platform/TestHooks.hpp"
#include "platform/TimerService.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

using namespace Elm;
using Elm::Platform::PlatformRuntime;
using Elm::Platform::Scheduler;
using Elm::Platform::TimerService;

namespace {

/// Returns the bits of `h` as an integer, the encoded form that kernel functions and the manager's records use.
uint64_t enc(HPointer h) {
    union { HPointer hp; uint64_t v; } u;
    u.hp = h;
    return u.v;
}
/// Returns the `HPointer` whose bits are `v`.
HPointer dec(uint64_t v) {
    union { HPointer hp; uint64_t v; } u;
    u.v = v;
    return u.hp;
}

/// Sets up this thread's heap and the scheduler for a scenario. With `ECO_TIME_TEST_LEGACY=1` in the environment the
/// heap is configured with the semi-space nursery and one minor-collection thread, and otherwise as `initTimeRuntime`
/// does it. The allocator's own environment variables override either configuration.
void initScenarioRuntime() {
    const char* legacy = std::getenv("ECO_TIME_TEST_LEGACY");
    if (legacy && std::strcmp(legacy, "1") == 0) {
        HeapConfig cfg;
        cfg.nursery_regions = 0;
        cfg.gc_minor_threads = 1;
        auto& a = Allocator::instance();
        a.initialize(cfg);
        a.initThread();
        (void)Scheduler::instance();
    } else {
        initTimeRuntime();
    }
}

// The exit statuses of the scenarios, which `runGuard` tells apart.

/// The exit status of a scenario that reached its case and found the manager correct.
constexpr int kOk = 0;
/// The exit status of a scenario that saw the fault. The fault can also show as a crash.
constexpr int kDefect = 3;
/// The exit status of a scenario that did not reach its case, for example because no collection ran at the chosen
/// allocation. It says nothing about the fault, and the test fails.
constexpr int kPrecondition = 4;

// What the scanner of `registerPoisonScanner` does. These are globals because the scanner stays registered after the
// scenario function returns.

/// The start of the old copy to overwrite. Set it before arming.
void* g_poisonAddr = nullptr;
/// The size of the old copy in bytes.
size_t g_poisonBytes = 0;
/// Whether the next scan of the roots overwrites the old copy. The scanner clears it, so it overwrites only once.
bool g_poisonArmed = false;
/// Whether the old copy has been overwritten.
bool g_poisonFired = false;

/// Registers, under `name`, a root scanner that fills the `g_poisonBytes` bytes at `g_poisonAddr` with 0xDD the first
/// time the roots are scanned while `g_poisonArmed` is set. It reports no roots. `name` must have static lifetime.
///
/// A minor collection calls the scanners in the order they were registered, after it has gone through its other roots.
/// So an object that a root or an earlier scanner refers to has been copied by then. The fields of the copies are
/// followed only afterwards, and overwriting the old copy destroys its forwarding address, so no live heap object may
/// refer to the object.
void registerPoisonScanner(const char* name) {
    Allocator::instance().getRootSet().addExternalRootScanner(
        [](RootSet::EvacuateFn) {
            if (!g_poisonArmed) return;
            g_poisonArmed = false;
            g_poisonFired = true;
            std::memset(g_poisonAddr, 0xDD, g_poisonBytes);
        },
        name);
}

// ---- A tick whose first allocation collects ---------------------------------

/// How often `countingTagger` has been called.
int g_taggerCalls = 0;
/// How many messages `recordingSendToApp` has been given.
int g_appMsgs = 0;

/// Stands in for the program's tagger: counts the call and returns the `Posix` it is given as the message.
void* countingTagger(void* args[]) {
    ++g_taggerCalls;
    return args[0];
}

/// Stands in for the program's sendToApp closure: counts the message, without looking at it, and returns `()`.
void* recordingSendToApp(void* args[]) {
    (void)args;
    ++g_appMsgs;
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Runs one tick of `Time.every 50 tagger` whose first allocation collects, and returns the scenario's exit status.
///
/// The tick is taken from the scheduler before it runs and is called directly, so the collection can be made due just
/// before it. Its first allocation is the `Task.succeed ()` it returns, made after it has read the tagger's word from
/// the manager's table and before it applies the tagger.
///
/// Returns `kOk` if the tagger was then called once and one message was sent, and `kDefect` for any other counts.
/// Returns `kPrecondition` if no tick came, or if no collection ran during it that moved the tagger and overwrote the
/// old copy.
int scenarioTickTaggerAcrossMinor() {
    initScenarioRuntime();
    auto& a = Allocator::instance();
    auto& sched = Scheduler::instance();
    auto& pr = PlatformRuntime::instance();
    NurserySpace* nursery = AllocatorTestAccess::getNursery(a);

    eco_register_time_effect_manager();
    HPointer sendToApp = alloc::allocClosure(recordingSendToApp, 1);
    (void)pr.setupEffects(sendToApp);
    sched.drain();

    // Rooted until after the tick, so that the check there can see whether the collection moved it.
    HPointer tagger = alloc::allocClosure(countingTagger, 1);
    a.getRootSet().addRoot(&tagger);
    {
        HPointer home = alloc::allocStringFromUTF8("Time");
        StackRootGuard hg(&home);
        HPointer sub = dec(Elm_Kernel_Time_setInterval(50.0, HPtr::fromBits(enc(tagger))).toBits());
        HPointer leaf = dec(Elm_Kernel_Platform_leaf(HPtr::fromBits(enc(home)), HPtr::fromBits(enc(sub))).toBits());
        pr.enqueueEffects(alloc::listNil(), leaf);
    }
    sched.drain();

    // No event loop runs here, so nothing else takes the timer's token.
    uint64_t token = 0;
    bool popped = false;
    for (int i = 0; i < 400 && !popped; ++i) {
        popped = TimerService::instance().tryPopReadyToken(token);
        if (!popped) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!popped) {
        std::fprintf(stderr, "precondition: no tick timer fired within 2 s\n");
        return kPrecondition;
    }
    HPointer tick = sched.takePendingResume(token);
    if (alloc::isNil(tick)) {
        std::fprintf(stderr, "precondition: no closure parked under the tick's token\n");
        return kPrecondition;
    }
    StackRootGuard tg(&tick);

    void* orig = a.resolve(tagger);
    if (!orig || !NurserySpaceTestAccess::contains(*nursery, orig)) {
        std::fprintf(stderr, "precondition: the tagger is not in the nursery before the tick\n");
        return kPrecondition;
    }
    g_poisonAddr = orig;
    g_poisonBytes = sizeof(Closure) + sizeof(Unboxable);
    g_poisonArmed = true;
    registerPoisonScanner("TIME-01.poison");

    const uint64_t seq0 = nursery->minorSeq();
    if (!nursery->requestMinor()) {
        std::fprintf(stderr, "precondition: requestMinor refused\n");
        return kPrecondition;
    }
    uint64_t arg = enc(alloc::unit());
    (void)eco_apply_closure(HPtr::fromBits(enc(tick)), &arg, 1);

    const uint64_t minors = nursery->minorSeq() - seq0;
    const bool moved = a.resolve(tagger) != orig;
    std::printf("TIME-01 tick: minors %llu, tagger moved %d, poisoned %d, tagger calls %d, app messages %d\n",
                static_cast<unsigned long long>(minors), moved ? 1 : 0, g_poisonFired ? 1 : 0,
                g_taggerCalls, g_appMsgs);
    std::fflush(stdout);
    a.getRootSet().removeRoot(&tagger);
    if (minors < 1 || !moved || !g_poisonFired) {
        std::fprintf(stderr, "precondition: the forced minor did not run inside the tick or did not move the tagger\n");
        return kPrecondition;
    }
    return (g_taggerCalls == 1 && g_appMsgs == 1) ? kOk : kDefect;
}

// ---- A registration whose second allocation collects ------------------------

/// Registers the manager so that its second closure allocation collects, starts it, and returns the scenario's exit
/// status.
///
/// The nursery's limit is lowered until exactly one closure of no arguments fits. The first closure that
/// `eco_register_time_effect_manager` allocates, `init`, therefore lands at the bump pointer, and the second finds no
/// room.
///
/// Returns `kDefect` if the registered `init` word still holds the address of `init`'s old copy, and `kOk` if not. In
/// both cases `setupEffects`, which uses that word, has returned; with the stale word it may crash instead. Whether the
/// manager got a correct state is not checked. Returns `kPrecondition` if the registration did not run exactly one
/// minor collection, if the old copy was not overwritten, or if the build has no `ECO_TEST_HOOKS`, without which the
/// registered word cannot be read.
int scenarioRegisterAcrossMinor() {
    initScenarioRuntime();
    auto& a = Allocator::instance();
    auto& pr = PlatformRuntime::instance();
    NurserySpace* nursery = AllocatorTestAccess::getNursery(a);

    // The size of a closure that takes no arguments, which has no value slots.
    const size_t initBytes = (sizeof(Closure) + 7) & ~size_t(7);
    NurserySpace::NurseryBump* bump = nursery->bumpState();
    char* orig = bump->ptr;
    if (bump->end < bump->ptr + 4 * initBytes) {
        std::fprintf(stderr, "precondition: nursery nearly full at start\n");
        return kPrecondition;
    }
    g_poisonAddr = orig;
    g_poisonBytes = initBytes;
    g_poisonArmed = true;
    registerPoisonScanner("TIME-NEW-1.poison");

    const uint64_t seq0 = nursery->minorSeq();
    bump->end = bump->ptr + initBytes;
    eco_register_time_effect_manager();
    const uint64_t minors = nursery->minorSeq() - seq0;

#if ECO_TEST_HOOKS
    const PlatformRuntime::ManagerInfo* info = pr.findManagerForTest("Time");
    if (!info) {
        std::fprintf(stderr, "precondition: no Time manager registered\n");
        return kPrecondition;
    }
    void* initAddr = AllocatorTestAccess::fromPointer(dec(info->init));
    const bool stale = initAddr == orig;
    std::printf("TIME-NEW-1 register: minors %llu, poisoned %d, init at bump start %d\n",
                static_cast<unsigned long long>(minors), g_poisonFired ? 1 : 0, stale ? 1 : 0);
    std::fflush(stdout);
    if (minors != 1 || !g_poisonFired) {
        std::fprintf(stderr, "precondition: registration did not run exactly one minor (ran %llu)\n",
                     static_cast<unsigned long long>(minors));
        return kPrecondition;
    }
    // Starts the manager even if the word is stale, so that the output shows whether `setupEffects` returns.
    HPointer sendToApp = alloc::allocClosure(recordingSendToApp, 1);
    (void)pr.setupEffects(sendToApp);
    Scheduler::instance().drain();
    std::printf("TIME-NEW-1 setupEffects returned\n");
    return stale ? kDefect : kOk;
#else
    (void)pr;
    (void)minors;
    std::fprintf(stderr, "precondition: built without ECO_TEST_HOOKS (findManagerForTest)\n");
    return kPrecondition;
#endif
}

// ---- The checks in the parent process ---------------------------------------

/// Runs `scenario` in a child process and counts a failed check if it saw the fault, did not reach its case, ended
/// with any other status but `kOk`, or could not be started.
///
/// A child that a signal ends, or that is killed because it has not finished after 30 seconds, counts as having seen
/// the fault, wherever in the scenario that happens. `id` labels that failure, and the message includes what the child
/// printed. `legacy` runs the child with `ECO_TIME_TEST_LEGACY=1`; otherwise it gets this process's environment
/// unchanged.
void runGuard(const char* id, const char* scenario, bool legacy) {
    std::printf("%s (%s nursery)\n", scenario, legacy ? "legacy" : "default");
    std::fflush(stdout);
    ChildScenario::ChildRun r = legacy ? ChildScenario::runChildScenario(scenario, {{"ECO_TIME_TEST_LEGACY", "1"}}, 30000)
                        : ChildScenario::runChildScenario(scenario, {}, 30000);
    const std::string how = r.describe() + "; stdout: " + r.out + "; stderr: " + r.err;
    CHECK_MSG(r.started, how);
    CHECK_MSG(!(r.exited && r.exitCode == kPrecondition), "did not reach the buggy code: " + how);
    CHECK_MSG(!(r.exited && r.exitCode != kOk && r.exitCode != kDefect && r.exitCode != kPrecondition),
              "unexpected exit: " + how);
    if (r.exited && r.exitCode == kPrecondition) return;
    const bool defect = r.crashed() || (r.exited && r.exitCode == kDefect);
    CHECK_MSG(!defect, std::string(id) + ": " + how);
}

/// Runs the tick scenario on each of the two nurseries.
void testTickTaggerAcrossMinor() {
    runGuard("TIME-01", "time/tick-tagger-across-minor", false);
    runGuard("TIME-01", "time/tick-tagger-across-minor", true);
}

/// Runs the registration scenario on each of the two nurseries.
void testRegisterAcrossMinor() {
    runGuard("TIME-NEW-1", "time/register-across-minor", false);
    runGuard("TIME-NEW-1", "time/register-across-minor", true);
}

}  // namespace

void runTimeKernelTests() {
    testTickTaggerAcrossMinor();
    testRegisterAcrossMinor();
}

void registerTimeKernelScenarios() {
    ChildScenario::add("time/tick-tagger-across-minor", scenarioTickTaggerAcrossMinor);
    ChildScenario::add("time/register-across-minor", scenarioRegisterAcrossMinor);
}
