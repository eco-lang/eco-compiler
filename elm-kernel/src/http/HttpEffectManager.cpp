//===- HttpEffectManager.cpp - Http effect manager implementation ----------===//
//
// elm/http's commands, which send a request or cancel one, and its
// subscriptions, which report a request's progress, are carried out by an
// effect manager named `Http`. A request made as a Task, with `Http.task` or
// `Http.riskyTask`, does not pass through it. The package writes that manager
// in Elm, but the native platform runs only the managers registered with
// `PlatformRuntime`. This file is the C++ manager that is registered there
// under the same name.
//
// The manager is five closures: `init`, `onEffects`, `onSelfMsg`, `cmdMap` and
// `subMap`. `PlatformRuntime::ManagerInfo` says what each is given and returns.
// The function a closure runs is its *evaluator*. It takes an array `args` of
// the closure's captured values followed by the arguments of the call. Each is
// an `HPointer` word, except where a comment gives it a kind, in which case it
// may be a raw Int, Float or Char.
//
// The commands and subscriptions are values of elm/http's own types, whose
// constructors and fields this file reads by number. Nothing checks the
// numbers against `Http.elm`:
//
//   type MyCmd msg = Cancel String      -- constructor 0
//                  | Request { ... }    -- constructor 1
//   type MySub msg = MySub String (Progress -> msg)   -- constructor 0
//
// `HttpRequestLayout.hpp` gives the slots of the Request record. The String in
// `Cancel` and `MySub` is a *tracker*, the name a program gives a request so
// that `Http.track` and `Http.cancel` can refer to it.
//
// `HttpExports.cpp` makes the requests and knows which are in flight. The
// manager asks it for the Task of each `Request` and spawns that Task, and
// passes each `Cancel` on to it. Progress comes back from it as a message to
// the manager itself, the pair `(tracker, progress)`, which `onSelfMsg` hands
// to the subscriptions with that tracker. The manager's own state is therefore
// only the current list of subscriptions.
//
// `Cmd.map` and `Sub.map` reach the manager through `cmdMap` and `subMap`,
// which put the function inside a `Request` or a subscription, where it is
// applied to the message once there is one. A `Cancel` produces no message and
// is left as it is. Without the two closures, `PlatformRuntime` would apply
// the function to the command or subscription itself.
//
// All of this runs on the eco thread, the one thread that runs Elm code.
// Allocating on the Elm heap and running Elm code may both collect, so a heap
// value needed after either must be rooted.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "HttpRequestLayout.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "platform/Scheduler.hpp"
#include "platform/PlatformRuntime.hpp"
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::alloc;
using namespace Elm::Platform;
namespace Export = Elm::Kernel::Export;
using namespace Elm::Kernel::HttpRequestLayout;

// Two entry points of `HttpExports.cpp`, whose contracts are at their
// definitions. No header declares them, and with C linkage nothing checks these
// signatures against the definitions, so the two must be kept the same by hand.

extern "C" void Eco_Http_cancelTracker(uint64_t trackerEnc);
extern "C" uint64_t Eco_Http_toTaskForSpawn(uint64_t routerEnc, uint64_t resultToTaskEnc,
                                            uint64_t requestEnc, uint64_t trackerEnc);

