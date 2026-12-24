//===- WsManager.cpp - The C++ effect manager of WebSocket ----------------===//
//
// The manager keeps two tables of its own. The taggers and the router (the value through which the manager sends
// messages to the program), which are heap values, are kept as encoded words in the single entry of a `Registry`, the
// taggers grouped by WebSocket id and kind. Whether a reader is attached to a WebSocket, whether it has seen the end,
// and the hold are plain data in the `Aux` table. Both tables are emptied at their first use after a heap reset.
// Whether delivery of a close has begun is recorded in `WsTables`, with the close itself.
//
// `onEffects` never calls Elm code: it stores the new subscriptions and then reconciles the WebSockets concerned,
// attaching or detaching the reader and taking or releasing the hold. A close that a new `OnClose` subscription can
// receive at once is delivered from the WebSocket event drain, which `requestWsWork` asks to call `deliverHeldCloses`.
// One that an attached reader holds back is delivered by `readerFn`, when it is given the readable's end, unless the
// reader is detached first. Each delivery sends one message per tagger and runs the scheduler after each, and the
// taggers are read once per delivery, so a subscription change made while it runs does not affect the delivery under
// way.
//
//===----------------------------------------------------------------------===//

#include "eco-system/WebSocket/WsManager.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/WebSocket/WsEvents.hpp"
#include "eco-system/WebSocket/WsTables.hpp"

#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

using namespace WsManager;

/// The encoded taggers of the subscriptions that name one WebSocket, by kind, each in the order of the subscription
/// list `onEffects` was given.
struct Subs {
    std::vector<uint64_t> messages;
    std::vector<uint64_t> closes;
};

/// The manager's heap-holding state: the router of the last `onEffects` (0 before the first) and the taggers of every
/// subscribed WebSocket, by id.
struct ManagerState {
    uint64_t routerEnc = 0;
    std::map<int64_t, Subs> subs;

    /// Calls `f` on every encoded word the state holds, for the registry's scanner.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& kv : subs) {
            for (auto& w : kv.second.messages) f(w);
            for (auto& w : kv.second.closes) f(w);
        }
    }
};

/// Returns the registry that holds the manager's state. It is created on first use and never destroyed.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-websocket-manager");   // leaky
    return *r;
}

/// Returns the manager's state, creating an empty one on first use and after a heap reset, which empties the registry.
/// The reference is valid until the next heap reset.
ManagerState& state() {
    static int64_t id = 0;
    auto& r = registry();
    if (ManagerState* s = r.find(id)) return *s;
    id = r.insert(ManagerState{});
    return *r.find(id);
}

/// The manager's own plain data about one WebSocket: the state of its reader, and its hold.
struct Aux {
    bool attached = false;      ///< The subscription reader was attached to `readableId` and not detached since.
    int64_t readableId = 0;     ///< Meaningful only while `attached`.
    HoldToken hold = kNoHold;   ///< `kNoHold` when none is taken.
    bool ended = false;         ///< The reader has seen the readable's end or failure. Cleared by the next attach.
};

/// The `Aux` entries, by WebSocket id, and the heap generation they belong to.
struct AuxTable {
    std::map<int64_t, Aux> m;
    uint64_t gen = 0;
    bool init = false;   ///< `gen` has been set, by the first call of `aux`.
};

/// Returns the `Aux` entries of the current heap generation, discarding all of them first if the generation has changed
/// since the last call. The holds of discarded entries need no release, because a heap reset voids every hold
/// (`Liveness.hpp`). The reference stays valid for the life of the process, though a later call may empty the map.
std::map<int64_t, Aux>& aux() {
    static auto* t = new AuxTable();   // leaky
    uint64_t g = currentHeapGeneration();
    if (!t->init || t->gen != g) {
        t->init = true;
        t->gen = g;
        t->m.clear();
    }
    return t->m;
}

/// Returns the taggers of WebSocket `wsId`, or null if no subscription names it. The pointer is valid until the next
/// `onEffects` or heap reset, and running Elm code may cause an `onEffects`.
const Subs* subsOf(int64_t wsId) {
    ManagerState& st = state();
    auto it = st.subs.find(wsId);
    return it == st.subs.end() ? nullptr : &it->second;
}

// --- Delivery ---------------------------------------------------------------------

