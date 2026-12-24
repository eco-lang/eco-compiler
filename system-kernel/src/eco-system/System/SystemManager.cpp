//===- SystemManager.cpp - The C++ effect manager of `System` -------------===//
//
// The manager's state is one `Registry` entry, `ManagerState`: the router `onEffects` was last given and, per `MySub`
// tag, the msgs of the current subscriptions. The state that the task from `onEffectsEval` gives `PlatformRuntime` is
// just Unit. The registry's root scanner keeps the router and the boxed msgs up to date; a raw Int, Float or Char msg
// is not a reference and is not reported to it.
//
// Each `onEffects` replaces the lists wholesale and then makes the process-wide listeners match them. A `SignalService`
// listener for SIGINT or SIGTERM is added when its list becomes non-empty, if the service allows it, and removed when
// the list becomes empty. The scheduler's quiescence listener is added on the first `OnEmptyEventLoop` subscription and
// never removed.
//
// Delivery may run the program's update, which may call `onEffects` and replace the very list being delivered. So
// `deliver` works on a copy of the msgs, whose boxed ones it roots as one stack range.
//
// `subMap` applies the tagging function to the stored msg at once and rebuilds the same constructor, rather than
// composing taggers.
//
//===----------------------------------------------------------------------===//

#include "eco-system/System/SystemManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Core/SignalService.hpp"

#include <csignal>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace Eco::System {

namespace {

using namespace SystemManager;

/// The state of the System manager for one heap, kept as one `Registry` entry. Used on the eco thread only.
struct ManagerState {
    uint64_t routerEnc = 0;                       ///< Encoded; 0 until the first `onEffects`.
    /// The msgs of the current subscriptions, per `MySub` tag, each in its own kind: a raw Int, Float or Char,
    /// or an encoded HPointer.
    std::vector<Elm::Platform::KSlot> msgs[SUB_CTOR_COUNT];
    /// Whether an empty event loop delivers `OnEmptyEventLoop`. It is part of the entry so that the fresh entry
    /// made after a heap reset is armed.
    bool emptyLoopArmed = true;

    /// Calls `f` on every encoded word the entry holds, as `Registry` requires: the router and each msg of kind
    /// 0 (a raw msg is not a pointer).
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& list : msgs)
            for (auto& m : list)
                if (m.kind == 0) f(m.bits);
    }
};

void discardState(ManagerState&);

/// Returns the registry that holds the manager's state, creating it on first use. It is never destroyed, so the
/// reference is always valid.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-system-manager", &discardState);   // leaky
    return *r;
}

/// Returns the manager's one state entry, creating a fresh one (no router, empty lists, armed) when there is none:
/// on first use, and on the first use after a heap reset, when the registry discards the old one. The reference is
/// valid until a call that discards it in that way.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

// The process-wide listeners. They outlive any heap, so they are not in the registry entry.

/// The `SignalService` listener for SIGINT, or 0 when there is none.
SignalService::ListenerId g_sigintListener = 0;
/// The `SignalService` listener for SIGTERM, or 0 when there is none.
SignalService::ListenerId g_sigtermListener = 0;
/// Whether `onQuiescent` has been added as a scheduler quiescence listener. Never cleared, because the listener is
/// never removed: with no subscription it delivers nothing.
bool g_quiescenceRegistered = false;

/// Removes the signal listeners. This is the registry's discard hook, called for the old entry at the first use of
/// the registry after a heap reset (tests only).
///
/// The subscriptions ended with the old heap. Without this, a listener with no msgs would go on swallowing the signal;
/// removing it lets the signal have its previous effect again, such as Ctrl-C ending the process.
void discardState(ManagerState&) {
    for (SignalService::ListenerId* l : {&g_sigintListener, &g_sigtermListener}) {
        if (*l != 0) SignalService::instance().removeListener(*l);
        *l = 0;
    }
}

// --- Delivery ----------------------------------------------------------------

