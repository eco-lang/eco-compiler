//===- TerminalManager.cpp - The C++ effect manager of Terminal ----===//
//
// The manager keeps its state in C++, not in the Elm state value, which is always `()`. The state is the router
// and the current taggers, held as encoded words in the one entry of a `Registry`, so the collector keeps them alive
// and up to date.
//
// The SIGWINCH listener is outside that entry, since `SignalService` survives a heap reset. `onEffectsEval` asks for it
// when there are taggers and none is registered, which `SignalService` may refuse, and removes it when there are no
// taggers. After a heap reset, the first use of the registry discards the old entry and removes the listener through
// the discard hook. That first use may be made by `onWinch` itself, which then finds a new, empty entry and sends
// nothing. Nothing here takes a scheduler hold, which is why a resize subscription does not keep the program running.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Terminal/TerminalManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Core/SignalService.hpp"
#include "eco-system/Terminal/Terminal.hpp"

#include <csignal>
#include <vector>

#ifndef SIGWINCH
#define SIGWINCH 28   // For Windows, only so that the code compiles: `onEffectsEval` ends the process before using it.
#endif

namespace Eco::System {

namespace {

using namespace TerminalManager;

/// The manager's state: the router messages are sent through and the taggers of the current subscriptions, in
/// the order the subscription list gave them, all as encoded HPointer words.
struct ManagerState {
    uint64_t routerEnc = 0;   ///< 0 until the first `onEffectsEval`.
    std::vector<uint64_t> taggers;

    /// Calls `f` on a reference to every encoded word the state holds, as `Registry` requires of an entry.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& w : taggers) f(w);
    }
};

void discardState(ManagerState&);

/// Returns the registry that holds the manager's state, creating it on the first call. It is never deleted, so the
/// reference stays valid.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-terminal-manager", &discardState);
    return *r;
}

/// Returns the manager's single state entry, creating an empty one when there is none, as on the first call and
/// on the first after a heap reset.
///
/// The reference is valid until the registry is first used after the next heap reset. The words in the entry may be
/// replaced by any call that runs Elm code, and updated by any that collects.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

/// The SIGWINCH listener's identifier, or 0 when not listening. Process-wide, because a listener outlives a heap
/// reset.
SignalService::ListenerId g_winchListener = 0;

/// Removes the SIGWINCH listener, if there is one. The registry's discard hook, which runs at the first use of the
/// registry after a heap reset, because the subscriptions the listener served went with the old heap.
void discardState(ManagerState&) {
    if (g_winchListener != 0) SignalService::instance().removeListener(g_winchListener);
    g_winchListener = 0;
}

/// Sends the terminal's size to the program once for each subscription: applies each tagger to `( columns, rows )`,
/// sends the result through the router, and drains the scheduler before going on to the next. Sends nothing when
/// `terminalSize` finds no size or there are no taggers.
///
/// The subscriptions are those in force on entry. One that the program drops while handling an earlier message still
/// gets its message, and one it adds gets none until the next signal. This is the SIGWINCH listener, which
/// `SignalService` calls on the eco thread. May collect.
void onWinch(int, void*) {
    int columns = 0, rows = 0;
    if (!terminalSize(columns, rows)) return;
    ManagerState& st = state();
    if (st.routerEnc == 0 || st.taggers.empty()) return;
    // Snapshot, rooted as one range: the program may change its subscriptions during delivery.
    std::vector<HPointer> taggers;
    taggers.reserve(st.taggers.size());
    for (uint64_t w : st.taggers) taggers.push_back(dec(w));
    HPointer router = dec(st.routerEnc);
    HPointer arg = alloc::listNil();
    // No allocation since the decodes above.
    Elm::StackRootGuard g({&router, &arg});
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        arg = alloc::tuple2(alloc::unboxedInt(columns), alloc::unboxedInt(rows), 0x5);
        {
            // The message goes on in the kind the tagger returns: an Int, Float or Char message must reach the
            // program raw, not boxed.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(arg);
            const Elm::Platform::KSlot msgSlot = Elm::Platform::callClosureK(taggers[i], &taggerArg, 1);
            PlatformRuntime::instance().sendToApp(router, msgSlot);
        }
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

/// Returns a Task that succeeds with `()`, the manager's initial Elm state. The evaluator of the manager's `init`
/// closure, which takes no arguments.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Makes the subscriptions in the list `args[2]` the current ones, and returns a Task that succeeds with `()`. The
/// evaluator of the manager's `onEffects` closure.
///
/// The router `args[0]` and the taggers of the list replace the stored ones at once, not when the Task runs. The
/// SIGWINCH listener is added if there are taggers and it is not registered, and removed if there are none. If
/// `addListener` refuses, as in embed mode, nothing is listened for, and the next call with taggers tries again. The
/// commands `args[1]` and the state `args[3]` are ignored. On Windows a list with a tagger ends the process with
/// `Eco::Kernel::reportFatal`.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &subs);

    // The walk does not allocate, so `obj` stays valid while it is read.
    std::vector<uint64_t> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor == CTOR_ON_RESIZE) wanted.push_back(enc(sub->values[ON_RESIZE_TAGGER_FIELD].p));
    }
