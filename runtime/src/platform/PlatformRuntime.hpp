#ifndef ECO_PLATFORM_RUNTIME_HPP
#define ECO_PLATFORM_RUNTIME_HPP

// An Elm program does no input or output itself. Its `init` and `update` return commands (`Cmd`) and its
// `subscriptions` returns subscriptions (`Sub`), and the platform carries them out. This component is that
// platform for `Platform.worker` programs: it starts the program, runs its update cycle, and hands every
// command and subscription to the effect manager that owns it.
//
// An *effect manager* is a kernel module, identified by a name called its *home*, that does one kind of
// effect (timers, HTTP, tasks, a port). It registers itself with up to five Elm values: `init` gives its
// initial state, `onEffects` is given the manager's commands and subscriptions from one update and returns
// a Task producing its new state, `onSelfMsg` handles a message the manager sent itself and also returns a
// Task producing its new state, and `cmdMap` and `subMap` apply a message-transforming function to one of
// its commands or subscriptions. Each manager has a *self-process*, a scheduler process waiting for
// messages, and a *router*, a value the manager's closures are given in order to send a message to the
// application (`sendToApp`) or to the manager itself (`sendToSelf`). A router is a Custom with constructor
// `CTOR_Router` whose field 0 is the program's sendToApp closure and whose field 1 is the self-process's id
// as an unboxed Int. It holds the id rather than the Process because a Process is immutable and every step
// makes a new version; the id finds the latest one.
//
// Commands and subscriptions reach this component as *bags*: a tree whose leaves (`Fx_Leaf`) name a home and
// carry one effect value, whose nodes (`Fx_Node`) hold a list of bags, and whose map nodes (`Fx_Map`) wrap a
// bag in a function to apply to every message it produces. Dispatching one batch of effects walks both bags,
// collects each manager's values into a list, calls each manager's `onEffects`, and runs the returned Task to
// completion to get the manager's next state. A value under one or more `Fx_Map` nodes is first given to
// the manager's `cmdMap` or `subMap` together with a closure that applies the collected functions, innermost
// first; a manager registered with no map function has them applied to the value directly.
//
// All of this runs Elm code, which may allocate and so move any nursery object. Every heap value this
// component keeps between calls is therefore stored as an encoded HPointer word in a member, and a GC
// external root scanner registered by the constructor evacuates those words, so a collection updates them in
// place. The values that only live while one batch is being dispatched are kept in members for the same
// reason, and are scanned only during that window.
//
// The component is a process singleton and runs on the eco thread, the one thread that runs Elm code; its
// state has no lock. Its scanner is registered with the root set of the thread that first calls `instance`.
// A heap reset (`Allocator::reset`, which only tests make) destroys that root set and every value the
// component holds, so the first eco-thread call of `instance`, `registerManager` or `setupEffects` in a new heap
// generation drops the managers, their states, the effects queue, the model and the decoders, and registers
// the scanner again; the program that runs next must register its managers again.

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "ClosureCall.hpp"
#include "Scheduler.hpp"
#include "SignalReserve.hpp"
#include "TestHooks.hpp"
#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>
#include <cstdint>

namespace Elm::snapshot {
struct Snapshot;
}

namespace Elm::Platform {

/**
 * The runtime of an Elm `Platform.worker` program: its effect-manager registry, the state of each manager,
 * the current model, and the dispatch of commands and subscriptions.
 *
 * There is one, obtained with `instance`, created on first use and never destroyed. Nothing in the class
 * prevents a copy, but a copy would not be scanned by the collector and must not be made. Every function
 * must be called on the eco thread.
 */
class PlatformRuntime {
public:
    // Returns the process's one `PlatformRuntime`, creating it on the first call. The constructor registers
    // the runtime's GC root scanner with the calling thread's root set, so the first call must be made on the
    // eco thread. If that thread has no heap yet, the first call gives it one.
    static PlatformRuntime& instance();

    /**
     * The closures an effect manager registers with, each stored as an encoded HPointer word so that the
     * runtime's root scanner can update it when a collection moves the value.
     *
     * The caller encodes the words; `registerManager` copies them as they are. A field holding the Empty
     * constant (`listNil()`), or any other embedded constant, means the manager has no such closure.
     */
    struct ManagerInfo {
        uint64_t init;        // A Task giving the initial state, or a closure of arity 0 that returns one.
        uint64_t onEffects;   // Closure of `router`, commands, subscriptions and state, returning a Task.
        uint64_t onSelfMsg;   // Closure of `router`, message and state, returning a Task.
        uint64_t cmdMap;      // Closure of a tagging function and a command.
        uint64_t subMap;      // Closure of a tagging function and a subscription.
        // Whether `cmdMap` returns its command unchanged (an outgoing port's): a mapped command is then gathered as
        // it is, in its own kind, without calling it.
        bool cmdMapIsIdentity = false;
    };

