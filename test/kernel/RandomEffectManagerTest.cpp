// The Random effect manager, `RandomEffectManager.cpp`, holds references to Elm values while it calls closures and
// allocates. Each of those may run a *minor collection*, which moves the objects in the nursery, so the manager must
// *root* what it still needs. A missing root shows only when a collection falls at the right place. These tests make one
// fall at those places.
//
// The tests establish, on a semi-space ("legacy") nursery and on the default region nursery, that:
//
// - each of the registrar's closures is rooted while the next is allocated;
// - `onEffects` gives the program the value of each command, the last command first, and each generator the seed that
//   the one before it returned, when every generator and every delivery to the program runs a collection;
// - the same holds for commands made by `cmdMap`, when its first allocation runs a collection and so does the function
//   it is given, which takes a raw Int.
//
// Each forced collection is checked to move an object that was new before it. Otherwise the right results would not show
// that the manager's roots were needed. An object that has survived some collections is moved no more, so the closures
// that stand in for Elm code collect before they make their results, which are then new when the manager gets them.
//
// The tests need `ECO_TEST_HOOKS`, for `PlatformRuntime::findManagerForTest`. In a build without it none is registered.
//
// Not tested here: `init`, which reads the clock, and the arithmetic of the seeds, which RandomEffectManager.cpp checks
// when it is compiled. The programs in test/elm-random test the manager as a whole.

#include "RandomEffectManagerTest.hpp"

#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "platform/ClosureCall.hpp"
#include "platform/PlatformRuntime.hpp"
#include "platform/TestHooks.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

extern "C" void eco_register_random_effect_manager();

using namespace Elm;
using namespace Elm::alloc;
using namespace Elm::Platform;

