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

// Returns the 64-bit word of `h`, the form every heap value is stored in here.
static inline uint64_t encodeHP(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

// Returns the HPointer whose word is `val`.
static inline HPointer decodeHP(uint64_t val) {
    union { HPointer hp; uint64_t val; } u;
    u.val = val;
    return u.hp;
}

// Returns whether `h` is an embedded constant (its `ptr_ind` bit is set).
static inline bool hpIsConstant(HPointer h) {
    return h.ptr_ind != 0;
}

// Ends the process: an effect manager's state came back as a raw Int, Float or Char. Every manager is C++ with a
// boxed state, and the dispatch reads it as a pointer, so this is a runtime defect in every build.
[[noreturn]] static void managerStateDefect(const char* where) {
    std::fprintf(stderr, "[eco] FATAL: effect-manager %s state is not boxed\n", where);
    std::fflush(stderr);
    std::abort();
}

// Returns the address of the object `h` refers to, or null for an embedded
// constant.
static inline void* resolveHP(HPointer h) {
    if (hpIsConstant(h)) return nullptr;
    return Allocator::resolveFast(h);
}

// Returns the String at `ptr`, in any of its forms, as UTF-8.
static std::string elmStringToStd(void* ptr) {
    return Elm::StringOps::toStdString(ptr);
}

// ============================================================================
// applyTaggers-as-closure support
// ============================================================================
//
// gatherEffects hands the Fx_Map functions collected above a leaf to the
// owning manager's cmdMap/subMap as one closure:
//
//     effect = A2(map, applyTaggers, value)
//
// The map closure decides how the functions apply to the leaf value; a
// manager may apply them, keep them inside its value, or drop them.

// Returns the first and the last function of the non-empty list `taggers`. Does not allocate.
static void firstAndLastTagger(HPointer taggers, HPointer& first, HPointer& last) {
    first = last = listNil();
    bool any = false;
    for (alloc::ListCursor c(taggers); !c.done(); c.next()) {
        if (!any) first = c.current().p;
        last = c.current().p;
        any = true;
    }
}

// The body of an applyTaggers closure: args[0] is the captured taggers list and args[1] the value, in the first
// tagger's parameter kind; returns `applyTaggers(taggers, value)` in the last tagger's result kind.
static KSlot applyTaggersBody(void** args) {
    HPointer taggers = decodeHP(reinterpret_cast<uint64_t>(args[0]));
    HPointer first, last;
    firstAndLastTagger(taggers, first, last);
    return PlatformRuntime::instance().applyTaggers(taggers, argSlot(args[1], nextParamKind(first)));
}

// Returns a new closure of one argument that applies `taggers`, innermost first, to it. Its parameter has the first
// tagger's parameter kind and its result the last tagger's result kind, so a raw Int, Float or Char message crosses
// it raw (a manager's cmdMap applies it to messages; plans/primitive-boxing-zero.md §3.5). gatherEffects calls this
// only for a non-empty list. The result is unrooted; the caller must root it before allocating again.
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
    // A heap reset (tests only): every value below belongs to the dead heap, and so does the program they made.
    // The pending flags and the ready hook are host data and are kept.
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
    // Register external root scanner so the GC can trace our state.
    // Use the slow form: the constructor may run before the calling thread
    // has been registered with `initThread()`.
    Allocator::instance().getRootSetSlow().addExternalRootScanner(
        [this](RootSet::EvacuateFn evacuate) {
            // sendToApp closure
            if (sendToAppClosure_ != 0)
                evacuate(sendToAppClosure_);

            // Flags init closure
            if (flagsInit_ != 0)
                evacuate(flagsInit_);

            // The model, when it is boxed (a raw Int, Float or Char is not a pointer, HEAP_045)
            if (modelStorage_ != 0 && modelKind_ == 0)
                evacuate(modelStorage_);

            // Per-manager registered closures (init/onEffects/onSelfMsg/
            // cmdMap/subMap). Stored as encoded HPointers so they can be
            // rewritten here across GC.
            for (auto& [home, info] : managers_) {
                evacuate(info.init);
                evacuate(info.onEffects);
                evacuate(info.onSelfMsg);
                evacuate(info.cmdMap);
                evacuate(info.subMap);
            }

            // Per-manager state: selfProcess, router, and current state
            for (auto& [home, ms] : managerStates_) {
                evacuate(ms.selfProcess);
                evacuate(ms.router);
                evacuate(ms.state);
            }

            // Effects queue
            for (auto& batch : effectsQueue_) {
                evacuate(batch.cmdBag);
                evacuate(batch.subBag);
            }

            // Currently-dispatching batch + per-manager scratch, live only
            // while dispatchEffects is on the stack. Keeping them here
            // avoids having to root every intermediate HPointer produced
            // by gatherEffects or held across callClosure4 / drain().
            // gatherEffects' worklist; empty outside a gather.
            for (auto& item : gatherStack_) {
                evacuate(item.bag);
                evacuate(item.taggers);
            }

            if (dispatchActive_) {
                evacuate(activeBatch_.cmdBag);
                evacuate(activeBatch_.subBag);
                for (auto& [home, per] : effectsScratch_) {
                    for (auto& cs : per.cmdHPs)
                        if (cs.kind == 0) evacuate(cs.bits);   // a raw Int, Float or Char is not a pointer
                    for (auto& ss : per.subHPs)
                        if (ss.kind == 0) evacuate(ss.bits);
                }
            }
        }, "platform-runtime");
    // Read after the slow form, which may start the first generation.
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
        // Create the manager's self-process
        // The self-process runs a Receive loop that handles onSelfMsg.
        // sendToAppClosure and selfProc must survive each subsequent
        // allocation (taskReceive, rawSpawn, custom) — any of those can
        // trigger a GC that moves the values stored in our local copies.
        HPointer recvCallback = decodeHP(info.onSelfMsg);
        Elm::StackRootGuard cb_guard(&recvCallback, &sendToAppClosure);
        HPointer selfProc = sched.rawSpawn(
            sched.taskReceive(recvCallback));
        Elm::StackRootGuard self_guard(&selfProc);

        // The self-process id is stable across steps (Process is immutable;
        // each step allocates a new value with the same id). sendToSelf and the
        // dedicated self-process step both resolve the live version by this id.
        u64 selfProcId = static_cast<Process*>(resolveHP(selfProc))->id;

        // Create router: Custom with ctor=CTOR_Router.
        // field[0] = sendToApp closure (boxed, kind 00)
        // field[1] = self-process id  (unboxed Int, kind 01), so that
        //   sendToSelf finds the latest version through latestProcessById.
        //   In this file only sendToApp (field 0) and sendToSelf (field 1)
        //   read it. Slot 1 kind 01 lives in bits [2,3] → mask 0b0100.
        std::vector<Unboxable> routerFields(2);
        routerFields[0] = boxed(sendToAppClosure);
        routerFields[1] = unboxedInt(static_cast<i64>(selfProcId));
        HPointer router = custom(CTOR_Router, routerFields, 0x4);
        // Root router: it is held across the init-thunk force / rawSpawn /
        // drain GC points below and only consumed at encodeHP() at the end
        // of this iteration (mirrors self_guard for selfProc).
        Elm::StackRootGuard router_guard(&router);

        // Register the self-process message handler. When this process
        // receives a mailbox message, the scheduler's dedicated step invokes
        // this handler with the message, which runs onSelfMsg + threads state.
        std::string homeCopy = home;
        sched.registerSelfProcess(selfProcId,
            [this, homeCopy](HPointer msg) { handleSelfMsg(homeCopy, msg); });

        // Run the init task to get initial manager state.
        //
        // A manager may register `init` as a 0-arg closure that *produces*
        // the init Task, not as a Task. Detect that case and call the
        // closure first; handed to rawSpawn, a Closure would be read as a
        // Task and the init effect silently dropped.
        HPointer initTask = decodeHP(info.init);
        HPointer initialState = listNil();  // fallback
        if (!alloc::isNil(initTask) && !hpIsConstant(initTask)) {
            void* initPtr = resolveHP(initTask);
            if (initPtr && static_cast<Header*>(initPtr)->tag == Tag_Closure) {
                // eco_apply_closure with no arguments returns the closure
                // unchanged, so it cannot force a 0-arity thunk.
                // eco_closure_call_saturated calls the evaluator even with
                // no arguments.
                HPtr closureHPtr = HPtr::fromBits(encodeHP(initTask));
                HPtr result = eco_closure_call_saturated(closureHPtr, nullptr,
                                                         0, nullptr);
                initTask = decodeHP(result.toBits());
            }
        }

        if (!alloc::isNil(initTask) && !hpIsConstant(initTask)) {
            // Spawn a process to run the init task.
            HPointer initProc = sched.rawSpawn(initTask);
            // Capture the id BEFORE drain — Process is logically immutable so
            // `initProc` becomes stale as soon as stepProcess produces new
            // values. The id is stable; the scheduler hands the finished
            // process over by it (a finished process leaves the registry).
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
                    // The spawned init process must have reduced to a Task.
                    // If `proc->root` is anything else (e.g. an unforced
                    // init thunk Closure), reading `value.p` below would
                    // mis-decode a non-heap word (the closure's evaluator
                    // code pointer) as the initial state. Guard the tag
                    // before trusting the Task layout.
                    assert(rootTask->header.tag == Tag_Task
                           && "effect-manager init process root must be a Task");
                    if (rootTask->ctor == Task_Succeed) {
                        // Effect-manager init state must be a boxed HPointer: a raw one would be read as a
                        // pointer, so this is checked in every build.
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

    // Ports need nothing here: each port is registered as an effect manager
    // and was set up by the loop above like any other manager.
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
        // Move the front batch into activeBatch_ *before* erasing it from
        // the queue, so at least one GC-rooted copy of the bag HPointers
        // exists at every point during dispatch. dispatchActive_ tells the
        // external root scanner to include activeBatch_ + effectsScratch_.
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

// Pushes the encoded HPointer `e` onto `elems`: a boxed Int, Float or Char (a payload a generic `Platform.leaf`
// made, PORT_002) unboxed with its kind, as a list of it must be (HEAP_046), anything else as it is.
static void pushEncoded(alloc::RootedElems& elems, uint64_t e) {
    Unboxable v;
    v.p = decodeHP(e);
    const u8 kind = alloc::arrayKindOf(v, 0);
    elems.push(alloc::convertToKind(v, 0, kind), kind);
}

// Returns the Elm list of the encoded HPointers in `encoded`, in order. A GC
// point. The elements are copied into a rooted sequence first; `encoded` is
// expected to be scanned too (effectsScratch_ during a dispatch), so both stay
// current.
static HPointer listFromEncoded(const std::vector<uint64_t>& encoded) {
    alloc::RootedElems elems(encoded.size());
    for (uint64_t e : encoded) pushEncoded(elems, e);
    return alloc::listFromUnboxables(elems);
}

// As above for command slots: a raw Int, Float or Char (from `Platform.leaf_Int` and its kin) goes in with its kind,
// unboxed and never boxed (REP_BOX_001); the port manager reads it raw (PortRuntime.cpp gatherList).
static HPointer listFromEncoded(const std::vector<KSlot>& slots) {
    alloc::RootedElems elems(slots.size());
    for (const auto& cs : slots) {
        if (cs.kind != 0) elems.push(unboxableOf(cs), cs.kind);
        else pushEncoded(elems, cs.bits);
    }
    return alloc::listFromUnboxables(elems);
}

void PlatformRuntime::dispatchEffects() {
    if (managers_.empty()) return;

    // Each bag is decoded right before its gather: gathering the cmd bag
    // calls the managers' cmdMap closures, which may GC, so a
    // subBag decoded up front would be stale by the second gather.
    // activeBatch_ (scanned while dispatchActive_) holds the current words.

    // Initialize empty entries for every registered manager so gatherEffects
    // can find the slot for any home it encounters.
    effectsScratch_.clear();
    for (auto& [home, _] : managers_) {
        effectsScratch_[home];
    }

    HPointer nilTaggers = listNil();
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
        // Root cmdList across the subList build: listFromEncoded conses (a
        // GC point) and cmdList's fresh spine is reachable only from this
        // local until call_guard takes over below.
        Elm::StackRootGuard cmd_guard(&cmdList);
        HPointer subList = listFromEncoded(per.subHPs);

        // Re-read router / state / fn from the rooted maps after list
        // construction: any GC inside listFromEncoded could have moved
        // them, but managers_/managerStates_ are both scanned.
        ManagerState& ms = msIt->second;
        HPointer router = decodeHP(ms.router);
        HPointer state  = decodeHP(ms.state);
        HPointer fn     = decodeHP(miIt->second.onEffects);

        // Pin all four arguments to callClosure4 across the call: although
        // callClosure4 encodes its args internally, the caller's locals
        // (router, cmdList, subList, state, fn) live in this stack frame and
        // would otherwise be invisible to the GC during the closure body.
        Elm::StackRootGuard call_guard({&router, &cmdList, &subList, &state, &fn});
        HPointer newStateTask = Scheduler::callClosure4(
            fn, router, cmdList, subList, state);

        // Run the returned Task to get the new state.
        HPointer effectProc = sched.rawSpawn(newStateTask);
        // Capture the id BEFORE drain — Process is logically immutable so
        // effectProc becomes stale as soon as stepProcess produces new
        // values. The id is stable; the scheduler hands the finished
        // process over by it (a finished process leaves the registry).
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
    // An explicit worklist instead of recursion: a bag nested once per `Cmd.batch` or `Cmd.map` level
    // (folding updates builds 100000 levels; elm/core #1123) would otherwise take one C++ frame and
    // shadow-root records per level and overflow the root stack. gatherStack_ holds encoded words the
    // root scanner evacuates, so a pending (bag, taggers) pair stays current across every GC point
    // below. Leaves are visited in the order the recursion visited them: a node's children are pushed
    // last first. Entries below `base` belong to an outer gather (a map closure may dispatch again).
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
            // Leaf: values[0] = home (ElmString), values[1] = value, in its own kind: an outgoing port's Int,
            // Float or Char payload is raw (`Platform.leaf_Int` and its kin, PORT_002).
            HPointer homeHP = custom->values[0].p;
            const u8 valueKind = static_cast<u8>(customSlotKind(custom, 1));
            const Unboxable rawValue = custom->values[1];
            HPointer value = valueKind == 0 ? custom->values[1].p : listNil();

            // Resolve and extract the home string
            void* homePtr = resolveHP(homeHP);
            if (!homePtr) continue;
            std::string home = elmStringToStd(homePtr);

            // If manager not registered, silently drop the effect.
            auto it = effects.find(home);
            if (it == effects.end()) continue;

            if (valueKind != 0) {
                // A raw payload. With no Fx_Map above it, or a manager whose map is the identity (an outgoing
                // port's), it is gathered as it is; otherwise the map, or the taggers, are called with it in its
                // own kind (a slot that is boxed boxes it: the callee's ABI).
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
                // No Fx_Map above the leaf: the value passes through unchanged,
                // without calling the manager's map closure.
                effect = boxedSlot(value);
            } else {
                // Hand the tagger chain to the manager's cmdMap/subMap as a
                // closure and let the map decide how it applies. A manager
                // whose map is Empty gets the functions applied to the value
                // directly.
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
                    // Root value + mapFn + the taggers chain across the closure
                    // allocation and the map call (both may GC). `custom` is
                    // stale past this point; all leaf fields were snapshot above.
                    Elm::StackRootGuard guard({ &mapFn, &value, &taggersLocal });
                    HPointer applyFn = makeApplyTaggersClosure(taggersLocal);
                    Elm::StackRootGuard applyGuard(&applyFn);
                    effect = boxedSlot(Scheduler::callClosure2(mapFn, applyFn, value));
                }
            }

            // Add to the appropriate effects list (cmd or sub). The iterator
            // stays valid across the map call: closures may GC but never
            // mutate the effects map, and encoded entries are evacuated by
            // the external root scanner while dispatchActive_ is set.
            if (isCmd) {
                it->second.cmdHPs.push_back(effect);
            } else {
                it->second.subHPs.push_back(effect);
            }
        }
        else if (ctor == Fx_Node) {
            // Node: values[0] = list of bags, user Elm and possibly a chunk spine.
            // Reading it does not allocate, so the elements are current until they
            // are pushed, last first so the first is gathered first.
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
            // Map: values[0] = tagger function, values[1] = inner bag.
            // Root both, and the taggers chain, across the cons allocation.
            HPointer tagger = custom->values[0].p;
            HPointer innerBag = custom->values[1].p;
            Elm::StackRootGuard guard({ &tagger, &innerBag, &taggersLocal });
            HPointer newTaggers = cons(boxed(tagger), taggersLocal, true);
            gatherStack_.push_back({encodeHP(innerBag), encodeHP(newTaggers)});
        }
    }
}

