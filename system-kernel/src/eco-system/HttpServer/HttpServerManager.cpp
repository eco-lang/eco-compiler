//===- HttpServerManager.cpp - The C++ effect manager of Http.Server ------===//
//
// What the manager remembers between calls, the router and every server's taggers, is one entry of a `Registry`. The
// collector therefore keeps those values alive, and updates their encoded words when it moves them. A word copied out
// of the entry is not updated, so a function that copies one roots the copy before anything allocates on the Elm heap,
// and a function that stores new words does so before anything has allocated there since it read them.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpServer/HttpServerManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/HttpServer/HttpTables.hpp"

#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

using namespace HttpServerManager;
using HttpSrv::RequestData;

/// What the manager was given by the last `onEffects`: its router, and the taggers of the program's subscriptions. Both
/// are held as encoded HPointer words.
struct ManagerState {
    uint64_t routerEnc = 0;  ///< 0 until the first `onEffects`.
    std::map<int64_t, std::vector<uint64_t>> taggers;  ///< By server id, each list in subscription order.

    /// Calls `f` on every encoded word the state holds, as `Registry` requires.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& kv : taggers)
            for (auto& w : kv.second) f(w);
    }
};

/// Returns the registry that holds the manager's state, creating it on the first call. It is never deleted, as
/// `Registry` requires, so the reference stays valid.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-http-server-manager");
    return *r;
}

/// Returns the manager's one state entry, creating an empty one if there is none: on the first call, and on the first
/// after a heap reset. The reference is valid until the registry is next used after a heap reset.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

/// Returns whether an `OnRequest` subscription among those of the last `onEffects` names `serverId`; false before the
/// first `onEffects`. Installed as `HttpManagerHooks::hasSubscriber`.
bool hasSubscriber(int64_t serverId) {
    ManagerState& st = state();
    if (st.routerEnc == 0) return false;
    auto it = st.taggers.find(serverId);
    return it != st.taggers.end() && !it->second.empty();
}

// --- Delivery -------------------------------------------------------------------

/// Returns a `Bytes` value holding a copy of `b`: a new object, or the embedded empty constant when `b` is empty. A GC
/// point when `b` is not empty.
HPointer makeBytes(const std::string& b) {
    if (b.empty()) return alloc::emptyBytes();
    alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(b.size());
    std::memcpy(bb.bytes, b.data(), b.size());
    return bb.hp;
}

/// Delivers request `key` of `serverId`, described by `ev`, to the program. Installed as `HttpManagerHooks::deliver`.
///
/// Every tagger the server has on entry is called, in subscription order, on one tagger argument built from `ev`. After
/// each call the result is sent to the program and the scheduler is drained, before the next tagger is called. This
/// runs Elm code, which may change the subscriptions; the taggers that are called stay those of entry. Does nothing
/// when the server has no tagger.
void deliver(int64_t serverId, int64_t key, const RequestData& ev) {
    {   // `find`, not `[]`, which would leave an empty entry for a server nobody subscribes to.
        ManagerState& st = state();
        auto it = st.taggers.find(serverId);
        if (it == st.taggers.end() || it->second.empty()) return;
    }
    HPointer router = alloc::listNil();
    HPointer arg = alloc::listNil();
    HPointer hdrs = alloc::listNil();
    HPointer body = alloc::listNil();
    HPointer mu = alloc::listNil();
    HPointer hb = alloc::listNil();
    HPointer name = alloc::listNil();
    HPointer value = alloc::listNil();
    HPointer values = alloc::listNil();
    HPointer kfu = alloc::listNil();
    Elm::StackRootGuard g({&router, &arg, &hdrs, &body, &mu, &hb, &name, &value, &values, &kfu});
    auto& rs = Allocator::instance().getRootSet();

    {
        std::vector<HPointer> ptrs(ev.headers.size(), alloc::listNil());
        size_t saved = rs.stackRangePoint();
        rs.pushStackRootRange(ptrs.data(), ptrs.size(), ~0ULL);
        for (size_t i = 0; i < ev.headers.size(); ++i) {
            name = alloc::allocStringFromUTF8(ev.headers[i].first);
            value = alloc::allocStringFromUTF8(ev.headers[i].second);
            values = alloc::cons(alloc::boxed(value), alloc::listNil(), true);
            ptrs[i] = alloc::tuple2(alloc::boxed(name), alloc::boxed(values), 0);
        }
        hdrs = alloc::listFromPointers(ptrs);
        rs.restoreStackRangePoint(saved);
    }
    body = makeBytes(ev.body);
    hb = alloc::tuple2(alloc::boxed(hdrs), alloc::boxed(body), 0);
    name = alloc::allocStringFromUTF8(ev.method);
    value = alloc::allocStringFromUTF8(ev.url);
    mu = alloc::tuple2(alloc::boxed(name), alloc::boxed(value), 0);
    name = alloc::allocStringFromUTF8(ev.upgrade);
    kfu = alloc::tuple3(alloc::unboxedInt(key), alloc::unboxedInt(ev.flags), alloc::boxed(name),
                        TAGGER_KEY_MASK);
    arg = alloc::tuple3(alloc::boxed(mu), alloc::boxed(hb), alloc::boxed(kfu), TAGGER_ARG_MASK);

    // The taggers are copied, since the Elm code run below may lead to an `onEffects` that replaces them. Nothing
    // allocates on the Elm heap between the decodes and the range push, so the copies are current when they become
    // roots. Building the argument ran no Elm code, so the taggers found on entry are still there.
    ManagerState& st = state();
    const std::vector<uint64_t>& words = st.taggers.find(serverId)->second;
    std::vector<HPointer> taggers;
    taggers.reserve(words.size());
    for (uint64_t w : words) taggers.push_back(dec(w));
    router = dec(st.routerEnc);
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        {
            // The message goes on in the kind the tagger returns it in, as `sendToApp` requires: one that is an Int,
            // Float or Char stays raw.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(arg);
            const Elm::Platform::KSlot msgSlot = Elm::Platform::callClosureK(taggers[i], &taggerArg, 1);
            PlatformRuntime::instance().sendToApp(router, msgSlot);
        }
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

// --- Manager closures -----------------------------------------------------------

/// Evaluates `init`: returns a task that succeeds with `()`. That is the manager's state as `PlatformRuntime` sees it,
/// a placeholder, since the real state is `ManagerState`.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onEffects router cmds subs state`: makes `subs` the current subscriptions and starts the responses in
/// `cmds`. Returns a task that succeeds with `()`; `state` is not read.
///
/// It stores `router` and the taggers of `subs` in place of the earlier ones, and tells `HttpTables` that the
/// subscriptions have changed. Then it spawns a process for the task of each command, in order, and drains the
/// scheduler if there was one. On Windows an `OnRequest` in `subs` is a fatal error.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer cmds = dec(args[1]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &cmds, &subs);

    // Nothing allocates on the Elm heap from here until the taggers are stored, so the words in `wanted`, which are not
    // rooted, stay current.
    std::map<int64_t, std::vector<uint64_t>> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor != CTOR_ON_REQUEST) continue;
        wanted[sub->values[ON_REQUEST_SERVER_FIELD].i].push_back(
            enc(sub->values[ON_REQUEST_TAGGER_FIELD].p));
    }