namespace {

/// Returns the text of the Elm String `hp` in UTF-8. The result is empty for an
/// embedded constant, which is how the empty String is held. Does not allocate
/// on the Elm heap.
static std::string trackerToStd(HPointer hp) {
    // `resolveFast` must not be given a constant.
    if (hp.ptr_ind != 0) return "";
    void* ptr = Allocator::resolveFast(hp);
    return Elm::StringOps::toStdString(ptr);
}

// ============================================================================
// Effect Manager Closures
// ============================================================================

/// Returns `Task.succeed []`, whose value is the manager's initial state, an
/// empty list of subscriptions. The evaluator of `init`; it has no arguments.
static void* httpInitEvaluator(void* args[]) {
    (void)args;
    HPointer nilState = listNil();
    HPointer task = Scheduler::instance().taskSucceed(nilState);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Sends the message `args[1]` to the program through the router `args[0]`, and
/// returns `Task.succeed ()`. The evaluator of the closures that
/// `makeSuccessHandler` makes.
///
/// `args[1]` has the program's message kind, so a message that is an Int, a
/// Float or a Char is passed on raw. It needs no tagger applied, because
/// `cmdMap` has already put any `Cmd.map` function into the command. The
/// program's `update` runs during this call.
static void* httpSuccessHandler(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);

    HPointer router = Export::decode(routerEnc);
    const KSlot value = argSlot(args[1], PlatformRuntime::instance().msgKind());

    PlatformRuntime::instance().sendToApp(router, value);

    return reinterpret_cast<void*>(Export::encode(
        Scheduler::instance().taskSucceed(unit())));
}

/// Returns `Task.succeed (mapper value)`, where `mapper` is the function
/// `args[0]` and `value` is `args[1]`. The evaluator of the closure with which
/// `cmdMap` maps a command that is a Task.
///
/// `value` has the kind of `mapper`'s parameter, and the Task's value has the
/// kind `mapper` returns, so neither is boxed here.
static void* httpMapHandler(void* args[]) {
    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    const KSlot value = argSlot(args[1], nextParamKind(mapper));

    const KSlot mapped = callClosureK(mapper, &value, 1);

    HPointer task = Scheduler::instance().taskSucceedKind(unboxableOf(mapped), mapped.kind);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Returns a new closure that sends the message it is applied to to the program
/// through `router`, and returns `Task.succeed ()`. Its parameter has the
/// program's message kind. A GC point, and the result is not rooted.
static HPointer makeSuccessHandler(HPointer router) {
    Elm::StackRootGuard routerRoot(&router);
    HPointer successCl = allocClosure(httpSuccessHandler, 2);
    void* clPtr = Allocator::resolveFast(successCl);
    closureCapture(clPtr, boxed(router), true);
    setClosureParamKind(clPtr, 1, PlatformRuntime::instance().msgKind());
    return successCl;
}

/// Carries out the commands in the list `args[1]`, and returns a Task whose
/// value, the subscription list `args[2]`, is the manager's new state. The
/// evaluator of `onEffects`. `args[0]` is the router. The old state, `args[3]`,
/// is not read. A GC point.
///
/// The commands are handled last first. For a `Request`, the request's Task is
/// spawned, so the request starts when the scheduler runs the new process and
/// not during this call. Its result is sent to the program, unless the request
/// is withdrawn first. A `Cancel` withdraws the latest request issued with its
/// tracker, if that has not finished. A command that is itself a Task, which
/// elm/http 2.0.0 never makes, is spawned with its result sent to the program.
/// Any other command is ignored.
///
/// `args[2]` is read after the commands have been handled, which may collect,
/// so the caller must keep the `args` array rooted for the whole call, as
/// `eco_apply_closure` does.
static void* httpOnEffectsEvaluator(void* args[]) {
    auto& sched = Scheduler::instance();

    HPointer router = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    Elm::StackRootGuard outerRoots(&router);
    // Elm 0.19.1 gives a manager the commands of a batch in reverse, and elm/http's own manager handles them in the
    // order given. Going backwards here has the same effect: `Cmd.batch [ request, cancel ]` cancels before the
    // request exists. The commands are gathered first, which does not allocate on the Elm heap.
    Elm::alloc::RootedSlots commands;
    {
        Elm::alloc::RootedListCursor cursor(
            Export::decode(reinterpret_cast<uint64_t>(args[1])));
        Elm::Unboxable cursorHead;
        u8 cursorKind;
        while (cursor.read(cursorHead, cursorKind)) {
            commands.push(cursorHead.p);
            cursor.advance();
        }
    }

    for (size_t i = commands.size(); i > 0; --i) {
        HPointer cmdHP = commands[i - 1];
        Elm::StackRootGuard iterRoots(&cmdHP);

        void* cmdPtr = alloc::resolveOrNull(cmdHP);
        if (cmdPtr) {
            Header* header = static_cast<Header*>(cmdPtr);
            u16 ctor = (header->tag == Tag_Custom)
                ? static_cast<u16>(static_cast<Custom*>(cmdPtr)->ctor)
                : 0xFFFF;
            if (header->tag == Tag_Custom && ctor == 1) {
                // Request r.
                HPointer req = static_cast<Custom*>(cmdPtr)->values[0].p;
                Elm::StackRootGuard reqRoot(&req);

                HPointer successCl = makeSuccessHandler(router);
                Elm::StackRootGuard clRoot(&successCl);

                // `Nothing` is an embedded constant, and `Just` a Custom whose
                // field 0 is the String. The word is not rooted: nothing
                // allocates between here and the call, which reads the String
                // before it allocates.
                uint64_t trackerEnc = 0;
                if (void* rp = Allocator::resolveFast(req)) {
                    HPointer mt = static_cast<Record*>(rp)->values[REQ_TRACKER].p;
                    if (mt.ptr_ind == 0) {
                        if (void* mp = Allocator::resolveFast(mt)) {
                            trackerEnc = Export::encode(static_cast<Custom*>(mp)->values[0].p);
                        }
                    }
                }
                uint64_t taskEnc = Eco_Http_toTaskForSpawn(
                    Export::encode(router), Export::encode(successCl), Export::encode(req), trackerEnc);
                HPointer taskHP = Export::decode(taskEnc);
                Elm::StackRootGuard taskRoot(&taskHP);
                sched.rawSpawn(taskHP);
            } else if (header->tag == Tag_Custom && ctor == 0) {
                // Cancel tracker. The call does not allocate on the Elm heap.
                HPointer tracker = static_cast<Custom*>(cmdPtr)->values[0].p;
                Eco_Http_cancelTracker(Export::encode(tracker));
            } else if (header->tag == Tag_Task) {
                HPointer successCl = makeSuccessHandler(router);
                Elm::StackRootGuard clRoot(&successCl);
                HPointer wrappedTask = sched.taskAndThen(successCl, cmdHP);
                sched.rawSpawn(wrappedTask);
            }
        }
    }

    uint64_t subsEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = sched.taskSucceed(Export::decode(subsEnc));
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Delivers a progress report to the program, and returns a Task whose value is
/// the unchanged state. The evaluator of `onSelfMsg`. `args[0]` is the router,
/// `args[1]` the pair `(tracker, progress)`, and `args[2]` the state, a list of
/// subscriptions. A GC point.
///
/// For each `MySub subTracker toMsg` in the state whose `subTracker` has the
/// same text as `tracker`, last first, it sends `toMsg progress` to the
/// program, whose `update` runs before the next is sent. An `args[1]` that is an
/// embedded constant delivers nothing.
static void* httpOnSelfMsgEvaluator(void* args[]) {
    auto& sched = Scheduler::instance();
    auto& allocator = Allocator::instance();

    HPointer router  = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer selfMsg = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    HPointer state   = Export::decode(reinterpret_cast<uint64_t>(args[2]));
    Elm::StackRootGuard topRoots(&router, &selfMsg, &state);

    void* smPtr = alloc::resolveOrNull(selfMsg);
    if (smPtr) {
        Tuple2* sm = static_cast<Tuple2*>(smPtr);
        HPointer tracker  = sm->a.p;
        HPointer progress = sm->b.p;
        Elm::StackRootGuard msgRoots(&tracker, &progress);
        std::string wantTracker = trackerToStd(tracker);

        // Last first for the reason given in `httpOnEffectsEvaluator`: Elm 0.19.1 reverses the subscriptions too.
        Elm::alloc::RootedSlots subs;
        {
            Elm::alloc::RootedListCursor cursor(state);
            Elm::Unboxable cursorHead;
            u8 cursorKind;
            while (cursor.read(cursorHead, cursorKind)) {
                subs.push(cursorHead.p);
                cursor.advance();
            }
        }
        for (size_t i = subs.size(); i > 0; --i) {
            HPointer subHP = subs[i - 1];
            Elm::StackRootGuard iterRoots(&subHP);

            void* subPtr = alloc::resolveOrNull(subHP);
            if (subPtr) {
                Custom* sub = static_cast<Custom*>(subPtr);
                HPointer subTracker = sub->values[0].p;
                HPointer toMsg = sub->values[1].p;
                if (trackerToStd(subTracker) == wantTracker) {
                    Elm::StackRootGuard sg(&toMsg);
                    const KSlot progressArg = boxedSlot(progress);
                    const KSlot msg = callClosureK(toMsg, &progressArg, 1);
                    PlatformRuntime::instance().sendToApp(router, msg);
                }
            }
        }
    }

    HPointer task = sched.taskSucceed(state);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Returns the command `args[1]` with the function `args[0]` applied to the
/// message it will produce, if any, as elm/http's own `cmdMap` does. The
/// evaluator of `cmdMap`. A GC point, and the result is not rooted.
///
///     cmdMap func cmd =
///         case cmd of
///             Cancel tracker -> Cancel tracker
///             Request r -> Request { r | expect = Elm.Kernel.Http.mapExpect func r.expect }
///
/// A command that is a Task gives a Task whose value is mapped. Any other
/// object, and a `Request` whose field is not a record, is returned unchanged.
/// The command and the field of a `Request` must not be embedded constants.
static void* httpCmdMapEvaluator(void* args[]) {

    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer origCmd = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    Elm::StackRootGuard guards(&mapper, &origCmd);

    void* cmdPtr = Allocator::resolveFast(origCmd);

    Header* header = static_cast<Header*>(cmdPtr);
    if (header->tag == Tag_Custom) {
        Custom* cmd = static_cast<Custom*>(cmdPtr);
        if (cmd->ctor != 1) {
            return reinterpret_cast<void*>(Export::encode(origCmd));
        }
        HPointer reqHP = cmd->values[0].p;
        Elm::StackRootGuard reqRoot(&reqHP);
        void* reqPtr = Allocator::resolveFast(reqHP);
        if (static_cast<Header*>(reqPtr)->tag != Tag_Record) {
            return reinterpret_cast<void*>(Export::encode(origCmd));
        }
        HPointer expect = static_cast<Record*>(reqPtr)->values[REQ_EXPECT].p;
        HPointer mappedExpect = Export::decode(Elm_Kernel_Http_mapExpect(
            HPtr::fromBits(Export::encode(mapper)), HPtr::fromBits(Export::encode(expect))).toBits());
        Elm::StackRootGuard expectRoot(&mappedExpect);

        // `mapExpect` may have collected, so the record is resolved again.
        Record* req = static_cast<Record*>(Allocator::resolveFast(reqHP));
        const u32 n = req->header.size;
        std::vector<Unboxable> fields(req->values, req->values + n);
        fields[REQ_EXPECT].p = mappedExpect;
        HPointer newReq = record(fields, req->unboxed);
        Elm::StackRootGuard newReqRoot(&newReq);

        std::vector<Unboxable> wrap(1);
        wrap[0].p = newReq;
        HPointer newCmd = custom(1, wrap, 0);
        return reinterpret_cast<void*>(Export::encode(newCmd));
    }
    if (header->tag != Tag_Task) {
        return reinterpret_cast<void*>(Export::encode(origCmd));
    }

    const uint8_t valueKind = nextParamKind(mapper);
    HPointer mapCl = allocClosure(httpMapHandler, 2);
    Elm::StackRootGuard mapClRoot(&mapCl);
    void* clPtr = Allocator::resolveFast(mapCl);
    closureCapture(clPtr, boxed(mapper), true);
    setClosureParamKind(clPtr, 1, valueKind);

    HPointer mappedTask = Scheduler::instance().taskAndThen(mapCl, origCmd);
    return reinterpret_cast<void*>(Export::encode(mappedTask));
}

/// Returns the subscription `args[1]` with the function `args[0]` applied to
/// the messages it will produce, as elm/http's own `subMap` does. The evaluator
/// of `subMap`. A GC point, and the result is not rooted.
///
///     subMap func (MySub tracker toMsg) = MySub tracker (toMsg >> func)
///
/// An object that is not a Custom is returned unchanged. The subscription must
/// not be an embedded constant.
static void* httpSubMapEvaluator(void* args[]) {
    HPointer func = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer sub = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    Elm::StackRootGuard guards(&func, &sub);

    void* subPtr = Allocator::resolveFast(sub);
    if (static_cast<Header*>(subPtr)->tag != Tag_Custom) {
        return reinterpret_cast<void*>(Export::encode(sub));
    }
    HPointer tracker = static_cast<Custom*>(subPtr)->values[0].p;
    HPointer toMsg = static_cast<Custom*>(subPtr)->values[1].p;
    Elm::StackRootGuard fieldRoots(&tracker, &toMsg);

    // This is `toMsg >> func`: `composeTaggers` applies its second argument first.
    HPointer composed = composeTaggers(func, toMsg);
    Elm::StackRootGuard composedRoot(&composed);
    std::vector<Unboxable> fields(2);
    fields[0].p = tracker;
    fields[1].p = composed;
    HPointer mapped = custom(0, fields, 0);
    return reinterpret_cast<void*>(Export::encode(mapped));
}

} // anonymous namespace

// ============================================================================
// Registration
// ============================================================================

extern "C" {

void eco_register_http_effect_manager() {
    // Each closure stays rooted while the later ones are allocated.
    HPointer initCl = allocClosure(httpInitEvaluator, 0);
    Elm::StackRootGuard initRoot(&initCl);

    HPointer onEffectsCl = allocClosure(httpOnEffectsEvaluator, 4);
    Elm::StackRootGuard onEffectsRoot(&onEffectsCl);
    HPointer onSelfMsgCl = allocClosure(httpOnSelfMsgEvaluator, 3);
    Elm::StackRootGuard onSelfMsgRoot(&onSelfMsgCl);
    HPointer cmdMapCl = allocClosure(httpCmdMapEvaluator, 2);
    Elm::StackRootGuard cmdMapRoot(&cmdMapCl);

    HPointer subMapCl = allocClosure(httpSubMapEvaluator, 2);
    Elm::StackRootGuard subMapRoot(&subMapCl);

    PlatformRuntime::ManagerInfo info;
    info.init = Export::encode(initCl);
    info.onEffects = Export::encode(onEffectsCl);
    info.onSelfMsg = Export::encode(onSelfMsgCl);
    info.cmdMap = Export::encode(cmdMapCl);
    info.subMap = Export::encode(subMapCl);

    PlatformRuntime::instance().registerManager("Http", info);
}

} // extern "C"