KSlot PlatformRuntime::applyTaggers(HPointer taggers, KSlot value) {
    // `result` and the cursor must survive each call, which runs Elm code that may GC (`result` is rooted while it is
    // a pointer); each call roots its own boxed argument.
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
    // Extract sendToApp closure from router
    void* routerPtr = resolveHP(router);
    if (!routerPtr) return;

    Custom* routerObj = static_cast<Custom*>(routerPtr);
    HPointer sendToAppFn = routerObj->values[0].p;

#if ECO_HEAP_VALIDATE
    assert(msg.kind == msgKind_ && "sendToApp: a message not in the program's message kind (PLAT_MSG_001)");
#endif
    // The message in its own kind: the closure's message slot has the program's message kind (initWorker).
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
    // Router field 1 is the self-process id (unboxed Int); the process is
    // looked up by it because every step makes a new Process version.
    void* routerPtr = resolveHP(router);
    if (!routerPtr) return Scheduler::instance().taskSucceed(unit());

    Custom* routerObj = static_cast<Custom*>(routerPtr);
    u64 selfProcId = static_cast<u64>(routerObj->values[1].i);

    auto& sched = Scheduler::instance();
    HPointer selfProcess = sched.latestProcessById(selfProcId);
    if (!alloc::isNil(selfProcess)) {
        // rawSend allocates (mailbox cons); root msg across it.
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

    // Snapshot router / state / fn from the rooted maps before the call.
    ManagerState& ms = msIt->second;
    HPointer router = decodeHP(ms.router);
    HPointer state  = decodeHP(ms.state);
    HPointer fn     = onSelfMsgFn;

    // onSelfMsg(router, selfMsg, state) -> Task Never State. Pin all four
    // arguments across the closure call: callClosure3 encodes them internally,
    // but the caller's locals must remain GC-visible during the closure body.
    Elm::StackRootGuard call_guard({&msg, &router, &state, &fn});
    HPointer newStateTask = Scheduler::callClosure3(fn, router, msg, state);

    // Run the returned Task to get the new state (mirror dispatchEffects).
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
                // Only write back if onSelfMsg actually changed the state.
                // sendToApp inside onSelfMsg runs the app's update cycle
                // synchronously, which can re-enter onEffects and update
                // managerStates_[home].state already; writing back an onSelfMsg
                // result equal to the `state` it was given would clobber that.
                // `state` is rooted by call_guard, so its bits are GC-current.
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

// Evaluates the worker's sendToApp closure, which runs one update cycle:
// `update msg model` gives the new model and a command, the model is stored,
// and the command is enqueued with `subscriptions newModel`. rawArgs[0] is
// the captured impl record and rawArgs[1] the message, both encoded. Returns
// `()`, encoded; if impl or update's result is not a heap object it returns
// at once, with the model unchanged.
static void* workerSendToAppEvaluator(void* rawArgs[]) {
    uint64_t implEnc = reinterpret_cast<uint64_t>(rawArgs[0]);

    HPointer impl = decodeHP(implEnc);

    auto& runtime = PlatformRuntime::instance();
    // The message, in the program's message kind: the closure's slot 1 has that kind (initWorker), so a raw Int,
    // Float or Char message arrives raw (PLAT_MSG_001).
    const KSlot msg = argSlot(rawArgs[1], runtime.msgKind());

    // Access impl fields. impl is a Record with fields in canonical order:
    // For Platform.worker's impl: { init, subscriptions, update }
    // Canonical alphabetical order: init=0, subscriptions=1, update=2
    void* implPtr = resolveHP(impl);
    if (!implPtr) return reinterpret_cast<void*>(encodeHP(Elm::alloc::unit()));
    Record* implRec = static_cast<Record*>(implPtr);

    HPointer updateFn = implRec->values[2].p;       // update
    HPointer subscriptionsFn = implRec->values[1].p; // subscriptions

    // subscriptionsFn must survive the update closure; newCmd must survive the subscriptions closure call.
    Elm::StackRootGuard subs_guard(&subscriptionsFn);

    // update msg model -> (newModel, cmd). The model and the message are each passed in their own kind (HEAP_045,
    // PLAT_MSG_001): a raw Int, Float or Char is not boxed for the call. `callClosureK` roots its kind-0 arguments
    // for the call.
    const KSlot updArgs[2] = {msg, runtime.model()};
    HPointer pair = callClosureBoxed(updateFn, updArgs, 2);

    void* pairPtr = resolveHP(pair);
    if (!pairPtr) return reinterpret_cast<void*>(encodeHP(Elm::alloc::unit()));
    // `update : Msg -> Model -> ( Model, Cmd Msg )` returns the model in slot a, raw when its type is Int, Float
    // or Char (header.unboxed bits 1:0), and the command, always boxed, in slot b.
    Tuple2* tuple = static_cast<Tuple2*>(pairPtr);
    const u8 updModelKind = static_cast<u8>(tuple->header.unboxed & 0x3);
    uint64_t updModelBits;
    std::memcpy(&updModelBits, &tuple->a, sizeof updModelBits);
    HPointer newCmd = tuple->b.p;

    // Update model storage
    runtime.setModel(updModelBits, updModelKind);

    // Get new subscriptions. newCmd survives across this call.
    Elm::StackRootGuard cmd_guard(&newCmd);
    const KSlot subArgs[1] = {runtime.model()};
    HPointer newSubs = callClosureBoxed(subscriptionsFn, subArgs, 1);

    // Enqueue effects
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

[[noreturn]] void badFlags(const std::string& why) {
    std::fprintf(stderr, "eco: Problem with the flags given to your Elm program on initialization.\n%s\n", why.c_str());
    std::fflush(stderr);
    std::abort();
}

}  // namespace

KSlot PlatformRuntime::makeFlags() {
    // An eco/system Environment program's flags come from the program itself.
    if (flagsInit_ != 0) {
        const KSlot unitArg[1] = {boxedSlot(unit())};
        return callClosureK(decodeHP(flagsInit_), unitArg, 1);
    }
    const uint32_t t = flagsType();
    if (t == 0xFFFFFFFFu) return boxedSlot(unit());   // the program takes no host flags; anything given is ignored
    const int kind = embedapi::typeKind(t);
    snapshot::Snapshot* given = pendingFlags_;
    if (given) {
        snapshot::ref(given);
    } else if (flagsProducer_) {
        given = flagsProducer_(t, flagsProducerUser_);
    }
    if (given) {
        struct Drop {
            snapshot::Snapshot* s;
            ~Drop() { snapshot::unref(s); }
        } drop{given};
        if (kind == ECO_UNIT) return boxedSlot(unit());   // flags of type () ignore what was given
        if (given->root.type != t || given->graph != tg::graph()) badFlags("Expecting " + embedapi::typePrint(t) + ", not " +
                                            embedapi::typePrint(given->root.type));
        tg::Slot s = snapshot::materialize(*given);
        return KSlot{s.bits, static_cast<uint8_t>(s.kind)};
    }
    // No flags given: `()`, Nothing or JSON null, as JSON's `null` decoded.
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
    // Flags may hold external bodies (HEAP_097), whose releases the event loop runs.
    PortRuntime::ensureExternalReleases();
    // Root `impl` across making the flags, which allocates. The caller's
    // statepoint relocation does not update this frame's by-value copy.
    Elm::StackRootGuard implGuard(&impl);
    // The flags in their own kind: an Int, Float or Char flag is passed to `init` raw.
    KSlot flags = makeFlags();

    // Root `impl` (and boxed flags) across the init call: the closure body may collect, which moves heap objects,
    // and an unrooted local would keep the old address. A raw flag is not rooted.
    uint64_t impl_bits = encodeHP(impl);
    Elm::EcoRootMark saved_range = Elm::ecoRootMark();
    Elm::ecoRoot1Push(reinterpret_cast<Elm::HPointer*>(&impl_bits));
    if (flags.kind == 0) Elm::ecoRoot1Push(reinterpret_cast<Elm::HPointer*>(&flags.bits));

    void* implPtr = resolveHP(impl);
    if (!implPtr) { Elm::ecoRootRelease(saved_range); return emptyRecord(); }
    Record* implRec = static_cast<Record*>(implPtr);

    // impl fields in canonical order: init=0, subscriptions=1, update=2
    HPointer initFn = implRec->values[0].p;

    // The program's message kind is the kind of `update`'s message parameter (PLAT_MSG_001): every message that
    // reaches the router has the program's `Msg` type, the `Cmd.map` and `Sub.map` taggers having run. Read before
    // anything can deliver one.
    msgKind_ = nextParamKind(implRec->values[2].p);

    HPointer initPair = callClosureBoxed(initFn, &flags, 1);

    // Re-read impl from the rooted slot (the call may have moved it).
    impl  = decodeHP(impl_bits);
    Elm::ecoRootRelease(saved_range);

    // Re-resolve impl after closure call
    implPtr = resolveHP(impl);
    if (!implPtr) return emptyRecord();

    // Extract (model, cmd) from the init result. cmd0 must remain rooted
    // across allocClosure / setupEffects / the subscriptions call below — the GC will
    // move it during any of those allocations and our local copy would
    // otherwise become stale by the time we hand it to enqueueEffects.
    void* pairPtr = resolveHP(initPair);
    if (!pairPtr) return emptyRecord();

    // The model slot may be unboxed: `( Int, Cmd msg )` stores a raw i64 in slot a and says so in
    // `header.unboxed` (2 bits per slot, 00=boxed HPointer, 01=Int, 10=Float, 11=Char). The model is kept as that
    // slot, raw with its kind (HEAP_045); the command in slot b is always boxed.
    Tuple2* initTuple = static_cast<Tuple2*>(pairPtr);
    const u8 initModelKind = static_cast<u8>(initTuple->header.unboxed & 0x3);
    uint64_t initModelBits;
    std::memcpy(&initModelBits, &initTuple->a, sizeof initModelBits);
    HPointer cmd0 = initTuple->b.p;

    setModel(initModelBits, initModelKind);

    // Root impl, cmd0, and sendToAppCl across the remaining allocations.
    HPointer sendToAppCl = listNil();
    Elm::StackRootGuard live_guard(&impl, &cmd0, &sendToAppCl);

    // Create a closure that captures impl; model is accessed via PlatformRuntime singleton
    sendToAppCl = allocClosure(
        reinterpret_cast<EvalFunction>(workerSendToAppEvaluator), 2);
    void* clPtr = resolveHP(sendToAppCl);
    if (clPtr) {
        closureCapture(clPtr, boxed(impl), true);  // captured[0] = impl
        // The message slot has the program's message kind, so a raw Int, Float or Char message is passed raw.
        alloc::setClosureParamKind(clPtr, 1, msgKind_);
    }

    HPointer ports = setupEffects(sendToAppCl);

    // Re-resolve impl from the rooted slot
    implPtr = resolveHP(impl);
    if (implPtr) {
        implRec = static_cast<Record*>(implPtr);
        HPointer subscriptionsFn = implRec->values[1].p;
        const KSlot subArgs[1] = {model()};
        HPointer subs0 = callClosureBoxed(subscriptionsFn, subArgs, 1);
        enqueueEffects(cmd0, subs0);
    }

    // Embedding ready handshake: the program is initialized and its init
    // effects have fully dispatched; signal the host before blocking.
    if (readyHook_) {
        readyHook_(readyHookUser_);
    }

    // Returns on stop or quiescence.
    Scheduler::instance().runEventLoop();

    return ports;
}

} // namespace Elm::Platform