/// Applies each close tagger (if `closes`) or each message tagger of WebSocket `wsId` to `arg`, sends the result to the
/// program and runs the scheduler, one tagger at a time in subscription order. The taggers are those subscribed when
/// the call starts, even if Elm code run by the call changes the subscriptions. Does nothing before the first
/// `onEffects`. `arg` must be rooted by the caller, because it is read again for each tagger.
void deliver(int64_t wsId, bool closes, HPointer& arg) {
    std::vector<HPointer> taggers;
    HPointer router = alloc::listNil();
    Elm::StackRootGuard g(&router);
    {
        // Nothing allocates from here to the range push, so the decoded taggers stay valid.
        const Subs* s = subsOf(wsId);
        if (!s || state().routerEnc == 0) return;
        const std::vector<uint64_t>& words = closes ? s->closes : s->messages;
        taggers.reserve(words.size());
        for (uint64_t w : words) taggers.push_back(dec(w));
        router = dec(state().routerEnc);
    }
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        {
            // The message is sent in the kind the tagger returned: a program's message may be a raw Int, Float or Char.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(arg);
            const Elm::Platform::KSlot msgSlot = Elm::Platform::callClosureK(taggers[i], &taggerArg, 1);
            PlatformRuntime::instance().sendToApp(router, msgSlot);
        }
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

// Declared ahead of `readerFn`, which calls them; their comments are at their definitions.
void deliverClose(int64_t wsId);
bool reconcile(int64_t wsId);

/// Returns whether a close of WebSocket `wsId` must wait for the reader: one is attached and has not yet seen the
/// readable's end, so messages received before the close may still be on their way to it.
bool closeWaitsForReader(int64_t wsId) {
    auto& table = aux();
    auto it = table.find(wsId);
    return it != table.end() && it->second.attached && !it->second.ended;
}

/// Serves as the subscription reader (`ReaderFn`) of a WebSocket's readable. `ctx` is the WebSocket id itself, cast to
/// a pointer, not an address.
///
/// Delivers each chunk to the message taggers as `( tag, text, bytes )`. At the readable's end or failure, records that
/// the end was seen, delivers the close if the WebSocket has ended, its close is undelivered and some `OnClose`
/// subscription names it, and reconciles the WebSocket. Calls Elm code.
void readerFn(int64_t, ChannelResult& r, void* ctx) {
    int64_t wsId = static_cast<int64_t>(reinterpret_cast<intptr_t>(ctx));
    if (r.eof || r.err != 0) {
        aux()[wsId].ended = true;
        WsEntry* e = findWs(wsId);
        const Subs* s = subsOf(wsId);
        if (e && e->closed && !e->closeDelivered && s && !s->closes.empty()) deliverClose(wsId);
        (void)reconcile(wsId);
        return;
    }
    HPointer str = alloc::listNil(), bytes = alloc::listNil(), arg = alloc::listNil();
    Elm::StackRootGuard g({&str, &bytes, &arg});
    if (r.text) {
        str = alloc::allocStringFromUTF8(r.bytes);
        bytes = alloc::emptyBytes();
    } else {
        str = alloc::emptyString();
        if (r.bytes.empty()) {
            bytes = alloc::emptyBytes();
        } else {
            alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(r.bytes.size());
            std::memcpy(bb.bytes, r.bytes.data(), r.bytes.size());
            bytes = bb.hp;
        }
    }
    arg = alloc::tuple3(alloc::unboxedInt(r.tag), alloc::boxed(str), alloc::boxed(bytes), MESSAGE_ARG_MASK);
    deliver(wsId, /*closes=*/false, arg);
}

/// Returns whether a delivery to the close taggers of WebSocket `wsId` would run any: an `OnClose` subscription names
/// it and `onEffects` has run.
bool hasCloseTaggers(int64_t wsId) {
    const Subs* s = subsOf(wsId);
    return s && !s->closes.empty() && state().routerEnc != 0;
}

/// Delivers `info` to the close taggers of WebSocket `wsId` as `( code, reason, clean )`. Calls Elm code.
void deliverCloseInfo(int64_t wsId, const WsCloseInfo& info) {
    HPointer reason = alloc::listNil(), arg = alloc::listNil();
    Elm::StackRootGuard g(&reason, &arg);
    reason = alloc::allocStringFromUTF8(info.reason);
    arg = alloc::tuple3(alloc::unboxedInt(info.code), alloc::boxed(reason),
                        alloc::boxed(info.clean ? alloc::elmTrue() : alloc::elmFalse()), CLOSE_ARG_MASK);
    deliver(wsId, /*closes=*/true, arg);
}

/// Delivers the close of WebSocket `wsId` to its close taggers, and marks it delivered, unless the WebSocket has no
/// entry or has not ended, its close was already delivered, or no tagger would run. In the last case, for
/// example because Elm code run by an earlier delivery dropped the subscription, the close stays held for a later
/// subscriber. Does not check whether a reader holds the close back; that is for the caller.
///
/// The close is marked delivered before any tagger runs, so that a delivery started from inside one does not deliver it
/// again.
void deliverClose(int64_t wsId) {
    WsEntry* e = findWs(wsId);
    if (!e || !e->closed || e->closeDelivered || !hasCloseTaggers(wsId)) return;
    e->closeDelivered = true;
    WsCloseInfo info = e->info;   // Copied, because running Elm code may erase the entry.
    deliverCloseInfo(wsId, info);
}

/// Does as `deliverClose` for a WebSocket whose entry has been erased: delivers the close kept in its recently closed
/// record, if there is one not yet delivered and a tagger would run, and marks the record delivered.
void deliverRecentClose(int64_t wsId) {
    if (findWs(wsId)) return;
    WsRecentClose* r = wsRecentClose(wsId);
    if (!r || r->delivered || !hasCloseTaggers(wsId)) return;
    r->delivered = true;
    WsCloseInfo info = r->info;   // Copied, because running Elm code may drop the record.
    deliverCloseInfo(wsId, info);
}

/// Returns whether WebSocket `wsId` has no entry but an undelivered close in its recently closed record.
bool recentCloseHeld(int64_t wsId) {
    if (findWs(wsId)) return false;
    const WsRecentClose* r = wsRecentClose(wsId);
    return r && !r->delivered;
}

/// Brings WebSocket `wsId` in line with its subscriptions, without calling Elm code, and returns whether a close
/// subscription is waiting for a close that can be delivered now.
///
/// Tries to attach the reader if a message subscription names the WebSocket, no reader is attached and the table entry
/// has a readable. Detaches the reader if no message subscription names the WebSocket, and takes or releases the hold
/// as the header's file comment describes. If no subscription, reader or hold is then left, erases the `Aux` entry and
/// calls `wsTablesRetire`, which may erase the table entry.
bool reconcile(int64_t wsId) {
    const Subs* s = subsOf(wsId);
    bool hasMsg = s && !s->messages.empty();
    bool hasClose = s && !s->closes.empty();
    auto& table = aux();
    Aux& a = table[wsId];
    WsEntry* e = findWs(wsId);
    if (hasMsg && !a.attached && e && e->readableId != 0) {
        a.attached = attachReader(e->readableId, &readerFn,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(wsId)));
        if (a.attached) {
            a.readableId = e->readableId;
            a.ended = false;
        }
    } else if (!hasMsg && a.attached) {
        detachReader(a.readableId);
        a.attached = false;
    }
    bool waiting = a.attached && !a.ended;
    bool recentHeld = hasClose && !e && recentCloseHeld(wsId);
    bool want = (hasMsg && e && (!e->closed || waiting)) ||
                (hasClose && e && !(e->closed && e->closeDelivered)) || recentHeld;
    if (want && a.hold == kNoHold) {
        a.hold = Scheduler::instance().acquireHold(HoldKind::Subscription, "WebSocket.subscription");
    } else if (!want && a.hold != kNoHold) {
        Scheduler::instance().releaseHold(a.hold);
        a.hold = kNoHold;
    }
    bool held = (hasClose && e && e->closed && !e->closeDelivered && !waiting) || recentHeld;
    if (!hasMsg && !hasClose && !a.attached && a.hold == kNoHold) {
        table.erase(wsId);
        wsTablesRetire(wsId);
    }
    return held;
}

