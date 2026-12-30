// `eco_register_task_effect_manager`, the *registrar*, allocates four closures and then hands their words to
// `PlatformRuntime` as the `Task` effect manager. Allocating a closure may run a *minor collection*, a collection of
// the *nursery*, where new objects are normally placed, and that may move objects still in use. The registrar must
// therefore *root* each closure before it allocates the next, so that the collector keeps it alive and corrects the
// registrar's word for it. An unrooted one would be registered under the address it had before the collection, where it
// no longer is. The fault shows only when a collection falls between two of these allocations, so without this test it
// could go unnoticed.
//
// The fixture is a fresh heap, whose nursery allocates by moving a pointer up to a limit. The test lowers the limit
// until just one closure without arguments fits. The registrar's first closure, `init`, then fits, and its second,
// `onEffects`, does not, so the collection runs between the two.
//
// The tests establish that:
//
// - on a heap with the semi-space ("legacy") nursery, the registration runs one minor collection, and the word
//   registered for `init` does not hold the address `init` was allocated at;
// - the same holds on a heap with the default region nursery.
//
// Each first runs a control: a closure that is certainly rooted must move in a collection forced the same way.
// Otherwise an unchanged address would not show a missing root.
//
// The tests need `ECO_TEST_HOOKS`, for `PlatformRuntime::findManagerForTest`. In a build without it none is registered.
//
// Among what is not tested: the rooting of the `onEffects`, `onSelfMsg` and `cmdMap` closures, which are allocated
// after the collection; what the registered `init` word refers to, beyond its not being the old address; and whether
// the manager works.

#include "TaskEffectManagerTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "platform/PlatformRuntime.hpp"
#include "platform/TestHooks.hpp"

#include <cstdint>
#include <cstring>
#include <string>

extern "C" void eco_register_task_effect_manager();

using namespace Elm;

namespace {

#if ECO_TEST_HOOKS

/// Returns the `HPointer` whose 64 bits are `w`. `ManagerInfo` holds its closures as such words.
HPointer wordToHP(uint64_t w) {
    HPointer h;
    std::memcpy(&h, &w, sizeof h);
    return h;
}

/// Stands in as the evaluator of the closures this file allocates, none of which is called.
void* dummyEval(void**) { return nullptr; }

/// Registers the `Task` manager on the heap of `a` so that a minor collection runs between the registrar's first and
/// second closure allocations, and fails the test if the registered `init` word still holds the address `init` was
/// allocated at. `mode` names the kind of nursery in the failure messages.
///
/// It also fails if a rooted closure does not move in a collection forced the same way, or if the registration does not
/// run exactly one minor collection. That `init` was allocated before the collection is not checked separately: it
/// follows from the limit, which leaves room for a closure of the size measured at the start.
///
/// `a` must have a heap for the calling thread. The manager is registered a second time before the function returns
/// or reports a stale `init` word.
void taskRegistrarMinorAfterInit(Allocator& a, const char* mode) {
    auto& pr = Platform::PlatformRuntime::instance();
    NurserySpace* nursery = AllocatorTestAccess::getNursery(a);
    TEST_ASSERT(nursery != nullptr);
    NurserySpace::NurseryBump* bump = nursery->bumpState();

    // Measured, not computed, so that it is what the allocator takes for the registrar's `init`, also of arity 0.
    char* before = bump->ptr;
    (void)alloc::allocClosure(dummyEval, 0);
    const size_t closure0 = static_cast<size_t>(bump->ptr - before);
    TEST_ASSERT(closure0 > 0 && closure0 < 256);

    // The control. If a rooted closure could stay where it was, the address comparison at the end would prove nothing.
    if (bump->end < bump->ptr + 4096) a.minorGC();
    {
        char* const at = bump->ptr;
        bump->end = bump->ptr + closure0;
        const uint64_t s0 = nursery->minorSeq();
        HPointer rooted = alloc::allocClosure(dummyEval, 0);
        Elm::StackRootGuard g(&rooted);
        (void)alloc::allocClosure(dummyEval, 4);
        if (nursery->minorSeq() != s0 + 1 || a.resolve(rooted) == static_cast<void*>(at)) {
            TEST_FAIL(std::string("TASK-01 (") + mode + "): control: a rooted closure did not move across the minor");
        }
    }

    if (bump->end < bump->ptr + 4096) a.minorGC();
    TEST_ASSERT(bump->end >= bump->ptr + closure0);
    char* const initAt = bump->ptr;
    bump->end = bump->ptr + closure0;
    const uint64_t seq0 = nursery->minorSeq();

    eco_register_task_effect_manager();

    const uint64_t seq1 = nursery->minorSeq();
    const Platform::PlatformRuntime::ManagerInfo* info = pr.findManagerForTest("Task");
    TEST_ASSERT(info != nullptr);
    void* initObj = a.resolve(wordToHP(info->init));
    void* onEffectsObj = a.resolve(wordToHP(info->onEffects));

    // Preconditions, reported apart from the fault. The second does not show when the collection ran: an object
    // allocated after it can reuse an old address.
    if (seq1 != seq0 + 1) {
        TEST_FAIL(std::string("TASK-01 (") + mode + "): expected exactly one minor during registration, saw " +
                  std::to_string(seq1 - seq0));
    }
    if (onEffectsObj == static_cast<void*>(initAt)) {
        TEST_FAIL(std::string("TASK-01 (") + mode + "): the collection did not fall after the first closure");
    }

    // Only a word that was not a root during the collection still holds the old address.
    const bool defect = initObj == static_cast<void*>(initAt);
    const std::string how = std::string(mode) + ": init word -> " +
                            std::to_string(reinterpret_cast<uintptr_t>(initObj)) +
                            ", pre-collection address " + std::to_string(reinterpret_cast<uintptr_t>(initAt)) +
                            ", tag at word " + std::to_string(getHeader(initObj)->tag);

    // Replaces the registered words before a stale one is reported. It must not stay, because `PlatformRuntime` gives
    // its registered words to a later collection as roots. None is due here: the last one restored the limit.
    eco_register_task_effect_manager();

    if (defect) TEST_FAIL("TASK-01 " + how);
}

/// Runs the scenario on a semi-space nursery, configured to collect with one thread.
void testTaskRegistrarLegacy() {
    HeapConfig cfg;
    cfg.gc_minor_threads = 1;
    taskRegistrarMinorAfterInit(initLegacyAllocator(cfg), "legacy nursery");
}

/// Runs the scenario on a region nursery.
void testTaskRegistrarRegion() { taskRegistrarMinorAfterInit(initAllocator(), "region nursery"); }

#endif  // ECO_TEST_HOOKS

}  // namespace

void registerTaskEffectManagerTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if ECO_TEST_HOOKS
    suite.add(Testing::TestCase("task-effect-manager/closures-rooted-across-a-minor (legacy nursery)",
                                testTaskRegistrarLegacy));
    suite.add(Testing::TestCase("task-effect-manager/closures-rooted-across-a-minor (region nursery)",
                                testTaskRegistrarRegion));
#else
    (void)suite;
#endif
}
