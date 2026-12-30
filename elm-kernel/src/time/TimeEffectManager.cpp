//===- TimeEffectManager.cpp - Time effect manager implementation ----------===//
//
// A program that uses elm/time's `Time.every interval tagger` subscription expects `tagger` to be given the current
// time every `interval` milliseconds, and the message it returns to reach the program. This file is the C++ effect
// manager that does so. `PlatformRuntime.hpp` says what an effect manager is and what each of its functions is for.
//
// Many subscriptions can share an interval, and the program states its whole list of subscriptions again after each
// update. The manager therefore keeps one entry per distinct interval, in `g_intervals`, and `onEffects` makes the
// entries match the latest list. An entry holds the interval's *taggers*, the functions of type `Posix -> msg` from
// each subscription with that interval, and the *router*, the value through which messages are sent to the program. An
// interval that stays subscribed keeps its entry, with its taggers and router replaced. One that is dropped is erased.
//
// An entry is driven by a *tick chain*: one-shot timers, each of which schedules the next when it has done its work.
// A tick is a closure parked with `Scheduler::parkResume`, and the token that names it is given to `TimerService`. The
// timer thread sees only the deadline and the token. The tick itself runs on the eco thread, the thread that runs Elm
// code. It sends the current time through each tagger and then schedules the next tick, so the time spent handling the
// messages adds to the time between ticks. The hold of the parked tick keeps the program running meanwhile.
//
// An interval can be dropped while a tick of its chain is outstanding, and even subscribed again before that tick runs.
// Two things stop the old chain. The tick recorded in the entry is withdrawn, which also releases its hold. And each
// entry has a *generation*, a number no other entry has had, which its ticks carry: a tick that finds no entry for its
// interval, or one with another generation, sends nothing and schedules nothing. The second is needed for a tick that
// was never recorded. When a message sent by a tick makes the program drop the interval, that tick still schedules
// one more, which no entry records and which holds the program open until it runs.
//
// The taggers and routers are heap values that this C++ map refers to by encoded words, so a root scanner reports them
// to the collector, which updates the words when it moves the objects. The scanner takes `g_timerMutex`, and that gives
// the rule for the rest of the file: nothing that may allocate on the Elm heap is called while that mutex is held.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "TimeCtors.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/Scheduler.hpp"
#include "platform/PlatformRuntime.hpp"
#include "platform/TimerService.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

using namespace Elm;
using namespace Elm::alloc;
using namespace Elm::Platform;
namespace Export = Elm::Kernel::Export;
using Elm::Kernel::Time::CTOR_TIME_EVERY;

