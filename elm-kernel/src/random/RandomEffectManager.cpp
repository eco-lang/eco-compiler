//===- RandomEffectManager.cpp - Random effect manager implementation ------===//
//
// `Random.generate tagger generator` only describes a random value, as a command. This file is the effect manager that
// makes the value: the set of functions, registered with `PlatformRuntime` under the name "Random", that is given a
// program's Random commands. elm/random has a manager of its own, written in Elm, but the compiler generates no code
// for it, so what it does is done here again.
//
// These are the types of elm/random that this file reads and builds. `Visibility.elm` in the compiler must name them for
// this manager, because it lets the compiler store other types in shorter forms.
//
//     type Seed = Seed Int Int                       -- the state and the increment, each a 32-bit number, held raw
//     type Generator a = Generator (Seed -> (a, Seed))
//     type MyCmd msg = Generate (Generator msg)
//
// `Random.generate` has already applied the tagger inside the generator, so a command's generator gives a message. The
// manager's state is the seed for the next command. It starts from the clock, as in elm/random.
//
// `TaskEffectManager.cpp` says how the evaluators below take their arguments.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/RootedSlots.hpp"
#include "platform/Scheduler.hpp"
#include "platform/PlatformRuntime.hpp"
#include <chrono>
#include <cstring>
#include <vector>

using namespace Elm;
using namespace Elm::alloc;
using namespace Elm::Platform;
namespace Export = Elm::Kernel::Export;

