//===- SocketManager.cpp - The C++ effect manager of Socket ---------------===//
//
// The router and the taggers are kept between calls as encoded heap words in a `Registry`, whose scanner keeps them
// alive and up to date. The registry empties itself at its first use after a heap reset, and `state` then creates a
// new, empty state.
//
// `onEffects` runs no Elm code. It stores the subscriptions and leaves any connection already waiting for a subscriber
// to be delivered later, by the socket event drain. Elm code runs only in `socketManagerDeliver`: there each message
// runs the program's `update`, after which the platform may call `onEffects` again, so the subscriptions can change
// before the delivery is over.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/SocketManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Socket/SocketTables.hpp"

#include <map>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

using namespace SocketManager;

/// Everything the manager keeps between calls.
struct ManagerState {
    uint64_t routerEnc = 0;   ///< The encoded router, for sending to the program. 0 until the first `onEffects`.
    /// The encoded taggers of the current subscriptions, by listener id, in the order of the subscription list.
    std::map<int64_t, std::vector<uint64_t>> taggers;

    /// Calls `f` on every encoded heap word the state holds, as `Registry` requires of an entry.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& kv : taggers)
            for (auto& w : kv.second) f(w);
    }
};

/// Returns the registry that holds the manager's state. The reference is valid for the life of the process.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-socket-manager");   // never deleted
    return *r;
}

/// Returns the manager's state, which is empty on the first call and on the first after a heap reset. The reference is
/// valid until the registry is first used after the next heap reset.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

// --- Manager closures ------------------------------------------------------------

/// Evaluates `init`, of Elm type `Task Never ()`: returns a Task that succeeds with `()`. The manager's state is kept
/// in C++, so the state the platform keeps for it is only `()`.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onEffects : Router -> List (MyCmd msg) -> List (MySub msg) -> () -> Task Never ()`.
///
/// Makes the taggers of the given subscriptions the manager's current ones, in place of all it held, keeps the router
/// for sending messages, and brings the listeners in line through `socketTablesSyncSubscriptions`. The commands and the
/// state are not read, since the manager has no commands. On Windows the process ends if there is any `OnConnection`.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &subs);

    // Nothing allocates on the Elm heap from here until `wanted` is in the registry, so the cursor stays valid and the
    // unrooted words in `wanted` stay current.
    std::map<int64_t, std::vector<uint64_t>> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor != CTOR_ON_CONNECTION) continue;
        wanted[sub->values[ON_CONNECTION_LISTENER_FIELD].i].push_back(
            enc(sub->values[ON_CONNECTION_TAGGER_FIELD].p));
    }

#if defined(_WIN32)
    if (!wanted.empty())
        ::Eco::Kernel::reportFatal("eco/system: Socket.onConnection is not supported on Windows yet");
#endif

    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        st.taggers = std::move(wanted);
    }
    ensureSocketTables();
    socketTablesSyncSubscriptions();

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onSelfMsg : Router -> Never -> () -> Task Never ()`: returns a Task that succeeds with the given state.
/// The manager sends itself no messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}


/// Evaluates `subMap : (a -> b) -> MySub a -> MySub b`: returns a subscription to the same listener whose tagger
/// applies the given function to the message of the old one. A value that is not an `OnConnection` is returned as it
/// is.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer old = alloc::listNil();
    HPointer composed = alloc::listNil();
    int64_t listenerId = 0;
    Elm::StackRootGuard g({&f, &sub, &old, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));   // stale once `composeTaggers` allocates
        if (s->ctor != CTOR_ON_CONNECTION) return reinterpret_cast<void*>(enc(sub));
        listenerId = s->values[ON_CONNECTION_LISTENER_FIELD].i;
        old = s->values[ON_CONNECTION_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, old);
    std::vector<Unboxable> fields{alloc::unboxedInt(listenerId), alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(CTOR_ON_CONNECTION, fields, ON_CONNECTION_MASK)));
}

} // namespace

bool socketManagerHasSubscribers(int64_t listenerId) {
    ManagerState& st = state();
    if (st.routerEnc == 0) return false;
    auto it = st.taggers.find(listenerId);
    return it != st.taggers.end() && !it->second.empty();
}

void socketManagerDeliver(int64_t listenerId, HPointer& connT) {
    if (!socketManagerHasSubscribers(listenerId)) return;
    HPointer router = alloc::listNil();
    Elm::StackRootGuard g(&router);
    // The loop works from a rooted copy, because a message can make the program change its subscriptions, and
    // `onEffects` then replaces `st.taggers`. The taggers copied here are all still called in that case. Nothing may
    // allocate on the Elm heap between decoding the words and pushing the range, since a collection would leave the
    // copy stale.
    ManagerState& st = state();
    const std::vector<uint64_t>& words = st.taggers[listenerId];
    std::vector<HPointer> taggers;
    taggers.reserve(words.size());
    for (uint64_t w : words) taggers.push_back(dec(w));
    router = dec(st.routerEnc);
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        {
            // The message type may be Int, Float or Char, and such a message must stay raw, so it is passed on as a
            // `KSlot` and never held as an `HPointer`.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(connT);
            const Elm::Platform::KSlot msgSlot = Elm::Platform::callClosureK(taggers[i], &taggerArg, 1);
            PlatformRuntime::instance().sendToApp(router, msgSlot);
        }
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Registers the manager's closures under the home "Socket". May collect. There is no `cmdMap` closure, since the
/// manager has no commands.
void registerSocketManager() {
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
    PlatformRuntime::instance().registerManager("Socket", info);   // nothing allocates after the words are encoded
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_Socket() {
    ECO_KERNEL_GUARD(
        registerSocketManager();
        return enc(alloc::unit());
    )
}