namespace {

/// The state of one subscribed interval, the value type of `g_intervals`.
///
/// An `IntervalState` in `g_intervals` is read and written only with `g_timerMutex` held. Nothing that may allocate on
/// the Elm heap may be called meanwhile, because an allocation can start a collection, whose root scan would wait for
/// the same mutex. Code copies out the words it needs, releases the mutex, and only then allocates.
struct IntervalState {
    double   intervalMs;
    uint64_t generation;  ///< The generation a tick must carry to act. It is set when the entry is created.
    /// The encoded taggers, in the order of the subscription list, which is the order a tick sends in.
    std::vector<uint64_t> taggerEncs;
    uint64_t routerEnc;   ///< The encoded router.
    /// The resume token of the entry's latest tick, or 0 before the first is recorded. While that tick runs, the
    /// token is spent, and withdrawing it does nothing.
    uint64_t tickToken = 0;
};

/// Guards `g_intervals`, for reading as well as writing.
static std::mutex g_timerMutex;
/// The subscribed intervals, keyed by the interval in milliseconds, with -0.0 stored as +0.0. No key is NaN.
static std::unordered_map<double, IntervalState> g_intervals;
/// The generation the next new entry will get. It is never set back, not even by a heap reset.
static std::atomic<uint64_t> g_nextGeneration{1};

/// The value of `Allocator::heapGeneration` for the heap that `g_intervals` and the root scanner belong to, or 0 before
/// the first `onEffects`. This is not the generation of an entry. Used on the eco thread only, without a lock.
static uint64_t g_heapGeneration = 0;

/// Makes the manager's state belong to the current heap. Must be called on the eco thread, without `g_timerMutex`.
///
/// On the first call for a heap it registers a root scanner with the current root set. The scanner takes
/// `g_timerMutex` and reports every tagger and router word in `g_intervals` that is not 0. If entries are left from a
/// heap that has since been reset, which only tests do, they are first erased and their recorded ticks' timers
/// cancelled. Later calls for the same heap do nothing.
static void timerSyncHeapGeneration() {
    const uint64_t gen = Elm::Allocator::instance().heapGeneration();
    if (g_heapGeneration == gen) return;
    std::vector<uint64_t> staleTicks;
    {
        std::lock_guard<std::mutex> lock(g_timerMutex);
        for (auto& [interval, state] : g_intervals) {
            (void)interval;
            if (state.tickToken != 0) staleTicks.push_back(state.tickToken);
        }
        g_intervals.clear();
    }
    // The scheduler drops its parked closures and voids their holds when it first sees the new heap, so all that this
    // does is cancel the timers.
    for (uint64_t t : staleTicks) withdrawParkedTimer(t);
    g_heapGeneration = gen;
    Elm::Allocator::instance().getRootSet().addExternalRootScanner(
        [](Elm::RootSet::EvacuateFn evac) {
            std::lock_guard<std::mutex> lock(g_timerMutex);
            for (auto& [interval, state] : g_intervals) {
                (void)interval;
                for (uint64_t& taggerEnc : state.taggerEncs) {
                    if (taggerEnc) evac(taggerEnc);
                }
                if (state.routerEnc) evac(state.routerEnc);
            }
        }, "time-effects");
}

static void* timerTickEvaluator(void* args[]);

/// Returns the delay in milliseconds before each tick of an interval of `intervalMs`. This is the rule of Node's
/// `setInterval`: a delay is at least 1 ms, and one that is NaN, infinite or too large for
/// `TimerService::sanitizeDelayMs` is 1 ms. Without the minimum, a zero or negative interval would tick as fast as the
/// scheduler can run.
static double tickDelayMs(double intervalMs) {
    double d = TimerService::sanitizeDelayMs(intervalMs);
    return d < 1.0 ? 1.0 : d;
}

/// Schedules a tick that carries `intervalMs` and `generation`, to run `tickDelayMs(intervalMs)` milliseconds from now,
/// and holds the program open until it has run or been withdrawn. A GC point.
///
/// `intervalMs` must be a key as `g_intervals` stores it. If the entry for it still has `generation`, the tick is
/// recorded there. Otherwise the tick is scheduled all the same, but dropping an interval cannot withdraw it. Must be
/// called on the eco thread, without `g_timerMutex`.
static void scheduleTimerTick(double intervalMs, uint64_t generation) {
    // Nothing after this allocates on the Elm heap, so the closure needs no root. The captures are stored raw, in a
    // Float and an Int slot.
    HPointer tickCl = allocClosure(timerTickEvaluator, /*max_values=*/3);
    if (void* clPtr = Allocator::resolveFast(tickCl)) {
        closureCapture(clPtr, unboxedFloat(intervalMs), Elm::PK_Float);
        closureCapture(clPtr, unboxedInt(static_cast<i64>(generation)), Elm::PK_Int);
    }

    auto& sched = Scheduler::instance();
    uint64_t token = sched.parkResume(tickCl, Elm::Platform::HoldKind::Task, "Time.every");
    TimerService::instance().schedule(tickDelayMs(intervalMs), token);

    // Ticks run on this thread, so this one cannot have run before its token is recorded.
    std::lock_guard<std::mutex> lock(g_timerMutex);
    auto it = g_intervals.find(intervalMs);
    if (it != g_intervals.end() && it->second.generation == generation) {
        it->second.tickToken = token;
    }
}

/// Runs one tick and returns `Task.succeed ()`, encoded. A GC point.
///
/// `args[0]` and `args[1]` are the interval, as the bits of a double, and the generation, both raw. `args[2]`, the
/// value the scheduler resumes a parked closure with, is ignored.
///
/// If the interval's entry has this generation, the tick reads the system clock once, gives that time to each of the
/// entry's taggers in order, and sends each message to the program before calling the next tagger. It then schedules
/// the next tick. Otherwise it does neither, which ends the chain.
///
/// The taggers and router are those of the moment the tick began. If one of its own messages changes or drops the
/// subscription, the rest are still sent, and the next tick is still scheduled.
static void* timerTickEvaluator(void* args[]) {
    const uint64_t intervalBits = reinterpret_cast<uint64_t>(args[0]);
    (void)args[2];

    double intervalMs;
    std::memcpy(&intervalMs, &intervalBits, sizeof intervalMs);
    uint64_t generation = reinterpret_cast<uint64_t>(args[1]);
    if (intervalMs == 0.0) intervalMs = 0.0;  // Turns -0.0 into +0.0, as in the map's keys.

    // Slot 0 is the router and the rest are the taggers in order. The root scanner updates the words in the map, not a
    // copy of them, so the copy must be in rooted slots before anything allocates.
    Elm::alloc::RootedSlots rooted;
    {
        std::lock_guard<std::mutex> lock(g_timerMutex);
        auto it = g_intervals.find(intervalMs);
        if (it != g_intervals.end() && it->second.generation == generation) {
            rooted.push(Export::decode(it->second.routerEnc));
            for (uint64_t taggerEnc : it->second.taggerEncs) rooted.push(Export::decode(taggerEnc));
        }
    }
    const bool active = !rooted.empty();

    HPointer succeedTask = listNil();
    HPointer posixHP     = listNil();
    {
        Elm::StackRootGuard guard({ &succeedTask, &posixHP });
        succeedTask = Scheduler::instance().taskSucceed(unit());
        if (!active) {
            return reinterpret_cast<void*>(Export::encode(succeedTask));
        }

        // elm/time declares `type Posix = Posix Int`, so the tagger expects a Custom with constructor 0 and one raw
        // Int field, not an Int.
        std::vector<Unboxable> vals(1);
        vals[0].i = static_cast<i64>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        posixHP = custom(/*ctor=*/0, vals, /*kind_bitmap=*/0b01);

        // Every value is read from its root again each time round, since the previous round may have collected. The
        // message is passed on in the kind the tagger returns, so an Int, Float or Char message stays raw.
        for (size_t i = 1; i < rooted.size(); ++i) {
            const KSlot posixArg = boxedSlot(posixHP);
            const KSlot msg = callClosureK(rooted[i], &posixArg, 1);
            PlatformRuntime::instance().sendToApp(rooted[0], msg);
        }

        scheduleTimerTick(intervalMs, generation);
    }

    return reinterpret_cast<void*>(Export::encode(succeedTask));
}

// ============================================================================
// Effect Manager Closures
// ============================================================================

/// Runs the manager's `init`: returns `Task.succeed []`, encoded. A GC point.
///
/// The state that `PlatformRuntime` keeps for this manager is always `[]`. The real state is `g_intervals`.
static void* timeInitEvaluator(void* args[]) {
    (void)args;
    HPointer nilState = listNil();
    HPointer task = Scheduler::instance().taskSucceed(nilState);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Runs the manager's `onEffects`: makes `g_intervals` match the program's current subscriptions, and returns
/// `Task.succeed []`, encoded. The change is made by this call, not when the Task runs. A GC point.
///
/// `args[0]` to `args[3]` are the router, the commands, the subscriptions and the state, each encoded. The commands and
/// the state are ignored, since Time has no commands and its state is always `[]`.
///
/// Subscriptions with equal intervals share one entry, which holds all their taggers in list order. A new interval gets
/// an entry with a new generation, and its first tick is scheduled, as `scheduleTimerTick` describes. An interval
/// already present keeps its generation and its next tick, and only its taggers and router are replaced. A dropped
/// interval's entry is erased and its recorded tick withdrawn. A subscription whose interval is NaN is skipped, so it
/// never ticks. A list element that is not an `Every` is skipped too.
static void* timeOnEffectsEvaluator(void* args[]) {
    uint64_t routerEnc = reinterpret_cast<uint64_t>(args[0]);

    uint64_t subsEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer subs = Export::decode(subsEnc);

    // The taggers wanted for each interval, under the same keys as `g_intervals`. NaN is unequal to itself, so an entry
    // under a NaN key could never be found again.
    std::unordered_map<double, std::vector<uint64_t>> normalizedRequested;

    // Nothing from here until the words are stored in `g_intervals` allocates on the Elm heap, so the encoded taggers
    // and router stay valid without roots.
    for (Elm::alloc::ListCursor l(subs); !l.done(); l.next()) {
        void* subPtr = alloc::resolveOrNull(l.current().p);
        if (subPtr) {
            Custom* sub = static_cast<Custom*>(subPtr);
            if (sub->ctor == CTOR_TIME_EVERY) {
                double interval = sub->values[0].f;
                if (std::isnan(interval)) continue;
                if (interval == 0.0) interval = 0.0;
                normalizedRequested[interval].push_back(Export::encode(sub->values[1].p));
            }
        }
    }

    timerSyncHeapGeneration();

    struct PendingStart {
        double   intervalMs;
        uint64_t generation;
    };
    std::vector<PendingStart> toStart;
    std::vector<uint64_t> toCancel;

    {
        std::lock_guard<std::mutex> lock(g_timerMutex);

        for (auto it = g_intervals.begin(); it != g_intervals.end(); ) {
            if (normalizedRequested.find(it->first) == normalizedRequested.end()) {
                if (it->second.tickToken != 0) toCancel.push_back(it->second.tickToken);
                it = g_intervals.erase(it);
            } else {
                ++it;
            }
        }

        for (auto& [intervalMs, taggerEncs] : normalizedRequested) {
            auto it = g_intervals.find(intervalMs);
            if (it == g_intervals.end()) {
                uint64_t gen = g_nextGeneration.fetch_add(1);
                g_intervals.emplace(intervalMs, IntervalState{
                    intervalMs, gen, std::move(taggerEncs), routerEnc, /*tickToken=*/0
                });
                toStart.push_back({ intervalMs, gen });
            } else {
                it->second.taggerEncs = std::move(taggerEncs);
                it->second.routerEnc = routerEnc;
            }
        }
    }

    // Not under `g_timerMutex`, since this takes locks of the scheduler and the timer service.
    for (uint64_t t : toCancel) {
        withdrawParkedTimer(t);
    }

    for (const auto& ps : toStart) {
        scheduleTimerTick(ps.intervalMs, ps.generation);
    }

    HPointer newState = listNil();
    HPointer task = Scheduler::instance().taskSucceed(newState);
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Runs the manager's `onSelfMsg`: returns `Task.succeed state`, encoded, with the state from `args[2]`. A GC point.
///
/// `args[0]` and `args[1]`, the router and the message, are ignored. Nothing in this file sends the manager a message,
/// since a tick sends to the program directly.
static void* timeOnSelfMsgEvaluator(void* args[]) {
    uint64_t stateEnc = reinterpret_cast<uint64_t>(args[2]);
    HPointer task = Scheduler::instance().taskSucceed(Export::decode(stateEnc));
    return reinterpret_cast<void*>(Export::encode(task));
}

/// Runs the manager's `subMap`: returns the subscription in `args[1]` with the function in `args[0]` applied to its
/// messages. All three are encoded. A GC point.
///
/// The result is a new `Every` with the same interval, whose tagger applies the original tagger and then the function,
/// as `composeTaggers` describes. A subscription with another constructor is returned unchanged. The subscription must
/// be a heap object, not an embedded constant.
static void* timeSubMapEvaluator(void* args[]) {

    HPointer mapper = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer origSub = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    HPointer origTagger = listNil();
    Elm::StackRootGuard guards(&mapper, &origSub, &origTagger);

    void* subPtr = Allocator::resolveFast(origSub);

    Custom* sub = static_cast<Custom*>(subPtr);
    if (sub->ctor != CTOR_TIME_EVERY) {
        return reinterpret_cast<void*>(Export::encode(origSub));
    }

    // `sub` is a plain address, stale after the first allocation, so both fields are read before it.
    double interval = sub->values[0].f;
    origTagger = sub->values[1].p;

    HPointer composedTagger = composeTaggers(mapper, origTagger);
    Elm::StackRootGuard ctRoot(&composedTagger);

    std::vector<Unboxable> values(2);
    values[0].f = interval;
    values[1].p = composedTagger;

    // Two bits per field: field 0 is a raw Float (2) and field 1 is boxed (0).
    HPointer newSub = custom(CTOR_TIME_EVERY, values, 0b10);
    return reinterpret_cast<void*>(Export::encode(newSub));
}

} // anonymous namespace

// ============================================================================
// Registration
// ============================================================================

extern "C" {

void eco_register_time_effect_manager() {
    // Each closure stays rooted across the later allocations, any of which may collect.
    HPointer initCl = allocClosure(timeInitEvaluator, 0);
    Elm::StackRootGuard initRoot(&initCl);

    HPointer onEffectsCl = allocClosure(timeOnEffectsEvaluator, 4);
    Elm::StackRootGuard onEffectsRoot(&onEffectsCl);

    HPointer onSelfMsgCl = allocClosure(timeOnSelfMsgEvaluator, 3);
    Elm::StackRootGuard onSelfMsgRoot(&onSelfMsgCl);

    HPointer subMapCl = allocClosure(timeSubMapEvaluator, 2);
    Elm::StackRootGuard subMapRoot(&subMapCl);

    PlatformRuntime::ManagerInfo info;
    info.init = Export::encode(initCl);
    info.onEffects = Export::encode(onEffectsCl);
    info.onSelfMsg = Export::encode(onSelfMsgCl);
    info.cmdMap = Export::encode(listNil());  // Time has no commands to map.
    info.subMap = Export::encode(subMapCl);

    PlatformRuntime::instance().registerManager("Time", info);
}

} // extern "C"
