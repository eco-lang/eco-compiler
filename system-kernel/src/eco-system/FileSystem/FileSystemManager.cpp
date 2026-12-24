//===- FileSystemManager.cpp - The C++ effect manager of `FileSystem` ----===//
//
// The manager's state is kept in C++, and the state that the platform runtime keeps for it is only `()`. The C++
// state holds Elm values between calls (the router and the taggers), so it lives in a `Registry`, as its one entry,
// where the collector keeps them alive and updates them.
//
// A collection may move a heap object, so an address obtained by resolving a heap word is used only until the next
// allocation or call into Elm. The functions below that read heap objects first copy out the words they need, then
// root them or store them in the registry, and only then allocate or call Elm.
//
//===----------------------------------------------------------------------===//

#include "eco-system/FileSystem/FileSystemManager.hpp"

#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/FileSystem/WatchService.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

using namespace FileSystemManager;
using Fs::WatchEvent;
using Fs::WatchService;

/// What identifies a watch: the watched path as the subscription gives it, and whether the watch is recursive. Paths
/// are compared as text, so two spellings of one path make two watches.
using WatchKey = std::pair<std::string, bool>;

/// The watch of one key, with the subscriptions that share it.
struct WatchEntry {
    int64_t watchId = 0;    ///< 0 when the path could not be watched, or after `stopWatch`.
    HoldToken hold = kNoHold;   ///< Keeps the program running. `kNoHold` when `watchId` is 0.
    std::vector<uint64_t> taggers;   ///< Encoded, in the order of the subscription list.
};

/// Everything the manager keeps between calls.
struct ManagerState {
    uint64_t routerEnc = 0;   ///< The encoded router, for sending to the program. 0 until the first `onEffects`.
    std::map<WatchKey, WatchEntry> watches;

    /// Calls `f` on every encoded heap word the state holds, as `Registry` requires of an entry.
    template <typename F>
    void forEachWord(F&& f) {
        f(routerEnc);
        for (auto& kv : watches)
            for (auto& w : kv.second.taggers) f(w);
    }
};

/// Stops the watch of `e` and releases its hold, if it has them, and leaves `e` with neither. Its taggers are kept.
void stopWatch(WatchEntry& e);

/// Stops every watch in `s`. It is the registry's discard hook, called at the first use of the registry after a heap
/// reset, which only tests make. Without it the watches would go on with nothing left to stop them. The reset has
/// already voided their holds, so releasing those does nothing.
void discardState(ManagerState& s) {
    for (auto& kv : s.watches) stopWatch(kv.second);
}