    // Registers the effect manager `home` with the closures in `info`, replacing any manager already
    // registered under that name. A manager registered after `setupEffects` has run has no self-process,
    // router or state, and its effects are gathered but never dispatched. Re-registering a manager that
    // `setupEffects` has started keeps its self-process, router and state.
    void registerManager(const std::string& home, const ManagerInfo& info);

    // Returns whether an effect manager is registered under `home`.
    bool hasManager(const std::string& home) const {
        return managers_.find(home) != managers_.end();
    }

#if ECO_TEST_HOOKS
    // Test-only (TASK-01, TIME-NEW-1): returns the closures registered for `home`, as the runtime holds them,
    // or null when no manager is registered under that name. The words are the ones the root scanner
    // updates, so a read after a collection sees where each value moved. The pointer is valid until the next
    // `registerManager`.
    const ManagerInfo* findManagerForTest(const std::string& home) const {
        auto it = managers_.find(home);
        return it == managers_.end() ? nullptr : &it->second;
    }
    // Test-only: returns the encoded router `setupEffects` made for the manager `home`, or 0 when it has none.
    uint64_t routerForTest(const std::string& home) const {
        auto it = managerStates_.find(home);
        return it == managerStates_.end() ? 0 : it->second.router;
    }
#endif

    // Starts every registered effect manager and returns the Empty constant (`{}`).
    //
    // `sendToAppClosure` becomes the program's sendToApp closure, which every router carries and
    // `deliverToApp` calls. For each manager, in no particular order, this spawns its self-process, builds its
    // router, and runs its `init` Task to completion, scheduler drain included. The manager's state is the
    // value the Task succeeds with, or `[]` if it has no `init` or the Task fails or does not finish during the
    // drain. Calling it again starts every manager afresh with new self-processes.
    HPointer setupEffects(HPointer sendToAppClosure);

    // Dispatches the commands in `cmdBag` and the subscriptions in `subBag` to their effect managers.
    //
    // Each manager registered and started by `setupEffects` that has an `onEffects` closure is called once
    // with its own commands and subscriptions, which may be empty lists, and the Task it returns is run to
    // completion; if that Task succeeds during the drain, its value becomes the manager's new state. Managers
    // are visited in no particular order. A leaf whose home names no registered manager is dropped.
    //
    // A call made while a dispatch is already running, from Elm code that dispatch runs, only queues its
    // bags. The outermost call dispatches queued batches in order until the queue is empty, and returns then.
    void enqueueEffects(HPointer cmdBag, HPointer subBag);

    // Calls the sendToApp closure held in field 0 of `router` with `msg`, in its own kind: a message of the
    // program's `Msg` type, raw when that type is an Int, Float or Char (PLAT_MSG_001; an erased wrapper such as
    // `type Msg = Got Int` is one). The closure `initWorker` builds runs the program's update for `msg` before
    // returning. Does nothing if `router` is not a heap object. May collect; `msg` of kind 0 is rooted for the call.
    void sendToApp(HPointer router, KSlot msg);

    // Puts `msg` in the mailbox of the self-process whose id `router` holds, now rather than when the
    // returned Task is run, and returns a Task that succeeds with `()`.
    //
    // Nothing is sent if `router` is not a heap object or that process is no longer live.
    HPointer sendToSelf(HPointer router, HPointer msg);

    // Calls the sendToApp closure given to `setupEffects` with `msg`, as `sendToApp` does. Does nothing before
    // `setupEffects` has been called.
    void deliverToApp(KSlot msg);

    // Applies each function in the list `taggers` to `value` in turn, first element first, each given the previous
    // result in its own kind (`callClosureK`), and returns the last result in the last tagger's result kind; with no
    // taggers, `value` itself. Each function is Elm code, so this may collect.
    KSlot applyTaggers(HPointer taggers, KSlot value);

    // Returns the kind of the program's message type, read from `update`'s closure by `initWorker`: 1, 2 or 3 for an
    // Int, Float or Char message (an erased one-field wrapper of one, or the type itself), else 0 (PLAT_MSG_001).
    uint8_t msgKind() const { return msgKind_; }

