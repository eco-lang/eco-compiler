//===- TaskEffectManager.cpp - Task effect manager implementation ----------===//
//
// `Task.perform` and `Task.attempt` only describe work, as commands. This file is the effect manager that carries those
// commands out: the set of functions, registered with `PlatformRuntime` under the name "Task", that is given a
// program's Task commands and does what they ask.
//
// A Task command is elm/core's `Perform task`: a Custom with constructor 0, whose field 0 is a Task that, by its Elm
// type, cannot fail and succeeds with a message for the program. To carry one out is to run
// `task |> andThen (sendToApp router)` in a scheduler process of its own. The *router* is the value `PlatformRuntime`
// gives a manager for reaching the program. This manager has no subscriptions and keeps nothing between calls, so its
// state is the constant `[]`.
//
// The manager's functions are Elm closures whose code is C++. The function a closure runs, its *evaluator*, takes one
// array holding the closure's captured values followed by the arguments of the call. Here each entry is an encoded
// `HPointer`, except a message or the value a mapped command's Task succeeds with. Those have the slot kind of the
// parameter they are passed to, so that an Int, Float or Char arrives raw and does not have to be boxed. The caller
// roots the entries that are `HPointer`s for the length of the call, so any entry may be read after a collection. A
// copy of an `HPointer` entry must be rooted if it is used after one.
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

/// Evaluates the manager's `init`, a closure of no arguments: returns a Task that succeeds with `[]`. May collect.
static void* taskInitEvaluator(void* args[]) {
    (void)args;
    HPointer nilState = listNil();
    HPointer task = Scheduler::instance().taskSucceed(nilState);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `\msg -> sendToApp router msg`, with the router captured in `args[0]` and the message in `args[1]`, in the
/// kind `PlatformRuntime::msgKind` gives. Sends the message with `PlatformRuntime::sendToApp` before it returns, and
/// returns a Task that succeeds with `()`. May collect.
static void* taskSendToAppEvaluator(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);

    HPointer router = Export::decode(routerEnc);
    const KSlot value = argSlot(args[1], PlatformRuntime::instance().msgKind());

    PlatformRuntime::instance().sendToApp(router, value);

    HPointer unitVal = Elm::alloc::unit();
    HPointer task = Scheduler::instance().taskSucceed(unitVal);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `onEffects router cmds subs state`, with the four arguments in `args[0]` to `args[3]`: spawns a process
/// for each command `Perform task` in the list, running `task |> andThen (sendToApp router)`, and returns a Task that
/// succeeds with the state unchanged. May collect.
///
/// The processes are only queued here; the scheduler runs them later. They are queued last command first, because Elm
/// 0.19.1 hands a manager the commands of a batch in reverse: `Cmd.batch [ perform a, perform b ]` starts `b` first.
/// `PlatformRuntime` hands them over in their written order, so the reversal is made here. The subscriptions are
/// ignored.
static void* taskOnEffectsEvaluator(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);
    uint64_t cmdsEnc = reinterpret_cast<uint64_t>(args[1]);

    HPointer router = Export::decode(routerEnc);
    HPointer cmds = Export::decode(cmdsEnc);

    // Rooted before allocClosure, which may collect: otherwise closureCapture would store a stale router and the walk
    // below would start from a stale list.
    Elm::StackRootGuard argGuard(&router, &cmds);

    // Slot 0 is the captured router. Slot 1 is the message, whose kind must be the one taskSendToAppEvaluator reads.
    HPointer sendToAppCl = allocClosure(taskSendToAppEvaluator, 2);
    void* clPtr = Allocator::resolveFast(sendToAppCl);
    closureCapture(clPtr, boxed(router), true);
    setClosureParamKind(clPtr, 1, PlatformRuntime::instance().msgKind());

    // The commands are copied into rooted slots so that they can be taken last first. The walk does not allocate on the
    // Elm heap. taskAndThen and rawSpawn may collect, so each command is read afresh from its slot.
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

/// Evaluates `onSelfMsg router msg state`, with the arguments in `args[0]` to `args[2]`: ignores the message and
/// returns a Task that succeeds with the state unchanged. May collect. Nothing in this file sends the manager a
/// message.
static void* taskOnSelfMsgEvaluator(void* args[]) {
    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = Scheduler::instance().taskSucceed(Export::decode(stateEnc));
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `\v -> Task.succeed (f v)`, with `f` captured in `args[0]` and `v` in `args[1]`, in the kind of `f`'s
/// parameter. The Task it returns holds the result in the kind `f` gave it. May collect.
///
/// This is what `taskCmdMapEvaluator` chains onto a command's Task.
static void* taskMapContinuationEvaluator(void* args[]) {
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    const KSlot value = argSlot(args[1], nextParamKind(mapper));

    const KSlot mapped = callClosureK(mapper, &value, 1);

    HPointer task = Scheduler::instance().taskSucceedKind(unboxableOf(mapped), mapped.kind);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Evaluates `cmdMap f cmd`, with the function in `args[0]` and the command `Perform task` in `args[1]`: returns the
/// new command `Perform (Task.map f task)`. `f` is not called until the Task runs. May collect.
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
    // `cmd` and `cmdPtr` are stale once anything below collects.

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
    HPointer newCmd = custom(0, values, 0);  // Constructor 0 is `Perform`.
    return reinterpret_cast<void*>(Export::encode(newCmd));
}

} // anonymous namespace

// ============================================================================
// Registration
// ============================================================================

extern "C" {

// None of the closures has a captured value, so each one's arity is the number of arguments its evaluator takes. The
// first three must be rooted because a later allocClosure call may collect.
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