namespace {

// ============================================================================
// Seeds
// ============================================================================

/// The increment that `Random.initialSeed` gives every seed.
constexpr u32 SEED_INCREMENT = 1013904223;

/// Returns the state that follows `state` in a seed with the increment `SEED_INCREMENT`: `Random.next` as stock Elm
/// computes it, in 32 bits. The same Elm code compiled by eco does not wrap there, because eco's Bitwise has 64 bits.
/// Either way each state is a good seed, and a generator accepts both.
constexpr u32 nextSeedState(u32 state) {
    return state * 1664525u + SEED_INCREMENT;
}

/// Returns the state of the seed `Random.initialSeed x`. Only the low 32 bits of `x` count.
constexpr u32 initialSeedState(i64 x) {
    return nextSeedState(nextSeedState(0) + static_cast<u32>(x));
}

// What `Debug.log "" (Random.initialSeed x)` prints under stock Elm 0.19.1, for an x of 0, 42, 2^32 - 1 and two times.
static_assert(initialSeedState(0) == 1196435762u);
static_assert(initialSeedState(42) == 1266345812u);
static_assert(initialSeedState(4294967295) == 1194771237u);
static_assert(initialSeedState(1766920000000) == 3519714098u);
static_assert(initialSeedState(1798453923456) == 1682498994u);

/// Returns a new `Seed` with the given state and the increment `SEED_INCREMENT`. May collect.
HPointer makeSeed(u32 state) {
    std::vector<Unboxable> fields(2);
    fields[0].i = state;
    fields[1].i = SEED_INCREMENT;
    return custom(0, fields, 0b0101);  // Two bits per field: both are raw Ints.
}

// ============================================================================
// Generators
// ============================================================================

/// Returns field 0 of the Custom that `wrapper` refers to: the function of a `Generator`, or the generator of a
/// `Generate`. Does not allocate.
HPointer unwrap(HPointer wrapper) {
    return static_cast<Custom*>(Allocator::resolveFast(wrapper))->values[0].p;
}

/// Calls the generator function `generate` with `seed` and sets `seed` to the seed it gives. Returns the value it gives,
/// in the kind the pair holds it in. May collect. `seed` must be rooted by the caller; the value returned is not.
KSlot runGenerator(HPointer generate, HPointer& seed) {
    const KSlot arg = boxedSlot(seed);
    const HPointer pairHP = callClosureBoxed(generate, &arg, 1);

    // Nothing allocates from here on, so `pair` stays valid.
    const Tuple2* pair = static_cast<const Tuple2*>(Allocator::resolveFast(pairHP));
    seed = pair->b.p;
    KSlot value{0, static_cast<uint8_t>(tupleFieldKind(pair->header.unboxed, 0))};
    std::memcpy(&value.bits, &pair->a, sizeof value.bits);
    return value;
}

// ============================================================================
// Effect Manager Closures
// ============================================================================

/// Evaluates the manager's `init`, a closure of no arguments: returns a Task that succeeds with the initial seed of the
/// time now, in milliseconds since 1970. May collect.
void* randomInitEvaluator(void* args[]) {
    (void)args;
    const i64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    HPointer task = Scheduler::instance().taskSucceed(makeSeed(initialSeedState(now)));
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `onEffects router cmds subs seed`, with the four arguments in `args[0]` to `args[3]`: runs the generator of
/// each command, each with the seed the one before it left, and sends each value to the program before the next runs.
/// Returns a Task that succeeds with the last seed. May collect.
///
/// The commands are taken last first, because Elm 0.19.1 hands a manager the commands of a batch in reverse and
/// `PlatformRuntime` hands them over in their written order. The subscriptions are ignored: Random has none.
void* randomOnEffectsEvaluator(void* args[]) {
    HPointer router = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer cmds = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    HPointer seed = Export::decode(reinterpret_cast<uint64_t>(args[3]));
    Elm::StackRootGuard argGuard({ &router, &cmds, &seed });

    // Copied into rooted slots so that they can be taken last first.
    RootedSlots commands;
    {
        RootedListCursor cursor(cmds);
        Unboxable head;
        u8 kind;
        while (cursor.read(head, kind)) {
            commands.push(head.p);
            cursor.advance();
        }
    }

    for (size_t i = commands.size(); i > 0; --i) {
        const KSlot msg = runGenerator(unwrap(unwrap(commands[i - 1])), seed);
        PlatformRuntime::instance().sendToApp(router, msg);
    }

    HPointer task = Scheduler::instance().taskSucceed(seed);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `onSelfMsg router msg seed`, with the arguments in `args[0]` to `args[2]`: ignores the message and returns
/// a Task that succeeds with the seed unchanged. May collect. Nothing sends this manager a message.
void* randomOnSelfMsgEvaluator(void* args[]) {
    HPointer task = Scheduler::instance().taskSucceed(Export::decode(reinterpret_cast<uint64_t>(args[2])));
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `\seed -> let (v, seed2) = generate seed in (f v, seed2)`, with `f` captured in `args[0]`, the generator
/// function `generate` in `args[1]`, and the seed in `args[2]`. The pair holds the result in the kind `f` gave it. May
/// collect.
///
/// This is the function of the generator that `randomCmdMapEvaluator` makes.
void* randomMapGeneratorEvaluator(void* args[]) {
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer seed = Export::decode(reinterpret_cast<uint64_t>(args[2]));
    Elm::StackRootGuard guard(&mapper, &seed);

    const KSlot value = runGenerator(Export::decode(reinterpret_cast<uint64_t>(args[1])), seed);
    const KSlot mapped = callClosureK(mapper, &value, 1);

    // `tuple2` roots the two values it is given. The kind of the first is in bits 0 and 1; the seed is boxed.
    HPointer pair = tuple2(unboxableOf(mapped), boxed(seed), mapped.kind);
    return reinterpret_cast<void*>(Export::encode(pair));
}

/// Evaluates `cmdMap f cmd`, with the function in `args[0]` and the command `Generate generator` in `args[1]`: returns
/// the new command `Generate (Random.map f generator)`. `f` is not called until the generator runs. May collect.
void* randomCmdMapEvaluator(void* args[]) {
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer generate = unwrap(unwrap(Export::decode(reinterpret_cast<uint64_t>(args[1]))));
    Elm::StackRootGuard guard(&mapper, &generate);

    HPointer mapped = allocClosure(randomMapGeneratorEvaluator, 3);
    // Nothing allocates between resolving `mapped` and the last write.
    void* closure = Allocator::resolveFast(mapped);
    closureCapture(closure, boxed(mapper), true);
    closureCapture(closure, boxed(generate), true);

    // `Generator` and `Generate` are both constructor 0 with one boxed field. `custom1` roots the field it is given.
    HPointer generator = custom1(0, boxed(mapped), PK_Boxed);
    HPointer cmd = custom1(0, boxed(generator), PK_Boxed);
    return reinterpret_cast<void*>(Export::encode(cmd));
}

} // anonymous namespace

// ============================================================================
// Registration
// ============================================================================

extern "C" {

// None of the closures has a captured value, so each one's arity is the number of arguments its evaluator takes. Each
// is rooted because a later allocClosure call may collect.
void eco_register_random_effect_manager() {
    HPointer initCl = allocClosure(randomInitEvaluator, 0);
    Elm::StackRootGuard initRoot(&initCl);

    HPointer onEffectsCl = allocClosure(randomOnEffectsEvaluator, 4);
    Elm::StackRootGuard onEffectsRoot(&onEffectsCl);

    HPointer onSelfMsgCl = allocClosure(randomOnSelfMsgEvaluator, 3);
    Elm::StackRootGuard onSelfMsgRoot(&onSelfMsgCl);

    HPointer cmdMapCl = allocClosure(randomCmdMapEvaluator, 2);
    Elm::StackRootGuard cmdMapRoot(&cmdMapCl);

    PlatformRuntime::ManagerInfo info;
    info.init = Export::encode(initCl);
    info.onEffects = Export::encode(onEffectsCl);
    info.onSelfMsg = Export::encode(onSelfMsgCl);
    info.cmdMap = Export::encode(cmdMapCl);
    info.subMap = Export::encode(listNil());  // No subscriptions, so no subMap.

    PlatformRuntime::instance().registerManager("Random", info);
}

} // extern "C"
