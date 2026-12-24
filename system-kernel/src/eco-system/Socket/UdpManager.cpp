//===- UdpManager.cpp - The C++ effect manager of Socket.Udp --------------===//
//
// The state is one `ManagerState`, kept in a `Registry` because it holds heap references between calls. The state that
// `PlatformRuntime` keeps for a manager is not used: here it is always unit.
//
// Nothing is delivered during an update. If a subscribed socket already has held datagrams,
// `udpTablesSyncSubscriptions` only asks the socket event drain to deliver them.
//
// A delivery can change the subscriptions it is working through. A message runs the program's `update`, and the
// subscriptions that follow from it replace the state, so a delivery works from its own rooted copy of the taggers.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/UdpManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Socket/Udp.hpp"

#include <map>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

using namespace UdpManager;

/// What the last update gave the manager: its router, the value through which messages are sent to the program, and the
/// taggers of the current subscriptions. The words are encoded heap references, which the registry's scanner keeps
/// current.
struct ManagerState {
    uint64_t routerEnc = 0;   ///< 0 until the first update.
    std::map<int64_t, std::vector<uint64_t>> taggers;   ///< By socket id, in subscription order.

    /// Calls `f` on the router word, which may be 0, and on every tagger word, as `Registry` requires of an entry.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& kv : taggers)
            for (auto& w : kv.second) f(w);
    }
};

/// Returns the registry that holds the state. It is made on first use and never destroyed, so the reference stays
/// valid.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-socket-udp-manager");   // leaky
    return *r;
}

/// Returns the manager's state, making an empty one if there is none, as on the first call and the first after a heap
/// reset. The reference is valid until the registry is next used after a heap reset.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

// --- Manager closures ------------------------------------------------------------

/// Returns a Task that succeeds with unit, the manager's initial state. It is the manager's `init`, a closure of no
/// arguments.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Replaces the manager's router with `args[0]` and its taggers with those of the subscriptions `args[2]`, brings the
/// UDP sockets in line with them, and returns a Task that succeeds with unit. An element whose constructor is not
/// `OnMessage` is skipped. On Windows it ends the process if there is any subscription.
///
/// It is the manager's `onEffects : Router -> List (MyCmd msg) -> List (MySub msg) -> () -> Task Never ()`. The
/// commands `args[1]` and the state `args[3]` are not read.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &subs);

    // Neither the cursor nor the words in `wanted` are seen by the collector, so nothing may allocate on the Elm heap
    // from here until `wanted` has been moved into the state.
    std::map<int64_t, std::vector<uint64_t>> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor != CTOR_ON_MESSAGE) continue;
        wanted[sub->values[ON_MESSAGE_SOCKET_FIELD].i].push_back(
            enc(sub->values[ON_MESSAGE_TAGGER_FIELD].p));
    }

#if defined(_WIN32)
    // A subscription has no way to report an error to the program.
    if (!wanted.empty())
        ::Eco::Kernel::reportFatal("eco/system: Socket.Udp.onMessage is not supported on Windows yet");
#endif

    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        st.taggers = std::move(wanted);
    }
    ensureUdpTables();
    udpTablesSyncSubscriptions();

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Returns a Task that succeeds with the state `args[2]`, unchanged. It is the manager's
/// `onSelfMsg : Router -> Never -> () -> Task Never ()`. The manager sends itself no messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}


/// Returns an `OnMessage` for the same socket as the subscription `args[1]`, whose tagger applies `args[0]` to the
/// result of the old one. A value with another constructor is returned unchanged. It is the manager's
/// `subMap : (a -> b) -> MySub a -> MySub b`.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer old = alloc::listNil();
    HPointer composed = alloc::listNil();
    int64_t socketId = 0;
    Elm::StackRootGuard g({&f, &sub, &old, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));   // not rooted: nothing in this block allocates
        if (s->ctor != CTOR_ON_MESSAGE) return reinterpret_cast<void*>(enc(sub));
        socketId = s->values[ON_MESSAGE_SOCKET_FIELD].i;
        old = s->values[ON_MESSAGE_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, old);
    std::vector<Unboxable> fields{alloc::unboxedInt(socketId), alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(CTOR_ON_MESSAGE, fields, ON_MESSAGE_MASK)));
}

} // namespace

bool udpManagerHasSubscribers(int64_t socketId) {
    ManagerState& st = state();
    if (st.routerEnc == 0) return false;
    auto it = st.taggers.find(socketId);
    return it != st.taggers.end() && !it->second.empty();
}

void udpManagerDeliver(int64_t socketId, HPointer& dgramT) {
    if (!udpManagerHasSubscribers(socketId)) return;
    HPointer router = alloc::listNil();
    Elm::StackRootGuard g(&router);
    // `taggers` is not rooted until its range is pushed, so nothing may allocate on the Elm heap before that.
    ManagerState& st = state();
    const std::vector<uint64_t>& words = st.taggers[socketId];
    std::vector<HPointer> taggers;
    taggers.reserve(words.size());
    for (uint64_t w : words) taggers.push_back(dec(w));
    router = dec(st.routerEnc);
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        {
            // The message is passed on in the kind the tagger returns, so an Int, Float or Char stays raw.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(dgramT);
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

/// Makes the manager's closures and registers them under "Socket.Udp". There are no commands, so `cmdMap` is left as
/// the empty list, which `PlatformRuntime::ManagerInfo` takes to mean that there is no such closure.
void registerUdpManager() {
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
    // From here to the registration nothing may allocate: the words in `info` are not roots.
    PlatformRuntime::ManagerInfo info{enc(initCl), enc(effCl), enc(selfCl),
                                      enc(cmdMapCl), enc(subMapCl)};
    PlatformRuntime::instance().registerManager("Socket.Udp", info);
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_Socket_Udp() {
    ECO_KERNEL_GUARD(
        registerUdpManager();
        return enc(alloc::unit());
    )
}