#if defined(_WIN32)
    // Fatal, because a subscription has no way to report a failure to the program.
    if (!wanted.empty())
        ::Eco::Kernel::reportFatal("eco/system: Http.Server.onRequest is not supported on Windows yet");
#endif

    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        st.taggers = std::move(wanted);
    }
    HttpSrv::httpTablesSubscriptionsChanged();

    // Spawning allocates, so the list is walked with a rooted cursor.
    bool spawned = false;
    {
        alloc::RootedListCursor c(cmds);
        Unboxable head;
        u8 kind;
        while (c.read(head, kind)) {
            // `task` needs no root: nothing allocates on the Elm heap before `rawSpawn`, which keeps it current itself.
            HPointer task;
            {
                Custom* cmd = static_cast<Custom*>(Allocator::resolveFast(head.p));
                task = cmd->values[RESPOND_TASK_FIELD].p;
            }
            Scheduler::instance().rawSpawn(task);
            spawned = true;
            c.advance();
        }
    }
    if (spawned) Scheduler::instance().drain();

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onSelfMsg router msg state`: returns a task that succeeds with `state`, ignoring `msg`. The manager sends
/// itself no messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}

/// Evaluates `cmdMap f cmd`: returns `cmd` unchanged, since a `Respond` produces no message for `f` to change.
void* cmdMapEval(void* args[]) {
    return args[1];
}


/// Evaluates `subMap f sub`: returns an `OnRequest` with the server id of `sub`, whose tagger applies the tagger of
/// `sub` and then `f`. A `sub` with another constructor is returned unchanged.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer old = alloc::listNil();
    HPointer composed = alloc::listNil();
    int64_t serverId = 0;
    Elm::StackRootGuard g({&f, &sub, &old, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));
        if (s->ctor != CTOR_ON_REQUEST) return reinterpret_cast<void*>(enc(sub));
        serverId = s->values[ON_REQUEST_SERVER_FIELD].i;
        old = s->values[ON_REQUEST_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, old);
    std::vector<Unboxable> fields{alloc::unboxedInt(serverId), alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(CTOR_ON_REQUEST, fields, ON_REQUEST_MASK)));
}

} // namespace


} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Does the work of `Eco_System_registerManager_Http_Server`, without its guard against exceptions. A GC point.
void registerHttpServerManager() {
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
    PlatformRuntime::instance().registerManager("Http.Server", info);
    HttpSrv::HttpManagerHooks hooks;
    hooks.hasSubscriber = &hasSubscriber;
    hooks.deliver = &deliver;
    HttpSrv::setHttpManagerHooks(hooks);
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_Http_Server() {
    ECO_KERNEL_GUARD(
        registerHttpServerManager();
        return enc(alloc::unit());
    )
}