/// Returns the registry that holds the manager's state. The reference is valid for the life of the process.
Registry<ManagerState>& registry() {
    static auto* r = new Registry<ManagerState>("eco-system-file-manager", &discardState);   // never deleted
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

// --- Delivery ----------------------------------------------------------------

/// Sends the program one message for each tagger of the watch that `ev` belongs to, and drains the scheduler's run
/// queue after each. Does nothing if no entry has the event's watch id, as when its watch was stopped after the event
/// was queued. May collect.
///
/// It works from a rooted copy of the taggers, because a message can make the program change its subscriptions, and
/// `onEffects` then replaces the entry's taggers or erases the entry. The taggers copied at the start are all still
/// called in that case.
void deliver(const WatchEvent& ev) {
    ManagerState& st = state();
    if (st.routerEnc == 0) return;
    const WatchEntry* entry = nullptr;
    for (auto& kv : st.watches) {
        if (kv.second.watchId == ev.watchId) {
            entry = &kv.second;
            break;
        }
    }
    if (!entry || entry->taggers.empty()) return;

    std::vector<HPointer> taggers;
    taggers.reserve(entry->taggers.size());
    for (uint64_t w : entry->taggers) taggers.push_back(dec(w));
    HPointer router = dec(st.routerEnc);
    HPointer str = alloc::listNil();
    HPointer arg = alloc::listNil();
    Elm::StackRootGuard g({&router, &str, &arg});
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(taggers.data(), taggers.size(), ~0ULL);
    for (size_t i = 0; i < taggers.size(); ++i) {
        if (ev.hasPath) {
            str = alloc::allocStringFromUTF8(ev.path);
            // The result of `just` needs no root of its own: `tuple2` roots its arguments.
            arg = alloc::tuple2(alloc::unboxedInt(ev.kind),
                                alloc::boxed(alloc::just(alloc::boxed(str), true)), 0x1);
        } else {
            arg = alloc::tuple2(alloc::unboxedInt(ev.kind), alloc::boxed(alloc::nothing()), 0x1);
        }
        {
            // The message goes on in the kind the tagger returns it in, since a message type that wraps one Int, Float
            // or Char can be compiled to the raw value.
            const Elm::Platform::KSlot taggerArg = Elm::Platform::boxedSlot(arg);
            const Elm::Platform::KSlot msgSlot = Elm::Platform::callClosureK(taggers[i], &taggerArg, 1);
            PlatformRuntime::instance().sendToApp(router, msgSlot);
        }
        Scheduler::instance().drain();
    }
    rs.restoreStackRangePoint(saved);
}

/// Delivers every queued watch event to the program. It is this manager's drain function, as `DrainFn` describes. A C++
/// exception from a delivery ends the process with a fatal error instead of unwinding into the scheduler's loop.
void watchDrain() {
    std::vector<WatchEvent> evs;
    WatchService::instance().drain(evs);
    for (auto& ev : evs) {
        try {
            deliver(ev);
        } catch (const std::exception& e) {
            ::Eco::Kernel::reportFatal(e.what());
        } catch (...) {
            ::Eco::Kernel::reportFatal("unknown native exception in FileSystem watch delivery");
        }
    }
}

/// Returns whether `watchDrain` has anything to do. It is the matching ready predicate, as `ReadyFn` describes, so it
/// may be called with the scheduler's lock held; it takes no lock itself.
bool watchReady() {
    return WatchService::instance().hasEvents();
}

// --- Manager closures ----------------------------------------------------------

// The evaluators of the closures that `PlatformRuntime::ManagerInfo` describes. Each takes its arguments as encoded
// heap words and returns one.

/// Evaluates `init`: returns a Task that succeeds with `()`.
void* initEval(void*[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

void stopWatch(WatchEntry& e) {
    if (e.watchId != 0) WatchService::instance().remove(e.watchId);
    if (e.hold != kNoHold) Scheduler::instance().releaseHold(e.hold);
    e.watchId = 0;
    e.hold = kNoHold;
}

/// Evaluates `onEffects router cmds subs state`: makes the watches match `subs`, and returns a Task that succeeds with
/// `()`. The watches have changed when this returns, before the Task is run.
///
/// The watch of a key that no subscription has any more is stopped. A new key gets a watch and, if its path can be
/// watched, a hold. A key that stays keeps its watch, or its failure to get one, and takes the taggers of its current
/// subscriptions. `cmds` and `state` are not used. On Windows a list with any `Watch` in it is a fatal error.
void* onEffectsEval(void* args[]) {
    HPointer router = dec(args[0]);
    HPointer subs = dec(args[2]);
    Elm::StackRootGuard g(&router, &subs);

    // Nothing in this walk allocates on the Elm heap, nor does anything before the taggers are in the registry, so the
    // words in `wanted` stay current without being roots.
    std::map<WatchKey, std::vector<uint64_t>> wanted;
    for (alloc::ListCursor c(subs); !c.done(); c.next()) {
        void* obj = Allocator::resolveFast(c.current().p);
        Custom* sub = static_cast<Custom*>(obj);
        if (sub->ctor != CTOR_WATCH) continue;
        std::string path = toStdString(sub->values[WATCH_PATH_FIELD].p);
        bool recursive = alloc::boolValue(sub->values[WATCH_RECURSIVE_FIELD].p);
        wanted[WatchKey{std::move(path), recursive}].push_back(enc(sub->values[WATCH_TAGGER_FIELD].p));
    }

#if defined(_WIN32)
    if (!wanted.empty())
        ::Eco::Kernel::reportFatal("eco/system: FileSystem.watch is not supported on Windows yet");
#endif

    {
        ManagerState& st = state();
        st.routerEnc = enc(router);
        for (auto it = st.watches.begin(); it != st.watches.end();) {
            if (wanted.find(it->first) == wanted.end()) {
                stopWatch(it->second);
                it = st.watches.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& kv : wanted) {
            auto it = st.watches.find(kv.first);
            if (it == st.watches.end()) {
                WatchEntry e;
                e.watchId = WatchService::instance().add(kv.first.first, kv.first.second);
                if (e.watchId != 0) {
                    addDrainSource(&watchDrain, &watchReady);   // only the first call adds it
                    e.hold = Scheduler::instance().acquireHold(
                        HoldKind::Subscription, "FileSystem.watch");
                }
                it = st.watches.emplace(kv.first, std::move(e)).first;
            }
            it->second.taggers = std::move(kv.second);
        }
    }

    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(alloc::unit())));
}

/// Evaluates `onSelfMsg router msg state`: returns a Task that succeeds with `state`. The manager sends itself no
/// messages.
void* onSelfMsgEval(void* args[]) {
    return reinterpret_cast<void*>(enc(Scheduler::instance().taskSucceed(dec(args[2]))));
}


/// Evaluates `subMap f sub`: returns a `Watch` with the path and flag of `sub`, whose tagger applies `f` to the message
/// that the tagger of `sub` gives. A `sub` with any other constructor index is returned unchanged.
void* subMapEval(void* args[]) {
    HPointer f = dec(args[0]);
    HPointer sub = dec(args[1]);
    HPointer path = alloc::listNil();
    HPointer recursive = alloc::listNil();
    HPointer old = alloc::listNil();
    HPointer composed = alloc::listNil();
    Elm::StackRootGuard g({&f, &sub, &path, &recursive, &old, &composed});
    {
        Custom* s = static_cast<Custom*>(Allocator::resolveFast(sub));   // stale after the next allocation
        if (s->ctor != CTOR_WATCH) return reinterpret_cast<void*>(enc(sub));
        path = s->values[WATCH_PATH_FIELD].p;
        recursive = s->values[WATCH_RECURSIVE_FIELD].p;
        old = s->values[WATCH_TAGGER_FIELD].p;
    }
    composed = Elm::Platform::composeTaggers(f, old);
    std::vector<Unboxable> fields{alloc::boxed(path), alloc::boxed(recursive), alloc::boxed(composed)};
    return reinterpret_cast<void*>(enc(alloc::custom(CTOR_WATCH, fields, 0)));
}

} // namespace

} // namespace Eco::System

using namespace Eco::System;

namespace {

/// Allocates the manager's closures and registers them under "FileSystem". The module has no commands, so `cmdMap` is
/// the Empty constant, which stands for no closure.
void registerFileManager() {
    HPointer initCl = alloc::listNil();
    HPointer effCl = alloc::listNil();
    HPointer selfCl = alloc::listNil();
    HPointer subMapCl = alloc::listNil();
    Elm::StackRootGuard g({&initCl, &effCl, &selfCl, &subMapCl});
    initCl = alloc::allocClosure(&initEval, 0);
    effCl = alloc::allocClosure(&onEffectsEval, 4);
    selfCl = alloc::allocClosure(&onSelfMsgEval, 3);
    subMapCl = alloc::allocClosure(&subMapEval, 2);
    PlatformRuntime::ManagerInfo info{enc(initCl), enc(effCl), enc(selfCl),
                                      enc(alloc::listNil()), enc(subMapCl)};
    PlatformRuntime::instance().registerManager("FileSystem", info);   // no allocation since the words were encoded
}

} // namespace

extern "C" uint64_t Eco_System_registerManager_FileSystem() {
    ECO_KERNEL_GUARD(
        registerFileManager();
        return enc(alloc::unit());
    )
}