/// Delivers every close that a close subscription is waiting for and that no reader holds back, those of WebSockets
/// whose entries have been erased included, and reconciles each WebSocket a close subscription named when the call
/// started. It is the work `onEffects` asks the WebSocket event drain for. Calls Elm code.
void deliverHeldCloses() {
    std::vector<int64_t> ids;
    for (auto& kv : state().subs) {
        if (!kv.second.closes.empty()) ids.push_back(kv.first);
    }
    for (int64_t id : ids) {
        WsEntry* e = findWs(id);
        if (!e) {
            deliverRecentClose(id);
        } else if (e->closed && !e->closeDelivered && !closeWaitsForReader(id)) {
            deliverClose(id);
        }
        (void)reconcile(id);
    }
}

// --- Manager closures --------------------------------------------------------------

/// Returns a Task that succeeds with Unit, the manager's state, which is never used. The evaluator of `init`.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Replaces the manager's router and subscriptions. The evaluator of `onEffects`, whose `args` are the router, the
/// commands, the list of `MySub` and the state; the commands and the state are ignored.
///
/// Reconciles every WebSocket that was or is subscribed or has an `Aux` entry, and asks the WebSocket event drain to
/// deliver held closes if any are now due. Returns a Task that succeeds with Unit. A list element whose constructor tag
/// is neither `MySub` constructor's is skipped.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &subs);

    // Nothing allocates during the walk, so the resolved objects stay valid while their fields are copied out.
    std::map<int64_t, Subs> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor != CTOR_ON_MESSAGE && sub->ctor != CTOR_ON_CLOSE) continue;
        Subs& s = wanted[sub->values[SUB_WS_FIELD].i];
        uint64_t w = enc(sub->values[SUB_TAGGER_FIELD].p);
        (sub->ctor == CTOR_ON_MESSAGE ? s.messages : s.closes).push_back(w);
    }

    std::set<int64_t> ids;
    {
        // Nothing allocates while `st` is in use.
        ManagerState& st = state();
        for (auto& kv : st.subs) ids.insert(kv.first);
        st.routerEnc = enc(router);
        st.subs = std::move(wanted);
        for (auto& kv : st.subs) ids.insert(kv.first);
    }
    ensureWsTables();
    for (auto& kv : aux()) ids.insert(kv.first);
    bool held = false;
    for (int64_t id : ids) held = reconcile(id) || held;
    if (held) requestWsWork(&deliverHeldCloses);

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Returns a Task that succeeds with the state, `args[2]`. The evaluator of `onSelfMsg`, whose `args` are the router,
/// the message and the state. This manager sends itself no messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}