    // Runs the `Platform.worker` program whose record of `init`, `subscriptions` and `update` is `impl`, and
    // returns the Empty constant when the event loop returns.
    //
    // In order, this makes the flags, calls `init` with them, stores the model, builds the sendToApp closure,
    // starts the effect managers (`setupEffects`), dispatches `init`'s command with the first subscriptions,
    // calls the ready hook, and runs the scheduler's event loop. The flags are, the first that applies
    // (PORT_007, plans/native-port-values.md "Flags"): the flags init's result (`setFlagsInit`, an eco/system
    // Environment program); the owned value given to `setPendingFlags`, copied into the heap; the owned value the
    // producer (`setFlagsProducer`) gives for the registered flags type; when no flags were given, `()` for a
    // `()` type, `Nothing` for a Maybe, JSON null for a `Json.Value`; and `()` when the program takes no host
    // flags. A value of another type than the registered one, or no value for a type that needs one, aborts the
    // process with a message on standard error (`eco_app_start` refuses them before anything starts).
    //
    // If `impl` or `init`'s result is not a heap object, it returns at once, before the ready hook and the
    // event loop.
    HPointer initWorker(HPointer impl);

    // A function the embedding host gives to be told that the program has started. `initWorker` calls it with
    // the `user` pointer given alongside it, on the eco thread, after the effects of `init` have been
    // dispatched and before the event loop starts.
    using ReadyHook = void (*)(void* user);

    // Makes `hook` the ready hook, replacing any previous one; a null `hook` sets none. `user` is kept and
    // must stay valid until the hook has been called.
    void setReadyHook(ReadyHook hook, void* user) {
        readyHook_ = hook;
        readyHookUser_ = user;
    }

    // Records the type id of the program's host flags (`Elm_Kernel_Platform_registerFlagsType`).
    void setFlagsType(uint32_t typeId) { flagsType_.store(typeId, std::memory_order_release); }
    // Returns the registered flags type id, or 0xFFFFFFFF when the program takes no host flags or has not registered
    // them yet. Static, so a host thread may call it without constructing the runtime.
    static uint32_t flagsType() { return flagsType_.load(std::memory_order_acquire); }

    // Records the closure `() -> flags` of an eco/system Environment program (`Elm_Kernel_Platform_registerFlagsInit`),
    // kept as a GC root.
    void setFlagsInit(HPointer thunk);

    // Gives the flags `initWorker` will use, an owned value (allocator/SnapshotSpace.hpp), replacing any given
    // before; this runtime takes its own reference. Null means none.
    void setPendingFlags(snapshot::Snapshot* flags);
    // Forgets the flags given, dropping the reference.
    void clearPendingFlags() { setPendingFlags(nullptr); }

    // A function that makes the flags once their type is known: called by `initWorker` with the registered flags
    // type id and `user`, on the eco thread, after the program has registered its types. Returns an owned value
    // (whose reference `initWorker` takes) or null for none. For a host, such as a test harness, that cannot see the
    // program's types before it starts.
    using FlagsProducer = snapshot::Snapshot* (*)(uint32_t flagsType, void* user);
    void setFlagsProducer(FlagsProducer producer, void* user) {
        flagsProducer_ = producer;
        flagsProducerUser_ = user;
    }

    // Returns the current model as a slot: an encoded HPointer of kind 0, or a raw Int, Float or Char with its kind
    // (HEAP_045), or {0, 0} before `initWorker` has stored one. A model of kind 0 is current only until the next
    // collection; the scanner keeps the stored copy current.
    KSlot model() const { return KSlot{modelStorage_, modelKind_}; }

    // Replaces the current model with `bits` of slot kind `kind`. The scanner evacuates it only when `kind` is 0.
    void setModel(uint64_t bits, uint8_t kind) {
        modelStorage_ = bits;
        modelKind_ = kind;
    }

private:
    // Creates the runtime and registers its GC external root scanner with the calling thread's root set.
    PlatformRuntime();

    // Registers the root scanner with the calling thread's root set, giving the thread a heap if it has none,
    // and records the heap generation it belongs to.
    void registerRootScanner();
    // Drops every heap value and registers the scanner again if the heap was reset since they were stored (see
    // the file comment). Does nothing on a thread without a heap.
    void syncHeapGeneration();
    // The heap generation the state and the scanner belong to.
    uint64_t heapGeneration_ = 0;