/// Sends to the program each msg stored for `MySub` tag `which` when the call began, in subscription order, draining
/// the scheduler after each. Does nothing before the first `onEffects` or when there are no such msgs. May collect.
void deliver(int which) {
    ManagerState& st = state();
    if (st.routerEnc == 0 || st.msgs[which].empty()) return;
    // A snapshot, since the program may change its subscriptions during delivery. Only the boxed msgs may be rooted,
    // so they go into an array of their own.
    const std::vector<Elm::Platform::KSlot> msgs = st.msgs[which];
    std::vector<HPointer> boxedMsgs;
    for (const auto& m : msgs)
        if (m.kind == 0) boxedMsgs.push_back(dec(m.bits));
    HPointer router = dec(st.routerEnc);
    // No allocation since the decodes above.
    Elm::StackRootGuard g(&router);
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(boxedMsgs.data(), boxedMsgs.size(), ~0ULL);
    size_t nextBoxed = 0;
    for (const auto& m : msgs) {
        const Elm::Platform::KSlot msg = m.kind == 0 ? Elm::Platform::boxedSlot(boxedMsgs[nextBoxed++]) : m;
        PlatformRuntime::instance().sendToApp(router, msg);
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

/// Delivers the `OnEmptyEventLoop` msgs and returns true if the subscription is armed and there are any; otherwise
/// returns false. This is the scheduler quiescence listener; its argument is unused.
///
/// It disarms before delivering, so a `rearmEmptyEventLoop` made while a msg is handled stays in effect. A C++
/// exception from the delivery ends the process through `reportFatal`, so none unwinds into the event loop.
bool onQuiescent(void*) {
    ManagerState& st = state();
    if (!st.emptyLoopArmed || st.msgs[CTOR_ON_EMPTY_EVENT_LOOP].empty()) return false;
    st.emptyLoopArmed = false;
    try {
        deliver(CTOR_ON_EMPTY_EVENT_LOOP);
    } catch (const std::exception& e) {
        ::Eco::Kernel::reportFatal(e.what());
    } catch (...) {
        ::Eco::Kernel::reportFatal("unknown native exception in onEmptyEventLoop");
    }
    return true;
}

} // namespace

namespace SystemManager {

void rearmEmptyEventLoop() { state().emptyLoopArmed = true; }

} // namespace SystemManager

namespace {

/// Delivers the msgs of the subscriptions to `signo`, which is SIGINT or SIGTERM. This is the `SignalService` listener
/// for both; its second argument is unused.
void onSignal(int signo, void*) {
    if (signo == SIGINT) deliver(CTOR_ON_SIGNAL_INTERRUPT);
    else if (signo == SIGTERM) deliver(CTOR_ON_SIGNAL_TERMINATE);
}

/// Makes `listener`, the id of the listener for `signo` or 0, match `wanted`: adds a listener when one is wanted and
/// there is none, and removes the one there is when none is wanted. `listener` stays 0 if none can be added.
void reconcileSignal(int signo, bool wanted, SignalService::ListenerId& listener) {
    if (wanted && listener == 0) {
        // Where this gives 0, as in embed mode and on Windows, the next `onEffects` with a subscription tries again.
        listener = SignalService::instance().addListener(signo, &onSignal, nullptr);
    } else if (!wanted && listener != 0) {
        SignalService::instance().removeListener(listener);
        listener = 0;
    }
}

// --- Manager closures ---------------------------------------------------------

/// Evaluates `init : Task Never ()`, a closure of no arguments: returns a Task that succeeds with Unit.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onEffects : Router -> List (MyCmd msg) -> List (MySub msg) -> () -> Task Never ()`.
///
/// Replaces the stored subscriptions with `args[2]` and the router with `args[0]`, adds or removes the signal
/// listeners to match, and adds the quiescence listener if there is an `OnEmptyEventLoop` subscription and it has
/// not been added yet. Then spawns the task of each command in `args[1]`, in order, and if it spawned any, drains
/// the scheduler once. Returns a Task that succeeds with Unit. A subscription whose tag is not a `MySub` tag is
/// ignored; every element of both lists must be a heap object.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer cmds = dec(args[1]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &cmds, &subs);

    // The walk and the registry update after it do not allocate on the Elm heap, so the unrooted words in `wanted` stay
    // current until the registry holds them. The msg is raw when the program's message type is Int, Float or Char, or a
    // type that is represented as one, such as `type Msg = Tick Int`, so the field's kind is read, not assumed.
    std::vector<Elm::Platform::KSlot> wanted[SUB_CTOR_COUNT];
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor < SUB_CTOR_COUNT) {
            uint64_t bits;
            std::memcpy(&bits, &sub->values[SUB_MSG_FIELD], sizeof bits);
            const auto kind = static_cast<uint8_t>(customSlotKind(sub, SUB_MSG_FIELD));
            wanted[sub->ctor].push_back(Elm::Platform::KSlot{kind == 3 ? (bits & 0xFFFFFFFFull) : bits, kind});
        }
    }
    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        for (int i = 0; i < SUB_CTOR_COUNT; ++i) st.msgs[i] = std::move(wanted[i]);
        reconcileSignal(SIGINT, !st.msgs[CTOR_ON_SIGNAL_INTERRUPT].empty(), g_sigintListener);
        reconcileSignal(SIGTERM, !st.msgs[CTOR_ON_SIGNAL_TERMINATE].empty(), g_sigtermListener);
        if (!st.msgs[CTOR_ON_EMPTY_EVENT_LOOP].empty() && !g_quiescenceRegistered) {
            g_quiescenceRegistered = true;
            Scheduler::instance().addQuiescenceListener(&onQuiescent, nullptr);
        }
    }

    bool spawned = false;
    {
        alloc::RootedListCursor c(cmds);
        Unboxable head;
        u8 kind;
        while (c.read(head, kind)) {
            HPointer task;
            {
                Custom* cmd = static_cast<Custom*>(Allocator::resolveFast(head.p));
                task = cmd->values[EXECUTE_TASK_FIELD].p;
            }
            Scheduler::instance().rawSpawn(task);           // roots `task` itself
            spawned = true;
            c.advance();
        }
    }
    if (spawned) Scheduler::instance().drain();

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onSelfMsg : Router -> Never -> () -> Task Never ()`: returns a Task that succeeds with the state,
/// `args[2]`. The manager sends itself no messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}

/// Evaluates `cmdMap : (a -> b) -> MyCmd a -> MyCmd b`: returns the command `args[1]` unchanged, since `Execute`
/// carries no msg.
void* cmdMapEval(void* args[]) {
    return args[1];
}

/// Evaluates `subMap : (a -> b) -> MySub a -> MySub b`: returns a new subscription with the constructor of
/// `args[1]` and its msg replaced by the result of calling `args[0]` on it. The msg is read, passed and stored in
/// its own kind, so a raw Int, Float or Char is never boxed. `args[1]` must be a heap object.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    Elm::StackRootGuard g({&f, &sub});
    uint16_t ctor;
    Elm::Platform::KSlot msg;
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));
        ctor = static_cast<uint16_t>(s->ctor);
        std::memcpy(&msg.bits, &s->values[SUB_MSG_FIELD], sizeof msg.bits);
        msg.kind = static_cast<uint8_t>(customSlotKind(s, SUB_MSG_FIELD));
        if (msg.kind == 3) msg.bits &= 0xFFFFFFFFull;
    }
    const Elm::Platform::KSlot mapped = Elm::Platform::callClosureK(f, &msg, 1);
    // `custom1` roots a boxed field across its allocation.
    return reinterpret_cast<void*>(enc(alloc::custom1(ctor, Elm::Platform::unboxableOf(mapped), mapped.kind)));
}

} // namespace

} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Allocates the five manager closures and registers them with `PlatformRuntime` under "System".
void registerSystemManager() {
    HPointer initCl = alloc::listNil();
    HPointer effCl = alloc::listNil();
    HPointer selfCl = alloc::listNil();
    HPointer cmdMapCl = alloc::listNil();
    HPointer subMapCl = alloc::listNil();
    Elm::StackRootGuard g({&initCl, &effCl, &selfCl, &cmdMapCl, &subMapCl});
    initCl = alloc::allocClosure(&initEval, 0);
    effCl = alloc::allocClosure(&onEffectsEval, 4);
    selfCl = alloc::allocClosure(&onSelfMsgEval, 3);
    cmdMapCl = alloc::allocClosure(&cmdMapEval, 2);
    subMapCl = alloc::allocClosure(&subMapEval, 2);
    PlatformRuntime::ManagerInfo info{enc(initCl), enc(effCl), enc(selfCl),
                                      enc(cmdMapCl), enc(subMapCl)};
    PlatformRuntime::instance().registerManager("System", info);   // no allocation after encode
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_System() {
    ECO_KERNEL_GUARD(
        registerSystemManager();
        return enc(alloc::unit());
    )
}