/// Returns the subscription `args[1]` with its messages mapped by the function `args[0]`: the same constructor and
/// WebSocket id, and a tagger that applies the function to what the old tagger returns. The evaluator of
/// `subMap : (a -> b) -> MySub a -> MySub b`. A value whose constructor tag is neither `MySub` constructor's is
/// returned unchanged.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer old = alloc::listNil();
    HPointer composed = alloc::listNil();
    int64_t wsId = 0;
    uint16_t ctor = 0;
    Elm::StackRootGuard g({&f, &sub, &old, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));   // nothing in this block allocates
        if (s->ctor != CTOR_ON_MESSAGE && s->ctor != CTOR_ON_CLOSE)
            return reinterpret_cast<void*>(enc(sub));
        ctor = s->ctor;
        wsId = s->values[SUB_WS_FIELD].i;
        old = s->values[SUB_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, old);
    std::vector<Unboxable> fields{alloc::unboxedInt(wsId), alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(ctor, fields, SUB_MASK)));
}

} // namespace

void wsManagerOnClosed(int64_t wsId) {
    const Subs* s = subsOf(wsId);
    if (s && !s->closes.empty() && !closeWaitsForReader(wsId)) deliverClose(wsId);
    (void)reconcile(wsId);
}

bool wsManagerHasSubscribers(int64_t wsId) {
    const Subs* s = subsOf(wsId);
    return s && (!s->messages.empty() || !s->closes.empty());
}

} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Allocates the manager's closures and registers them under "WebSocket". The cmdMap is the empty list, which
/// means none, since the manager has no commands.
void registerWsManager() {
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
    PlatformRuntime::instance().registerManager("WebSocket", info);   // Nothing allocates after the words are encoded.
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_WebSocket() {
    ECO_KERNEL_GUARD(
        registerWsManager();
        return enc(alloc::unit());
    )
}
