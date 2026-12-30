#include "PlatformRuntime.hpp"
#include "Scheduler.hpp"
#include "PortRuntime.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "allocator/DynamicBuilder.hpp"
#include "allocator/JsonValue.hpp"
#include "allocator/SnapshotSpace.hpp"
#include "../embed/EcoValue.hpp"
#include "../../include/eco/eco_embed.h"
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cassert>

using namespace Elm;
using namespace Elm::alloc;

namespace Elm::Platform {

/// Returns the 64-bit word of `h`, the form in which this file stores heap words.
static inline uint64_t encodeHP(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

/// Returns the `HPointer` whose word is `val`.
static inline HPointer decodeHP(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

/// Returns whether `h` is an embedded constant and so refers to no heap object.
static inline bool hpIsConstant(HPointer h) {
    return h.ptr_ind != 0;
}

/// Aborts the process with a message naming `where`, the manager function whose Task succeeded with a raw Int, Float or
/// Char. A manager's state is kept and passed as a heap word, so the raw bits would be read as a pointer.
[[noreturn]] static void managerStateDefect(const char* where) {
    std::fprintf(stderr, "[eco] FATAL: effect-manager %s state is not boxed\n", where);
    std::fflush(stderr);
    std::abort();
}

/// Ends the process with status 1 and a message, because an effect belongs to the effect manager `home`, which is not
/// registered. To drop the effect would leave a program that waits for its message with no sign of what is wrong.
[[noreturn]] static void unknownManager(const std::string& home) {
    eco_output_text(("This program uses the effect manager " + home +
                     ", which this version of eco does not support.\n").c_str());
    eco_terminate_process(1);
}

/// Returns the address of the object `h` refers to, or null for an embedded constant. The address is stale after a call
/// that may collect.
static inline void* resolveHP(HPointer h) {
    if (hpIsConstant(h)) return nullptr;
    return Allocator::resolveFast(h);
}

/// Returns the text of the String object at `ptr` as UTF-8, or an empty string if `ptr` is null.
static std::string elmStringToStd(void* ptr) {
    return Elm::StringOps::toStdString(ptr);
}

// ============================================================================
// applyTaggers-as-closure support
// ============================================================================
//
// `gatherEffects` hands the taggers collected above a leaf to the manager's `cmdMap` or `subMap` as one closure. The
// map function decides what becomes of them: it may apply the closure, keep it inside the mapped value, or drop it.

/// Sets `first` and `last` to the first and the last function in `taggers`, or both to the Empty constant if the list
/// is empty. Does not allocate.
static void firstAndLastTagger(HPointer taggers, HPointer& first, HPointer& last) {
    first = last = listNil();
    bool any = false;
    for (alloc::ListCursor c(taggers); !c.done(); c.next()) {
        if (!any) first = c.current().p;
        last = c.current().p;
        any = true;
    }
}

/// Applies the captured list of taggers `args[0]` to `args[1]`, as `PlatformRuntime::applyTaggers` does. The body of
/// the closure `makeApplyTaggersClosure` builds; `args[1]` is in the first tagger's parameter kind, and the result in
/// the last tagger's result kind.
static KSlot applyTaggersBody(void** args) {
    HPointer taggers = decodeHP(reinterpret_cast<uint64_t>(args[0]));
    HPointer first, last;
    firstAndLastTagger(taggers, first, last);
    return PlatformRuntime::instance().applyTaggers(taggers, argSlot(args[1], nextParamKind(first)));
}

/// Returns a new closure of one argument that applies the functions in `taggers` to it, first element first. May
/// collect, and the result is not rooted.
///
/// `taggers` must not be empty. The closure takes its argument in the first tagger's parameter kind and returns its
/// result in the last tagger's result kind.
static HPointer makeApplyTaggersClosure(HPointer taggers) {
    HPointer first, last;
    firstAndLastTagger(taggers, first, last);
    const uint8_t pk = nextParamKind(first);
    const uint8_t rk = appliedResultKind(last, 1);
    Elm::StackRootGuard guard(&taggers);
    HPointer cl = allocClosureK(kindedEvaluator<&applyTaggersBody>(rk), 2, rk);
    if (void* clPtr = Allocator::resolveFast(cl)) {
        closureCapture(clPtr, boxed(taggers), true);
        alloc::setClosureParamKind(clPtr, 1, pk);
    }
    return cl;
}

// ============================================================================
// Singleton
// ============================================================================

PlatformRuntime& PlatformRuntime::instance() {
    static PlatformRuntime* runtime = new PlatformRuntime();
    runtime->syncHeapGeneration();
    return *runtime;
}

PlatformRuntime::PlatformRuntime() {
    registerRootScanner();
}

void PlatformRuntime::syncHeapGeneration() {
    Allocator& a = Allocator::instance();
    if (a.getCurrentThreadHeap() == nullptr || a.heapGeneration() == heapGeneration_) return;
    // `pendingFlags_`, the ready hook and the flags producer are the host's and hold no heap words, so they are kept.
    managers_.clear();
    managerStates_.clear();
    effectsQueue_.clear();
    effectsActive_ = false;
    activeBatch_ = {0, 0};
    dispatchActive_ = false;
    effectsScratch_.clear();
    modelStorage_ = 0;
    modelKind_ = 0;
    msgKind_ = 0;
    sendToAppClosure_ = 0;
    flagsInit_ = 0;
    flagsType_.store(0xFFFFFFFFu);
    registerRootScanner();
}

void PlatformRuntime::registerRootScanner() {
    // The slow form, because the calling thread may have no heap yet.
    Allocator::instance().getRootSetSlow().addExternalRootScanner(
        [this](RootSet::EvacuateFn evacuate) {
            if (sendToAppClosure_ != 0)
                evacuate(sendToAppClosure_);

            if (flagsInit_ != 0)
                evacuate(flagsInit_);

            // A model of any other kind is a raw number, not a pointer.
            if (modelStorage_ != 0 && modelKind_ == 0)
                evacuate(modelStorage_);

            for (auto& [home, info] : managers_) {
                evacuate(info.init);
                evacuate(info.onEffects);
                evacuate(info.onSelfMsg);
                evacuate(info.cmdMap);
                evacuate(info.subMap);
            }

            for (auto& [home, ms] : managerStates_) {
                evacuate(ms.selfProcess);
                evacuate(ms.router);
                evacuate(ms.state);
            }

            for (auto& batch : effectsQueue_) {
                evacuate(batch.cmdBag);
                evacuate(batch.subBag);
            }

            for (auto& item : gatherStack_) {
                evacuate(item.bag);
                evacuate(item.taggers);
            }

            // Scanned here, the gathered values need no roots of their own while the gather and the managers run.
            if (dispatchActive_) {
                evacuate(activeBatch_.cmdBag);
                evacuate(activeBatch_.subBag);
                for (auto& [home, per] : effectsScratch_) {
                    for (auto& cs : per.cmdHPs)
                        if (cs.kind == 0) evacuate(cs.bits);   // any other kind is a raw number
                    for (auto& ss : per.subHPs)
                        if (ss.kind == 0) evacuate(ss.bits);
                }
            }
        }, "platform-runtime");
    // Read after the slow form above, which may start the first generation.
    heapGeneration_ = Allocator::instance().heapGeneration();
}

// ============================================================================
// Manager Registry
// ============================================================================

void PlatformRuntime::registerManager(const std::string& home, const ManagerInfo& info) {
    syncHeapGeneration();
    managers_[home] = info;
}

// ============================================================================
// Setup Effects
// ============================================================================

HPointer PlatformRuntime::setupEffects(HPointer sendToAppClosure) {
    syncHeapGeneration();
    sendToAppClosure_ = encodeHP(sendToAppClosure);

    auto& sched = Scheduler::instance();

    for (auto& [home, info] : managers_) {
        // The self-process waits in a Receive Task. Its callback is not what handles a message: the handler
        // registered below does.
        HPointer recvCallback = decodeHP(info.onSelfMsg);
        Elm::StackRootGuard cb_guard(&recvCallback, &sendToAppClosure);
        HPointer selfProc = sched.rawSpawn(
            sched.taskReceive(recvCallback));
        Elm::StackRootGuard self_guard(&selfProc);

        // A change to a process makes a new version of it, with the same id.
        u64 selfProcId = static_cast<Process*>(resolveHP(selfProc))->id;

        // The mask 0x4 gives field 1 the kind 1, a raw Int, in bits 2 and 3.
        std::vector<Unboxable> routerFields(2);
        routerFields[0] = boxed(sendToAppClosure);
        routerFields[1] = unboxedInt(static_cast<i64>(selfProcId));
        HPointer router = custom(CTOR_Router, routerFields, 0x4);
        Elm::StackRootGuard router_guard(&router);

        std::string homeCopy = home;
        sched.registerSelfProcess(selfProcId,
            [this, homeCopy](HPointer msg) { handleSelfMsg(homeCopy, msg); });

        // `init` may be a closure that returns the Task. It is called first, because the scheduler would read a closure
        // as a Task.
        HPointer initTask = decodeHP(info.init);
        HPointer initialState = listNil();
        if (!alloc::isNil(initTask) && !hpIsConstant(initTask)) {
            void* initPtr = resolveHP(initTask);
            if (initPtr && static_cast<Header*>(initPtr)->tag == Tag_Closure) {
                // `eco_apply_closure` with no arguments returns the closure unchanged; this calls the evaluator.
                HPtr closureHPtr = HPtr::fromBits(encodeHP(initTask));
                HPtr result = eco_closure_call_saturated(closureHPtr, nullptr,
                                                         0, nullptr);
                initTask = decodeHP(result.toBits());
            }
        }

        if (!alloc::isNil(initTask) && !hpIsConstant(initTask)) {
            HPointer initProc = sched.rawSpawn(initTask);
            // `initProc` is stale after the drain, so the finished process is fetched by its id.
            u64 procId = static_cast<Process*>(resolveHP(initProc))->id;
            sched.keepResultOnFinish(procId);
            sched.drain();

            HPointer latestProc = sched.takeFinishedProcess(procId);
            void* procPtr = resolveHP(latestProc);
            if (procPtr) {
                Process* proc = static_cast<Process*>(procPtr);
                void* rootPtr = resolveHP(proc->root);
                if (rootPtr) {
                    Task* rootTask = static_cast<Task*>(rootPtr);
                    // A root that is not a Task would have its `value` read from some other object's field.
                    assert(rootTask->header.tag == Tag_Task
                           && "effect-manager init process root must be a Task");
                    if (rootTask->ctor == Task_Succeed) {
                        if ((rootTask->header.unboxed & 0x3) != 0) managerStateDefect("init");
                        initialState = rootTask->value.p;
                    }
                }
            }
        }

        ManagerState ms;
        ms.selfProcess = encodeHP(selfProc);
        ms.router = encodeHP(router);
        ms.state = encodeHP(initialState);
        managerStates_[home] = ms;
    }

    return emptyRecord();
}

// ============================================================================
// Effect Dispatch
// ============================================================================

void PlatformRuntime::enqueueEffects(HPointer cmdBag, HPointer subBag) {
    effectsQueue_.push_back({encodeHP(cmdBag), encodeHP(subBag)});

    if (effectsActive_) return;
    effectsActive_ = true;

    while (!effectsQueue_.empty()) {
        // Copied before it is erased, and scanned from here on because `dispatchActive_` is set before anything can
        // collect.
        activeBatch_ = effectsQueue_.front();
        effectsQueue_.erase(effectsQueue_.begin());

        dispatchActive_ = true;
        dispatchEffects();
        dispatchActive_ = false;

        effectsScratch_.clear();
        activeBatch_ = FxBatch{0, 0};
    }

    effectsActive_ = false;
}

/// Appends the encoded `HPointer` `e` to `elems`: a boxed Int, Float or Char as its raw value with its kind, as an Elm
/// list must hold it, and anything else as it is. Does not allocate on the Elm heap.
static void pushEncoded(alloc::RootedElems& elems, uint64_t e) {
    Unboxable v;
    v.p = decodeHP(e);
    const u8 kind = alloc::arrayKindOf(v, 0);
    elems.push(alloc::convertToKind(v, 0, kind), kind);
}

/// Returns the Elm list of the encoded `HPointer`s in `encoded`, in order, each stored as `pushEncoded` describes. May
/// collect, and the result is not rooted. `encoded` itself is not made a root.
static HPointer listFromEncoded(const std::vector<uint64_t>& encoded) {
    alloc::RootedElems elems(encoded.size());
    for (uint64_t e : encoded) pushEncoded(elems, e);
    return alloc::listFromUnboxables(elems);
}

/// Returns the Elm list of the values in `slots`, in order: a raw Int, Float or Char with its kind, and a heap word as
/// `pushEncoded` stores it. May collect, and the result is not rooted. `slots` itself is not made a root.
static HPointer listFromEncoded(const std::vector<KSlot>& slots) {
    alloc::RootedElems elems(slots.size());
    for (const auto& cs : slots) {
        if (cs.kind != 0) elems.push(unboxableOf(cs), cs.kind);
        else pushEncoded(elems, cs.bits);
    }
    return alloc::listFromUnboxables(elems);
}

void PlatformRuntime::dispatchEffects() {
    // Every manager gets an entry, because `gatherEffects` ends the process at a leaf whose home has none.
    effectsScratch_.clear();
    for (auto& [home, _] : managers_) {
        effectsScratch_[home];
    }

    HPointer nilTaggers = listNil();
    // Each bag is decoded just before its own gather, because the first gather may collect.
    gatherEffects(true,  decodeHP(activeBatch_.cmdBag), effectsScratch_, nilTaggers);
    gatherEffects(false, decodeHP(activeBatch_.subBag), effectsScratch_, nilTaggers);

    auto& sched = Scheduler::instance();
    for (auto& [home, per] : effectsScratch_) {
        auto msIt = managerStates_.find(home);
        if (msIt == managerStates_.end()) continue;
        auto miIt = managers_.find(home);
        if (miIt == managers_.end()) continue;

        HPointer onEffectsFn = decodeHP(miIt->second.onEffects);
        if (alloc::isNil(onEffectsFn) || hpIsConstant(onEffectsFn)) continue;

        HPointer cmdList = listFromEncoded(per.cmdHPs);
        Elm::StackRootGuard cmd_guard(&cmdList);
        HPointer subList = listFromEncoded(per.subHPs);

        // Read only now, because building the lists may have collected. `ms` stays valid while Elm code runs: a hash
        // map does not move its elements when others are added.
        ManagerState& ms = msIt->second;
        HPointer router = decodeHP(ms.router);
        HPointer state  = decodeHP(ms.state);
        HPointer fn     = decodeHP(miIt->second.onEffects);

        Elm::StackRootGuard call_guard({&router, &cmdList, &subList, &state, &fn});
        HPointer newStateTask = Scheduler::callClosure4(
            fn, router, cmdList, subList, state);

        HPointer effectProc = sched.rawSpawn(newStateTask);
        // `effectProc` is stale after the drain, so the finished process is fetched by its id.
        u64 procId = static_cast<Process*>(resolveHP(effectProc))->id;
        sched.keepResultOnFinish(procId);
        sched.drain();

        HPointer latestProc = sched.takeFinishedProcess(procId);
        void* procPtr = resolveHP(latestProc);
        if (procPtr) {
            Process* proc = static_cast<Process*>(procPtr);
            void* rootPtr = resolveHP(proc->root);
            if (rootPtr) {
                Task* rootTask = static_cast<Task*>(rootPtr);
                assert(rootTask->header.tag == Tag_Task
                       && "effect-manager onEffects process root must be a Task");
                if (rootTask->ctor == Task_Succeed) {
                    if ((rootTask->header.unboxed & 0x3) != 0) managerStateDefect("onEffects");
                    ms.state = encodeHP(rootTask->value.p);
                }
            }
        }
    }
}

void PlatformRuntime::gatherEffects(
    bool isCmd,
    HPointer bag,
    std::unordered_map<std::string, PerManagerEffects>& effects,
    HPointer taggers)
{
    // The walk keeps a worklist instead of recursing, because folding `Cmd.batch` or `Cmd.map` can nest a bag 100000
    // levels deep, and a C++ frame with its root records per level would overflow the root stack. The scanner updates
    // the words in `gatherStack_`. A node's children are pushed last first, so the leaves are visited in order.
    // Popping stops at `base`, so entries already there would be left alone.
    const std::size_t base = gatherStack_.size();
    gatherStack_.push_back({encodeHP(bag), encodeHP(taggers)});

    while (gatherStack_.size() > base) {
        HPointer bag = decodeHP(gatherStack_.back().bag);
        HPointer taggersLocal = decodeHP(gatherStack_.back().taggers);
        gatherStack_.pop_back();

        if (alloc::isNil(bag) || hpIsConstant(bag)) continue;

        void* bagPtr = resolveHP(bag);
        if (!bagPtr) continue;

        Custom* custom = static_cast<Custom*>(bagPtr);
        u16 ctor = static_cast<u16>(custom->ctor);

        if (ctor == Fx_Leaf) {
            // values[0] is the home, a String, and values[1] the effect value, which may be raw.
            HPointer homeHP = custom->values[0].p;
            const u8 valueKind = static_cast<u8>(customSlotKind(custom, 1));
            const Unboxable rawValue = custom->values[1];
            HPointer value = valueKind == 0 ? custom->values[1].p : listNil();

            void* homePtr = resolveHP(homeHP);
            if (!homePtr) continue;
            std::string home = elmStringToStd(homePtr);

            auto it = effects.find(home);
            if (it == effects.end()) unknownManager(home);

            if (valueKind != 0) {
                uint64_t rawBits;
                std::memcpy(&rawBits, &rawValue, sizeof rawBits);
                const KSlot raw{rawBits, valueKind};
                auto miIt = managers_.find(home);
                const bool identity = isCmd && miIt != managers_.end() && miIt->second.cmdMapIsIdentity;
                if (alloc::isNil(taggersLocal) || identity) {
                    if (isCmd) it->second.cmdHPs.push_back(raw);
                    else it->second.subHPs.push_back(raw);
                    continue;
                }
                HPointer mapFn = miIt == managers_.end() ? listNil()
                                                          : decodeHP(isCmd ? miIt->second.cmdMap : miIt->second.subMap);
                KSlot mapped;
                if (alloc::isNil(mapFn) || hpIsConstant(mapFn)) {
                    mapped = applyTaggers(taggersLocal, raw);
                } else {
                    Elm::StackRootGuard guard({ &mapFn, &taggersLocal });
                    HPointer applyFn = makeApplyTaggersClosure(taggersLocal);
                    Elm::StackRootGuard applyGuard(&applyFn);
                    const KSlot mapArgs[2] = {boxedSlot(applyFn), raw};
                    mapped = callClosureK(mapFn, mapArgs, 2);
                }
                if (isCmd) it->second.cmdHPs.push_back(mapped);
                else it->second.subHPs.push_back(mapped);
                continue;
            }

            KSlot effect;
            if (alloc::isNil(taggersLocal)) {
                effect = boxedSlot(value);
            } else {
                HPointer mapFn = listNil();
                {
                    auto miIt = managers_.find(home);
                    if (miIt != managers_.end()) {
                        mapFn = decodeHP(isCmd ? miIt->second.cmdMap
                                               : miIt->second.subMap);
                    }
                }

                if (alloc::isNil(mapFn) || hpIsConstant(mapFn)) {
                    effect = applyTaggers(taggersLocal, boxedSlot(value));
                } else {
                    // `custom` is stale from here on; the leaf's fields were read above.
                    Elm::StackRootGuard guard({ &mapFn, &value, &taggersLocal });
                    HPointer applyFn = makeApplyTaggersClosure(taggersLocal);
                    Elm::StackRootGuard applyGuard(&applyFn);
                    effect = boxedSlot(Scheduler::callClosure2(mapFn, applyFn, value));
                }
            }

            // `it` is still valid: Elm code run by the map cannot change `effects`, since a nested `enqueueEffects`
            // only queues.
            if (isCmd) {
                it->second.cmdHPs.push_back(effect);
            } else {
                it->second.subHPs.push_back(effect);
            }
        }
        else if (ctor == Fx_Node) {
            // values[0] is the list of bags. Reading it does not allocate, so its elements stay current until all are
            // pushed.
            std::size_t first = gatherStack_.size();
            alloc::RootedListCursor cursor(custom->values[0].p);
            Elm::Unboxable bagHead;
            u8 bagKind;
            while (cursor.read(bagHead, bagKind)) {
                gatherStack_.push_back({encodeHP(bagHead.p), encodeHP(taggersLocal)});
                cursor.advance();
            }
            std::reverse(gatherStack_.begin() + first, gatherStack_.end());
        }
        else if (ctor == Fx_Map) {
            // values[0] is the tagger and values[1] the bag it wraps.
            HPointer tagger = custom->values[0].p;
            HPointer innerBag = custom->values[1].p;
            Elm::StackRootGuard guard({ &tagger, &innerBag, &taggersLocal });
            HPointer newTaggers = cons(boxed(tagger), taggersLocal, true);
            gatherStack_.push_back({encodeHP(innerBag), encodeHP(newTaggers)});
        }
    }
}

KSlot PlatformRuntime::applyTaggers(HPointer taggers, KSlot value) {
    // `result` needs no root: nothing allocates between two calls, and each call roots its own argument.
    KSlot result = value;
    Elm::alloc::RootedListCursor cursor(taggers);
    Elm::Unboxable tagHead;
    u8 tagKind;
    while (cursor.read(tagHead, tagKind)) {
        const KSlot arg = result;
        result = callClosureK(tagHead.p, &arg, 1);
        cursor.advance();
    }
    return result;
}

// ============================================================================
// Routing
// ============================================================================

void PlatformRuntime::sendToApp(HPointer router, KSlot msg) {
    void* routerPtr = resolveHP(router);
    if (!routerPtr) return;

    Custom* routerObj = static_cast<Custom*>(routerPtr);
    HPointer sendToAppFn = routerObj->values[0].p;

#if ECO_HEAP_VALIDATE
    assert(msg.kind == msgKind_ && "sendToApp: a message not in the program's message kind (PLAT_MSG_001)");
#endif
    (void)callClosureK(sendToAppFn, &msg, 1);
}

void PlatformRuntime::deliverToApp(KSlot msg) {
    if (sendToAppClosure_ == 0) return;
    HPointer sendToAppFn = decodeHP(sendToAppClosure_);
#if ECO_HEAP_VALIDATE
    assert(msg.kind == msgKind_ && "deliverToApp: a message not in the program's message kind (PLAT_MSG_001)");
#endif
    (void)callClosureK(sendToAppFn, &msg, 1);
}

HPointer PlatformRuntime::sendToSelf(HPointer router, HPointer msg) {
    void* routerPtr = resolveHP(router);
    if (!routerPtr) return Scheduler::instance().taskSucceed(unit());

    Custom* routerObj = static_cast<Custom*>(routerPtr);
    u64 selfProcId = static_cast<u64>(routerObj->values[1].i);

    auto& sched = Scheduler::instance();
    HPointer selfProcess = sched.latestProcessById(selfProcId);
    if (!alloc::isNil(selfProcess)) {
        Elm::StackRootGuard guard(&msg);
        sched.rawSend(selfProcess, msg);
    }

    return sched.taskSucceed(unit());
}

// ============================================================================
// Self-message handling (effect-manager onSelfMsg loop)
// ============================================================================

void PlatformRuntime::handleSelfMsg(const std::string& home, HPointer msg) {
    auto msIt = managerStates_.find(home);
    if (msIt == managerStates_.end()) return;
    auto miIt = managers_.find(home);
    if (miIt == managers_.end()) return;

    HPointer onSelfMsgFn = decodeHP(miIt->second.onSelfMsg);
    if (alloc::isNil(onSelfMsgFn) || hpIsConstant(onSelfMsgFn)) return;

    ManagerState& ms = msIt->second;
    HPointer router = decodeHP(ms.router);
    HPointer state  = decodeHP(ms.state);
    HPointer fn     = onSelfMsgFn;

    // `state` must stay rooted until it is compared with the new state below.
    Elm::StackRootGuard call_guard({&msg, &router, &state, &fn});
    HPointer newStateTask = Scheduler::callClosure3(fn, router, msg, state);

    auto& sched = Scheduler::instance();
    HPointer effectProc = sched.rawSpawn(newStateTask);
    u64 procId = static_cast<Process*>(resolveHP(effectProc))->id;
    sched.keepResultOnFinish(procId);
    sched.drain();

    HPointer latestProc = sched.takeFinishedProcess(procId);
    void* procPtr = resolveHP(latestProc);
    if (procPtr) {
        Process* proc = static_cast<Process*>(procPtr);
        void* rootPtr = resolveHP(proc->root);
        if (rootPtr) {
            Task* rootTask = static_cast<Task*>(rootPtr);
            assert(rootTask->header.tag == Tag_Task
                   && "effect-manager onSelfMsg process root must be a Task");
            if (rootTask->ctor == Task_Succeed) {
                if ((rootTask->header.unboxed & 0x3) != 0) managerStateDefect("onSelfMsg");
                HPointer newState = rootTask->value.p;
                // `sendToApp` inside `onSelfMsg` runs an update cycle, which can run this manager's `onEffects` and
                // store a newer state. Writing back the old state, returned unchanged, would undo that.
                if (encodeHP(newState) != encodeHP(state)) {
                    auto writeIt = managerStates_.find(home);
                    if (writeIt != managerStates_.end()) {
                        writeIt->second.state = encodeHP(newState);
                    }
                }
            }
        }
    }
}

// ============================================================================
// Platform.worker Initialization
// ============================================================================

/// Runs one update cycle, as the evaluator of the program's sendToApp closure: `update msg model` gives the new model
/// and a command, the model is stored, and the command is enqueued with the result of `subscriptions`. May collect.
///
/// `rawArgs[0]` is the captured record of the program's functions, encoded, and `rawArgs[1]` the message, in the
/// program's message kind. Returns `()`, encoded. If the record or the result of `update` is not a heap object it
/// returns at once, with the model unchanged.
static void* workerSendToAppEvaluator(void* rawArgs[]) {
    uint64_t implEnc = reinterpret_cast<uint64_t>(rawArgs[0]);

    HPointer impl = decodeHP(implEnc);

    auto& runtime = PlatformRuntime::instance();
    const KSlot msg = argSlot(rawArgs[1], runtime.msgKind());

    // The record's fields are in alphabetical order: `init`, `subscriptions`, `update`.
    void* implPtr = resolveHP(impl);
    if (!implPtr) return reinterpret_cast<void*>(encodeHP(Elm::alloc::unit()));
    Record* implRec = static_cast<Record*>(implPtr);

    HPointer updateFn = implRec->values[2].p;
    HPointer subscriptionsFn = implRec->values[1].p;

    Elm::StackRootGuard subs_guard(&subscriptionsFn);

    const KSlot updArgs[2] = {msg, runtime.model()};
    HPointer pair = callClosureBoxed(updateFn, updArgs, 2);

    void* pairPtr = resolveHP(pair);
    if (!pairPtr) return reinterpret_cast<void*>(encodeHP(Elm::alloc::unit()));
    // The model in slot a may be raw, with its kind in bits 0 and 1 of `unboxed`. The command in slot b is a heap word.
    Tuple2* tuple = static_cast<Tuple2*>(pairPtr);
    const u8 updModelKind = static_cast<u8>(tuple->header.unboxed & 0x3);
    uint64_t updModelBits;
    std::memcpy(&updModelBits, &tuple->a, sizeof updModelBits);
    HPointer newCmd = tuple->b.p;

    runtime.setModel(updModelBits, updModelKind);

    Elm::StackRootGuard cmd_guard(&newCmd);
    const KSlot subArgs[1] = {runtime.model()};
    HPointer newSubs = callClosureBoxed(subscriptionsFn, subArgs, 1);

    runtime.enqueueEffects(newCmd, newSubs);

    return reinterpret_cast<void*>(encodeHP(Elm::alloc::unit()));
}

void PlatformRuntime::setFlagsInit(HPointer thunk) {
    flagsInit_ = encodeHP(thunk);
}

void PlatformRuntime::setPendingFlags(snapshot::Snapshot* flags) {
    if (flags) snapshot::ref(flags);
    if (pendingFlags_) snapshot::unref(pendingFlags_);
    pendingFlags_ = flags;
}

namespace {

/// Aborts the process with a message on standard error saying that the flags are wrong, followed by `why`.
[[noreturn]] void badFlags(const std::string& why) {
    std::fprintf(stderr, "eco: Problem with the flags given to your Elm program on initialization.\n%s\n", why.c_str());
    std::fflush(stderr);
    std::abort();
}

}  // namespace

KSlot PlatformRuntime::makeFlags() {
    if (flagsInit_ != 0) {
        const KSlot unitArg[1] = {boxedSlot(unit())};
        return callClosureK(decodeHP(flagsInit_), unitArg, 1);
    }
    const uint32_t t = flagsType();
    if (t == 0xFFFFFFFFu) return boxedSlot(unit());
    const int kind = embedapi::typeKind(t);
    snapshot::Snapshot* given = pendingFlags_;
    if (given) {
        snapshot::ref(given);
    } else if (flagsProducer_) {
        given = flagsProducer_(t, flagsProducerUser_);
    }
    if (given) {
        /// Drops, at the end of the scope, the reference held on `s`.
        struct Drop {
            snapshot::Snapshot* s;
            ~Drop() { snapshot::unref(s); }
        } drop{given};
        if (kind == ECO_UNIT) return boxedSlot(unit());
        if (given->root.type != t || given->graph != tg::graph()) badFlags("Expecting " + embedapi::typePrint(t) + ", not " +
                                            embedapi::typePrint(given->root.type));
        tg::Slot s = snapshot::materialize(*given);
        return KSlot{s.bits, static_cast<uint8_t>(s.kind)};
    }
    switch (kind) {
        case ECO_UNIT: return boxedSlot(unit());
        case ECO_MAYBE: {
            dyn::Builder b(dyn::HeapStore{}, t);
            HPointer out;
            if (b.beginMaybe(tg::kNoType, false) && b.finish(&out)) return boxedSlot(out);
            badFlags(b.error());
        }
        case ECO_JSON: return boxedSlot(hpFromBits(json::nullWord()));
        default: badFlags("Expecting " + embedapi::typePrint(t) + ", but no flags were given");
    }
}

HPointer PlatformRuntime::initWorker(HPointer impl) {
    // Flags may hold external bodies, whose release functions run from an async source this registers.
    PortRuntime::ensureExternalReleases();
    Elm::StackRootGuard implGuard(&impl);
    KSlot flags = makeFlags();

    // `flags` is rooted only when it is a heap word; raw bits must never reach the root stack.
    uint64_t impl_bits = encodeHP(impl);
    Elm::EcoRootMark saved_range = Elm::ecoRootMark();
    Elm::ecoRoot1Push(reinterpret_cast<Elm::HPointer*>(&impl_bits));
    if (flags.kind == 0) Elm::ecoRoot1Push(reinterpret_cast<Elm::HPointer*>(&flags.bits));

    void* implPtr = resolveHP(impl);
    if (!implPtr) { Elm::ecoRootRelease(saved_range); return emptyRecord(); }
    Record* implRec = static_cast<Record*>(implPtr);

    // The record's fields are in alphabetical order: `init`, `subscriptions`, `update`.
    HPointer initFn = implRec->values[0].p;

    // Read before anything can deliver a message.
    msgKind_ = nextParamKind(implRec->values[2].p);

    HPointer initPair = callClosureBoxed(initFn, &flags, 1);

    impl  = decodeHP(impl_bits);
    Elm::ecoRootRelease(saved_range);

    implPtr = resolveHP(impl);
    if (!implPtr) return emptyRecord();

    void* pairPtr = resolveHP(initPair);
    if (!pairPtr) return emptyRecord();

    // The model in slot a may be raw, with its kind in bits 0 and 1 of `unboxed`. The command in slot b is a heap word.
    Tuple2* initTuple = static_cast<Tuple2*>(pairPtr);
    const u8 initModelKind = static_cast<u8>(initTuple->header.unboxed & 0x3);
    uint64_t initModelBits;
    std::memcpy(&initModelBits, &initTuple->a, sizeof initModelBits);
    HPointer cmd0 = initTuple->b.p;

    setModel(initModelBits, initModelKind);

    HPointer sendToAppCl = listNil();
    Elm::StackRootGuard live_guard(&impl, &cmd0, &sendToAppCl);

    // The closure captures only `impl`. It reads the model from the runtime, because the model changes.
    sendToAppCl = allocClosure(
        reinterpret_cast<EvalFunction>(workerSendToAppEvaluator), 2);
    void* clPtr = resolveHP(sendToAppCl);
    if (clPtr) {
        closureCapture(clPtr, boxed(impl), true);
        alloc::setClosureParamKind(clPtr, 1, msgKind_);
    }

    HPointer ports = setupEffects(sendToAppCl);

    implPtr = resolveHP(impl);
    if (implPtr) {
        implRec = static_cast<Record*>(implPtr);
        HPointer subscriptionsFn = implRec->values[1].p;
        const KSlot subArgs[1] = {model()};
        HPointer subs0 = callClosureBoxed(subscriptionsFn, subArgs, 1);
        enqueueEffects(cmd0, subs0);
    }

    if (readyHook_) {
        readyHook_(readyHookUser_);
    }

    Scheduler::instance().runEventLoop();

    return ports;
}

} // namespace Elm::Platform