#ifdef _WIN32
    // A Sub cannot report failure, so an unsupported one ends the process.
    if (!wanted.empty())
        ::Eco::Kernel::reportFatal("eco/system: Terminal.onResize is not supported on Windows yet");
#endif
    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        st.taggers = std::move(wanted);
        // The `SignalService` calls below do not allocate on the Elm heap or run Elm code.
        auto& svc = SignalService::instance();
        if (!st.taggers.empty() && g_winchListener == 0) {
            g_winchListener = svc.addListener(SIGWINCH, &onWinch, nullptr);
        } else if (st.taggers.empty() && g_winchListener != 0) {
            svc.removeListener(g_winchListener);
            g_winchListener = 0;
        }
    }
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Returns a Task that succeeds with the state `args[2]` unchanged. The evaluator of the manager's `onSelfMsg`
/// closure. Nothing in this file sends the manager a message.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}


/// Returns an `OnResize` whose tagger applies the tagger of the subscription `args[1]` and then the function
/// `args[0]`. Returns `args[1]` itself when its constructor number is not that of `OnResize`. The evaluator of the
/// manager's `subMap` closure.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer tagger = alloc::listNil();
    HPointer composed = alloc::listNil();
    Elm::StackRootGuard g({&f, &sub, &tagger, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));
        if (s->ctor != CTOR_ON_RESIZE) return args[1];
        tagger = s->values[ON_RESIZE_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, tagger);  // `f (tagger x)`
    std::vector<Unboxable> fields{alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(CTOR_ON_RESIZE, fields, 0)));
}

} // namespace

} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Allocates the manager's closures and registers them with `PlatformRuntime` under "Terminal". The `cmdMap` field is
/// the Empty constant, which stands for no closure, since the manager has no commands. May collect.
void registerTerminalManager() {
    HPointer initCl = alloc::listNil();
    HPointer effCl = alloc::listNil();
    HPointer selfCl = alloc::listNil();
    HPointer cmdMapCl = alloc::listNil();
    HPointer subMapCl = alloc::listNil();
    Elm::StackRootGuard g({&initCl, &effCl, &selfCl, &cmdMapCl, &subMapCl});
    initCl = alloc::allocClosure(&initEval, 0);
    effCl = alloc::allocClosure(&onEffectsEval, 4);
    selfCl = alloc::allocClosure(&onSelfMsgEval, 3);
    subMapCl = alloc::allocClosure(&subMapEval, 2);
    PlatformRuntime::ManagerInfo info{enc(initCl), enc(effCl), enc(selfCl),
                                      enc(cmdMapCl), enc(subMapCl)};
    PlatformRuntime::instance().registerManager("Terminal", info);   // Nothing has allocated since `info` was encoded.
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_Terminal() {
    ECO_KERNEL_GUARD(
        registerTerminalManager();
        return enc(alloc::unit());
    )
}