namespace {

#if ECO_TEST_HOOKS

/// The messages the program was given, in order: the number of the command, and the state of the seed its generator
/// was called with.
std::vector<std::pair<i64, i64>> g_delivered;

/// How many collections `collect` ran in which a new, rooted object did not move.
int g_unmoved = 0;

/// Returns the `HPointer` whose 64 bits are `w`. Closures' arguments and `ManagerInfo` hold them as such words.
HPointer wordToHP(uint64_t w) {
    HPointer h;
    std::memcpy(&h, &w, sizeof h);
    return h;
}

/// Returns argument `i` of an evaluator as an `HPointer`.
HPointer argHP(void* args[], int i) { return wordToHP(reinterpret_cast<uint64_t>(args[i])); }

/// Returns `h` as an evaluator returns it.
void* result(HPointer h) {
    void* w;
    std::memcpy(&w, &h, sizeof w);
    return w;
}

/// Returns field `i` of the Custom `h`, which must be an Int.
i64 intField(HPointer h, int i) { return static_cast<Custom*>(Allocator::instance().resolve(h))->values[i].i; }

/// Returns a new Custom with the two Ints `a` and `b`. It is the shape of a `Seed`, and of the messages here.
HPointer intPair(i64 a, i64 b) { return custom(0, {unboxedInt(a), unboxedInt(b)}, 0b0101); }

/// Runs a minor collection, and counts it in `g_unmoved` if a new object did not move. Then allocates until two more
/// have run, so that the memory the moved objects left is written over: a stale word would otherwise still find their
/// old contents there. The caller must have rooted what it still needs.
void collect() {
    Allocator& a = Allocator::instance();
    HPointer probe = intPair(0, 0);
    Elm::StackRootGuard guard(&probe);
    void* const before = a.resolve(probe);
    a.minorGC();
    if (a.resolve(probe) == before) ++g_unmoved;
    const NurserySpace* nursery = AllocatorTestAccess::getNursery(a);
    for (const uint64_t last = nursery->minorSeq() + 2; nursery->minorSeq() < last;) (void)intPair(-1, -1);
}

/// Stands in for a generator function. `args[0]` is an `intPair` with the command's number, `args[1]` the seed. Returns
/// the message `(number, state)` and the seed with the next state, after a collection.
void* generateMessage(void* args[]) {
    HPointer number = argHP(args, 0);
    HPointer seed = argHP(args, 1);
    Elm::StackRootGuard guard(&number, &seed);
    collect();
    HPointer msg = intPair(intField(number, 0), intField(seed, 0));
    Elm::StackRootGuard msgGuard(&msg);
    HPointer next = intPair(intField(seed, 0) + 1, intField(seed, 1));
    return result(tuple2(boxed(msg), boxed(next), 0));
}

/// Stands in for a generator function as `generateMessage` does, but its value is the raw Int `number * 1000 + state`.
void* generateInt(void* args[]) {
    HPointer number = argHP(args, 0);
    HPointer seed = argHP(args, 1);
    Elm::StackRootGuard guard(&number, &seed);
    collect();
    const i64 value = intField(number, 0) * 1000 + intField(seed, 0);
    HPointer next = intPair(intField(seed, 0) + 1, intField(seed, 1));
    return result(tuple2(unboxedInt(value), boxed(next), PK_Int));
}

/// Stands in for the function given to `Cmd.map`. `args[0]` is the raw Int of `generateInt`. Returns the message
/// `(number, state)`, after a collection.
void* intToMessage(void* args[]) {
    const i64 value = static_cast<i64>(reinterpret_cast<intptr_t>(args[0]));
    collect();
    return result(intPair(value / 1000, value % 1000));
}

/// Stands in for the program's sendToApp closure: records the message in `args[0]`, then collects.
void* recordMessage(void* args[]) {
    const HPointer msg = argHP(args, 0);
    g_delivered.emplace_back(intField(msg, 0), intField(msg, 1));
    collect();
    return result(unit());
}

/// Returns the command `Generate (Generator f)`, where `f` is `evaluator` with the command's number applied.
HPointer makeCommand(EvalFunction evaluator, i64 number) {
    HPointer captured = intPair(number, 0);
    Elm::StackRootGuard guard(&captured);
    HPointer f = allocClosure(evaluator, 2);
    closureCapture(Allocator::instance().resolve(f), boxed(captured), true);
    return custom1(0, boxed(custom1(0, boxed(f), PK_Boxed)), PK_Boxed);
}

/// Hands three commands, numbered 1 to 3, to `onEffects` with a seed of state 7, and checks what the program is given
/// and the seed the manager keeps. With `mapped`, the commands are made by `cmdMap` from generators of raw Ints.
void onEffectsAcrossMinors(bool mapped) {
    g_delivered.clear();
    g_unmoved = 0;
    eco_register_random_effect_manager();
    // The words in `info` are roots, so they are read again before each use.
    const PlatformRuntime::ManagerInfo* info = PlatformRuntime::instance().findManagerForTest("Random");
    TEST_ASSERT(info != nullptr);

    RootedSlots commands;
    for (i64 number = 1; number <= 3; ++number) {
        HPointer cmd = makeCommand(mapped ? generateInt : generateMessage, number);
        if (mapped) {
            Elm::StackRootGuard cmdGuard(&cmd);
            HPointer mapper = allocClosure(intToMessage, 1);
            setClosureParamKind(Allocator::instance().resolve(mapper), 0, PK_Int);
            // Leaves no room, so that the first allocation in `cmdMap` collects. Not for the last command: its closures
            // must still be new when `onEffects` runs its generator, which it does first, or they do not move then.
            if (number < 3) {
                NurserySpace::NurseryBump* bump = AllocatorTestAccess::getNursery(Allocator::instance())->bumpState();
                bump->end = bump->ptr;
            }
            const KSlot args[2] = {boxedSlot(mapper), boxedSlot(cmd)};
            cmd = callClosureBoxed(wordToHP(info->cmdMap), args, 2);
        }
        commands.push(cmd);
    }
    HPointer cmds = listFromPointers(commands);
    Elm::StackRootGuard cmdsGuard(&cmds);

    HPointer sendToApp = allocClosure(recordMessage, 1);
    Elm::StackRootGuard sendGuard(&sendToApp);
    HPointer router = custom(0, {boxed(sendToApp), unboxedInt(0)}, 0b0100);
    Elm::StackRootGuard routerGuard(&router);
    HPointer seed = intPair(7, 1);

    const KSlot args[4] = {boxedSlot(router), boxedSlot(cmds), boxedSlot(listNil()), boxedSlot(seed)};
    HPointer task = callClosureBoxed(wordToHP(info->onEffects), args, 4);

    TEST_ASSERT(g_unmoved == 0);
    const std::vector<std::pair<i64, i64>> want = {{3, 7}, {2, 8}, {1, 9}};
    TEST_ASSERT(g_delivered == want);
    const Task* t = static_cast<const Task*>(Allocator::instance().resolve(task));
    TEST_ASSERT(t->header.tag == Tag_Task && t->ctor == Task_Succeed);
    TEST_ASSERT(intField(t->value.p, 0) == 10 && intField(t->value.p, 1) == 1);
}

/// Stands in as the evaluator of closures that are not called.
void* dummyEval(void**) { return nullptr; }

/// Registers the manager so that a minor collection runs just after the registrar's closure number `n`, from 1 to 3,
/// and checks that no registered word up to that closure still holds the address the closure was allocated at.
///
/// The registrar allocates `init`, `onEffects`, `onSelfMsg` and `cmdMap`, in that order and nothing else. The nursery
/// allocates by moving a pointer up to a limit, so a limit that leaves room for `n` of them places the collection.
void registrarMinorAfter(Allocator& a, int n) {
    const u32 arity[3] = {0, 4, 3};
    NurserySpace* nursery = AllocatorTestAccess::getNursery(a);
    TEST_ASSERT(nursery != nullptr);
    NurserySpace::NurseryBump* bump = nursery->bumpState();
    a.minorGC();
    size_t size[3];
    for (int i = 0; i < 3; ++i) {
        char* const before = bump->ptr;
        (void)allocClosure(dummyEval, arity[i]);
        size[i] = static_cast<size_t>(bump->ptr - before);
    }
    TEST_ASSERT(bump->end >= bump->ptr + 4096);

    char* at[3];
    char* p = bump->ptr;
    for (int i = 0; i < n; ++i) {
        at[i] = p;
        p += size[i];
    }
    bump->end = p;
    const uint64_t seq = nursery->minorSeq();
    eco_register_random_effect_manager();
    const PlatformRuntime::ManagerInfo* info = PlatformRuntime::instance().findManagerForTest("Random");
    TEST_ASSERT(info != nullptr);
    TEST_ASSERT(nursery->minorSeq() == seq + 1);

    const uint64_t words[3] = {info->init, info->onEffects, info->onSelfMsg};
    std::string stale;
    for (int i = 0; i < n; ++i) {
        if (a.resolve(wordToHP(words[i])) == static_cast<void*>(at[i])) stale += " " + std::to_string(i + 1);
    }
    // A stale word must not stay registered: a later collection would take it for a root.
    eco_register_random_effect_manager();
    if (!stale.empty()) {
        TEST_FAIL("a collection after closure " + std::to_string(n) + " left the old address of closure" + stale);
    }
}

/// Runs every scenario on the heap of `a`.
void runAll(Allocator& a) {
    for (int n = 1; n <= 3; ++n) registrarMinorAfter(a, n);
    onEffectsAcrossMinors(false);
    onEffectsAcrossMinors(true);
}

/// Runs the scenarios on a semi-space nursery, configured to collect with one thread.
void testRandomManagerLegacy() {
    HeapConfig cfg;
    cfg.gc_minor_threads = 1;
    runAll(initLegacyAllocator(cfg));
}

/// Runs the scenarios on a region nursery.
void testRandomManagerRegion() { runAll(initAllocator()); }

#endif  // ECO_TEST_HOOKS

}  // namespace

void registerRandomEffectManagerTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if ECO_TEST_HOOKS
    suite.add(Testing::TestCase("random-effect-manager/rooted-across-minors (legacy nursery)", testRandomManagerLegacy));
    suite.add(Testing::TestCase("random-effect-manager/rooted-across-minors (region nursery)", testRandomManagerRegion));
#else
    (void)suite;
#endif
}
