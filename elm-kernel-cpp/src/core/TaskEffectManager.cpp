//===- TaskEffectManager.cpp - Task effect manager implementation ----------===//
//
// elm/core's `Task.perform` and `Task.attempt` produce commands, and commands are carried out by an effect
// manager. This file is the C++ effect manager for the `Task` home.
//
// A Task command is `Perform task`: a Custom with constructor 0 whose field 0 is a Task whose result is a
// message for the application. Carrying out the command means running `task |> andThen (sendToApp router)`
// as a new scheduler process. The manager has no subscriptions and no state of its own; its state is the
// Empty constant `[]`.
//
// Each manager function is an *evaluator*: the body of a closure, `void* (*)(void* args[])`, whose
// `args` are the closure's captured values followed by its call arguments, each an encoded HPointer
// word, except a message or a mapped value, which arrives in its own kind: the continuations below are made
// with that parameter kind, so an Int, Float or Char is never boxed for them (PLAT_MSG_001). `eco_register_task_effect_manager` wraps them in closures and hands them to
// `PlatformRuntime::registerManager`, which owns the meaning of each slot of `ManagerInfo`.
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

using namespace Elm;
using namespace Elm::alloc;
using namespace Elm::Platform;
namespace Export = Elm::Kernel::Export;

namespace {

// ============================================================================
// Effect Manager Closures
// ============================================================================

// Evaluates `init : Task Never State` with no arguments: returns a Task that succeeds with `[]`.
static void* taskInitEvaluator(void* args[]) {
    (void)args;
    HPointer nilState = listNil();
    HPointer task = Scheduler::instance().taskSucceed(nilState);
    return reinterpret_cast<void*>(Export::encode(task));
}

// Evaluates `\value -> sendToApp router value`, with the router captured in `args[0]` and the value, a message,
// in `args[1]` in the program's message kind (the closure's slot 1 has that kind). Passes the message to
// `PlatformRuntime::sendToApp`, then returns a Task that succeeds with Unit.
static void* taskSendToAppEvaluator(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);

    HPointer router = Export::decode(routerEnc);
    const KSlot value = argSlot(args[1], PlatformRuntime::instance().msgKind());

    PlatformRuntime::instance().sendToApp(router, value);

    HPointer unitVal = Elm::alloc::unit();
    HPointer task = Scheduler::instance().taskSucceed(unitVal);
    return reinterpret_cast<void*>(Export::encode(task));
}

// Evaluates `onEffects : Router msg -> List (MyCmd msg) -> List (MySub msg) -> State -> Task Never State`
// with the four call arguments in `args[0..3]`. For each command `Perform task` in the list, last first, spawns a
// process running `task |> andThen (sendToApp router)`; the processes are enqueued, not run here. Last first
// because Elm 0.19.1 hands a manager a batch's commands in reverse (its `_Platform_gatherEffects` conses them),
// so `Cmd.batch [ perform a, perform b ]` runs b first there (PORT_005, test/elm/src/CmdBatchOrderTest.elm). A command
// for which `resolve` returns null is skipped. Ignores the subscriptions and returns a Task that
// succeeds with the state from `args[3]`.
//
// The state word is read from `args` after the allocations below, which may collect; it is not rooted.
static void* taskOnEffectsEvaluator(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);
    uint64_t cmdsEnc = reinterpret_cast<uint64_t>(args[1]);

    HPointer router = Export::decode(routerEnc);
    HPointer cmds = Export::decode(cmdsEnc);

    // Rooted before allocClosure, which may collect: otherwise closureCapture would store a stale router
    // and the walk below would start from a stale list.
    Elm::StackRootGuard argGuard(&router, &cmds);

    // Two slots: the captured router, then the value the Task succeeds with, a message in the program's message
    // kind, so a raw Int, Float or Char message is passed raw (PLAT_MSG_001).
    HPointer sendToAppCl = allocClosure(taskSendToAppEvaluator, 2);
    void* clPtr = Allocator::resolveFast(sendToAppCl);
    closureCapture(clPtr, boxed(router), true);
    setClosureParamKind(clPtr, 1, PlatformRuntime::instance().msgKind());

    // The commands are gathered first, into rooted slots, so that they can be spawned last first. The walk
    // does not allocate. `taskAndThen` and `rawSpawn` allocate and may collect; `sendToAppCl` and the slots
    // are rooted, so each command is read afresh from its slot.
    {
        Elm::StackRootGuard guard(&sendToAppCl);
        Elm::alloc::RootedSlots commands;
        {
            Elm::alloc::RootedListCursor cursor(cmds);
            Elm::Unboxable head;
            u8 kind;
            while (cursor.read(head, kind)) {
                commands.push(head.p);
                cursor.advance();
            }
        }

        for (size_t i = commands.size(); i > 0; --i) {
            void* cmdPtr = Allocator::resolveFast(commands[i - 1]);
            Custom* cmd = static_cast<Custom*>(cmdPtr);
            HPointer innerTask = cmd->values[0].p;

            HPointer chainedTask = Scheduler::instance().taskAndThen(sendToAppCl, innerTask);

            Scheduler::instance().rawSpawn(chainedTask);
        }
    }

    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[3]);
    HPointer task = Scheduler::instance().taskSucceed(Export::decode(stateEnc));
    return reinterpret_cast<void*>(Export::encode(task));
}