    /**
     * The effect values one manager has been given in the batch being dispatched: commands as slots (an outgoing
     * port's Int, Float or Char payload raw with its kind, PORT_002; anything else an encoded HPointer of kind 0),
     * subscriptions as encoded HPointers. The scanner evacuates only the kind-0 words.
     */
    using EffSlot = KSlot;
    struct PerManagerEffects {
        std::vector<EffSlot> cmdHPs;
        std::vector<EffSlot> subHPs;
    };

    // Walks `bag` and appends each leaf's value to the entry in `effects` for the leaf's home, in the
    // commands list if `isCmd` and the subscriptions list otherwise.
    //
    // `taggers` is the list of functions from the `Fx_Map` nodes above `bag`, innermost first. A leaf with
    // no taggers is appended as it is; otherwise the value appended is what the manager's map closure returns
    // for it, as the file comment describes. A leaf whose home has no entry in `effects` is dropped. Appended
    // values are kept alive across collections only if `effects` is `effectsScratch_` and a dispatch is active.
    void gatherEffects(bool isCmd, HPointer bag,
                       std::unordered_map<std::string, PerManagerEffects>& effects,
                       HPointer taggers);

    // Dispatches the batch in `activeBatch_`, as `enqueueEffects` describes, using `effectsScratch_` for the
    // gathered values. Requires `dispatchActive_` to be set.
    void dispatchEffects();

    // Handles `msg` sent to the self-process of manager `home`: calls `onSelfMsg` with the manager's router,
    // `msg` and its state, and runs the returned Task to completion.
    //
    // The Task's success value becomes the manager's state only if it differs from the state `onSelfMsg` was
    // given, so that a state written meanwhile by an `onEffects` run inside the handler is kept. Does nothing
    // if `home` was not started or has no `onSelfMsg`.
    void handleSelfMsg(const std::string& home, HPointer msg);

    // Every uint64_t below that holds a heap value is an encoded HPointer, evacuated by the root scanner
    // (some only while `dispatchActive_` is set).

    std::unordered_map<std::string, ManagerInfo> managers_;

    /**
     * What `setupEffects` made for one manager, and its current state.
     */
    struct ManagerState {
        uint64_t selfProcess;  // The self-process as spawned, a version that goes stale; its id is in `router`.
        uint64_t router;
        uint64_t state;
    };
    std::unordered_map<std::string, ManagerState> managerStates_;

    /**
     * One call's command bag and subscription bag.
     */
    struct FxBatch { uint64_t cmdBag; uint64_t subBag; };
    std::vector<FxBatch> effectsQueue_;   // Batches waiting for the running dispatch to finish.
    bool effectsActive_ = false;          // Set while `enqueueEffects` is draining the queue.

    // The batch being dispatched and the values gathered from it. They are meaningful, and scanned, only while
    // `dispatchActive_` is set.
    FxBatch activeBatch_{0, 0};
    bool dispatchActive_ = false;
    std::unordered_map<std::string, PerManagerEffects> effectsScratch_;

    /**
     * A bag `gatherEffects` has still to walk, with the taggers above it.
     */
    struct GatherItem { uint64_t bag; uint64_t taggers; };
    std::vector<GatherItem> gatherStack_;  // gatherEffects' worklist; empty outside a gather.

    // The model: an encoded HPointer when `modelKind_` is 0 (evacuated by the scanner), else a raw Int, Float or
    // Char. Not a value root (HEAP_045).
    uint64_t modelStorage_ = 0;
    uint8_t modelKind_ = 0;
    uint8_t msgKind_ = 0;  // see msgKind()

    uint64_t sendToAppClosure_ = 0;  // 0 until `setupEffects` is called.

    // Returns the flags `initWorker` gives `init`, in their own kind: an Int, Float or Char flag raw, anything else
    // boxed. May collect.
    KSlot makeFlags();

    static inline std::atomic<uint32_t> flagsType_{0xFFFFFFFFu};  // the registered host flags type, or none
    uint64_t flagsInit_ = 0;                        // encoded HPointer of the flags init closure; 0 for none
    snapshot::Snapshot* pendingFlags_ = nullptr;    // one reference, or null
    FlagsProducer flagsProducer_ = nullptr;
    void* flagsProducerUser_ = nullptr;

    ReadyHook readyHook_ = nullptr;  // Null when no hook is set.
    void* readyHookUser_ = nullptr;  // May be null; not owned, passed to `readyHook_` unchecked.
};

} // namespace Elm::Platform

#endif // ECO_PLATFORM_RUNTIME_HPP