// Evaluates `onSelfMsg : Router msg -> selfMsg -> State -> Task Never State` with the call arguments in
// `args[0..2]`: ignores the message and returns a Task that succeeds with the state from `args[2]`.
static void* taskOnSelfMsgEvaluator(void* args[]) {
    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = Scheduler::instance().taskSucceed(Export::decode(stateEnc));
    return reinterpret_cast<void*>(Export::encode(task));
}

// Evaluates `\v -> Task.succeed (f v)`, the continuation `taskCmdMapEvaluator` chains onto a command's
// Task, with `f` captured in `args[0]` and `v` in `args[1]`, in `f`'s parameter kind (the closure's slot 1 has
// that kind). Calls `f` with `v` in its own kind and returns a Task that succeeds with the result, raw when it is
// an Int, Float or Char, so neither the inner message nor the mapped one is boxed.
static void* taskMapContinuationEvaluator(void* args[]) {
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    const KSlot value = argSlot(args[1], nextParamKind(mapper));

    const KSlot mapped = callClosureK(mapper, &value, 1);

    HPointer task = Scheduler::instance().taskSucceedKind(unboxableOf(mapped), mapped.kind);
    return reinterpret_cast<void*>(Export::encode(task));
}

// Evaluates `cmdMap : (a -> b) -> MyCmd a -> MyCmd b` with the function in `args[0]` and the command in
// `args[1]`: given `Perform task`, returns a new `Perform (Task.map f task)`. A command for which
// `resolve` returns null is returned unchanged.
static void* taskCmdMapEvaluator(void* args[]) {
    uint64_t cmdEnc = reinterpret_cast<uint64_t>(args[1]);

    // Rooted across allocClosure, taskAndThen and custom, which may collect.
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer origCmd = Export::decode(cmdEnc);
    HPointer innerTask = listNil();
    Elm::StackRootGuard guard(&mapper, &origCmd, &innerTask);

    void* cmdPtr = Allocator::resolveFast(origCmd);

    Custom* cmd = static_cast<Custom*>(cmdPtr);
    innerTask = cmd->values[0].p;
    // `cmd`/`cmdPtr` are stale-on-GC from here; do not re-use them.

    const uint8_t valueKind = nextParamKind(mapper);
    HPointer continuation = allocClosure(taskMapContinuationEvaluator, 2);
    Elm::StackRootGuard contGuard(&continuation);
    if (void* clPtr = Allocator::resolveFast(continuation)) {
        closureCapture(clPtr, boxed(mapper), true);
        setClosureParamKind(clPtr, 1, valueKind);
    }

    HPointer mappedTask =
        Scheduler::instance().taskAndThen(continuation, innerTask);
    Elm::StackRootGuard taskGuard(&mappedTask);

    std::vector<Unboxable> values(1);
    values[0].p = mappedTask;
    HPointer newCmd = custom(0, values, 0);  // tag 0 = Perform
    return reinterpret_cast<void*>(Export::encode(newCmd));
}

} // anonymous namespace

// ============================================================================
// Registration
// ============================================================================

extern "C" {

// The four closures have no captures; their arities are the evaluators' argument counts. Each stays rooted
// across the later allocClosure calls, any of which may collect.
void eco_register_task_effect_manager() {
    HPointer initCl = allocClosure(taskInitEvaluator, 0);
    Elm::StackRootGuard initRoot(&initCl);

    HPointer onEffectsCl = allocClosure(taskOnEffectsEvaluator, 4);
    Elm::StackRootGuard onEffectsRoot(&onEffectsCl);

    HPointer onSelfMsgCl = allocClosure(taskOnSelfMsgEvaluator, 3);
    Elm::StackRootGuard onSelfMsgRoot(&onSelfMsgCl);

    HPointer cmdMapCl = allocClosure(taskCmdMapEvaluator, 2);
    Elm::StackRootGuard cmdMapRoot(&cmdMapCl);

    PlatformRuntime::ManagerInfo info;
    info.init = Export::encode(initCl);
    info.onEffects = Export::encode(onEffectsCl);
    info.onSelfMsg = Export::encode(onSelfMsgCl);
    info.cmdMap = Export::encode(cmdMapCl);
    info.subMap = Export::encode(listNil());  // No subscriptions, so no subMap.

    PlatformRuntime::instance().registerManager("Task", info);
}

} // extern "C"
