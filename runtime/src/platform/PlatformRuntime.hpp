#ifndef ECO_PLATFORM_RUNTIME_HPP
#define ECO_PLATFORM_RUNTIME_HPP

// An Elm program does no input or output itself. Its `init` and `update` return commands (`Cmd`) and its
// `subscriptions` returns subscriptions (`Sub`), and the platform carries them out. This component is that
// platform for `Platform.worker` programs: it starts the program, runs its update cycle, and hands each command
// and subscription to the effect manager that owns it.
//
// An *effect manager* does one kind of effect, such as timers, HTTP or one port, and is registered under a name
// called its *home*. It is a set of Elm values: `init` gives its initial state; `onEffects` is given the manager's
// commands and subscriptions from one batch and returns a Task producing its new state; `onSelfMsg` handles a
// message sent to the manager itself, and also returns a Task producing its new state; `cmdMap` and `subMap` apply
// a message-transforming function to one of its commands or subscriptions. `setupEffects` gives each manager a
// *self-process*, a scheduler process that waits for messages to the manager, and a *router*, the value through
// which the manager sends a message to the program (`sendToApp`) or to itself (`sendToSelf`). A router is a Custom
// with constructor `CTOR_Router`. Its field 0 is the program's sendToApp closure and its field 1 is the
// self-process's id, a raw Int. It holds the id and not the Process because a Process is immutable: a change to it
// makes a new version, and the id finds the latest one while the process is live.
//
// Commands and subscriptions reach this component as *bags*. A bag is a tree. A leaf (`Fx_Leaf`) names a home and
// carries one effect value, a node (`Fx_Node`) holds a list of bags, and a map node (`Fx_Map`) wraps a bag in a
// function, a *tagger*, to be applied to the messages it produces. Dispatching a batch of effects walks its two
// bags, collects each manager's values into lists in the order of the leaves, calls each manager's `onEffects`, and
// runs the returned Task to get the manager's next state. A value under one or more map nodes is first given to the
// manager's `cmdMap` or `subMap`, together with a closure that applies the collected taggers, innermost first, unless
// `ManagerInfo::cmdMapIsIdentity` lets a raw command skip that. For a manager registered without that map function,
// the taggers are applied to the value itself.
//
// The model, a message, and a command or subscription value may each be an Int, a Float or a Char. Such a value can
// be held raw, beside a *kind* that says how to read it, as `KSlot` describes; kind 0 means a heap word. A manager's
// state has no kind and must be a heap word: the process aborts if a manager's Task succeeds with a raw value.
//
// All of this runs Elm code, which may allocate and so move any nursery object. The heap words this component keeps
// between calls are therefore stored encoded in members, and an external root scanner, registered by the
// constructor, updates them during a collection. The values gathered while a batch is dispatched are kept in
// members for the same reason, and are scanned only during the dispatch.
//
// The component is a process singleton. Its functions run on the eco thread, the one thread that runs Elm code, and
// its state has no lock; the exception is the flags type, which any thread may read. The scanner is registered with
// the root set of the thread that first calls `instance`. A heap reset (`Allocator::reset`, for tests) destroys that
// root set and every heap value held here. The eco thread's first call of `instance`, `registerManager` or
// `setupEffects` in the new heap generation then drops the managers and their states, the effects queue, the model,
// the message kind, the sendToApp closure and the registered flags type and flags closure, and registers the scanner
// again. A program run after a reset must therefore register its managers and its flags again. What the host gave (the
// ready hook, the flags and the flags producer) is kept.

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

/// The runtime of an Elm `Platform.worker` program: its effect managers and their states, the current model, and the
/// dispatch of commands and subscriptions.
///
/// There is one, obtained with `instance`, created on first use and never destroyed. Nothing in the class prevents a
/// copy, but the collector would not update a copy's heap words, so none must be made. Every function but `flagsType`
/// must be called on the eco thread.
class PlatformRuntime {
public:
    /// Returns the process's one `PlatformRuntime`, creating it on the first call. The reference is valid for the life
    /// of the process.
    ///
    /// Creating it registers a GC root scanner with the calling thread's root set, and gives that thread a heap if it
    /// has none, so the first call too must be made on the eco thread. After a heap reset, the first call drops the
    /// state that belonged to the old heap, as the file comment describes.
    static PlatformRuntime& instance();

    /// The closures an effect manager registers with, each an encoded `HPointer` word.
    ///
    /// A field holding the Empty constant (`listNil()`), or any other embedded constant, means the manager has no such
    /// closure. The words in a caller's own `ManagerInfo` are not roots. They must be current when it is given to
    /// `registerManager`, so nothing may allocate between encoding them and that call.
    struct ManagerInfo {
        uint64_t init;        ///< A Task giving the initial state, or a closure of no arguments that returns one.
        uint64_t onEffects;   ///< Takes the router, the commands, the subscriptions and the state; returns a Task.
        uint64_t onSelfMsg;   ///< Takes the router, the message and the state; returns a Task.
        uint64_t cmdMap;      ///< Takes a tagger and a command; returns the mapped command.
        uint64_t subMap;      ///< Takes a tagger and a subscription; returns the mapped subscription.
        /// Whether `cmdMap` returns its command unchanged, as an outgoing port's does. A mapped command that is a raw
        /// Int, Float or Char is then gathered as it is. For other commands this changes nothing.
        bool cmdMapIsIdentity = false;
    };

    /// Registers the effect manager `home` with the closures in `info`, replacing the closures of any manager already
    /// registered under that name.
    ///
    /// A manager must be registered before `setupEffects` runs to be started: one registered later has no router or
    /// state, and its effects are gathered but not dispatched, until `setupEffects` is called again. Registering again
    /// a manager that has been started keeps its self-process, router and state.
    void registerManager(const std::string& home, const ManagerInfo& info);

    /// Returns whether an effect manager is registered under `home`.
    bool hasManager(const std::string& home) const {
        return managers_.find(home) != managers_.end();
    }

#if ECO_TEST_HOOKS
    /// Returns the closures registered for `home`, or null when no manager is registered under that name. For tests.
    ///
    /// The words are the ones the root scanner updates, so a read after a collection sees where each value moved. The
    /// pointer is valid until the managers are dropped after a heap reset. Registering `home` again changes what it
    /// points to.
    const ManagerInfo* findManagerForTest(const std::string& home) const {
        auto it = managers_.find(home);
        return it == managers_.end() ? nullptr : &it->second;
    }
    /// Returns the encoded router `setupEffects` made for the manager `home`, or 0 when it has none. For tests. The
    /// word is a copy, stale after a call that may collect.
    uint64_t routerForTest(const std::string& home) const {
        auto it = managerStates_.find(home);
        return it == managerStates_.end() ? 0 : it->second.router;
    }
#endif

    /// Starts every registered effect manager and returns the Empty constant (`{}`). May collect.
    ///
    /// `sendToAppClosure` becomes the program's sendToApp closure, which every router made here carries and which
    /// `deliverToApp` calls. For each manager this spawns the self-process, builds the router, and runs the `init` Task
    /// by draining the scheduler. The manager's state is the value the Task succeeds with, or `[]` if the manager has
    /// no `init` or the Task fails or does not finish during the drain. The managers start in the iteration order of a
    /// hash map, which can depend on the order they were registered in.
    ///
    /// Calling it again starts every manager afresh, with a new self-process, router and state.
    HPointer setupEffects(HPointer sendToAppClosure);

    /// Dispatches the commands in `cmdBag` and the subscriptions in `subBag` to their effect managers. May collect.
    ///
    /// Each manager that `setupEffects` has started and that has an `onEffects` closure is called once with its own
    /// commands and subscriptions, either of which may be an empty list, and the Task it returns is run by draining the
    /// scheduler. If the Task succeeds during the drain, its value becomes the manager's new state; otherwise the state
    /// is kept. The managers are visited in the iteration order of a hash map. A leaf whose home names no registered
    /// manager ends the process with status 1 and a message.
    ///
    /// A call made while a dispatch is already running, from Elm code that the dispatch runs, only queues its bags. The
    /// outermost call dispatches the queued batches in order and returns when the queue is empty.
    void enqueueEffects(HPointer cmdBag, HPointer subBag);

    /// Sends `msg` to the program, by calling the sendToApp closure in `router`. Does nothing if `router` is an
    /// embedded constant. May collect; a `msg` of kind 0 is rooted for the call.
    ///
    /// `msg` must be a value of the program's message type in the kind `msgKind` gives. The type is not checked, and
    /// the kind only in `ECO_HEAP_VALIDATE` builds, by an assertion. With the closure that `initWorker` builds, the
    /// program's `update` has run for `msg` when this returns, and the effects it gave have been dispatched, or queued
    /// if a dispatch was already running.
    void sendToApp(HPointer router, KSlot msg);

    /// Puts `msg` in the mailbox of the self-process that `router` names, and returns a Task that succeeds with `()`.
    /// May collect.
    ///
    /// The message is sent by this call, not when the Task is run. The manager's `onSelfMsg` handles it when the
    /// scheduler next steps the process. Nothing is sent if `router` is an embedded constant or the process is no
    /// longer live.
    HPointer sendToSelf(HPointer router, HPointer msg);

    /// Sends `msg` to the program as `sendToApp` does, using the sendToApp closure given to `setupEffects`. Does
    /// nothing before `setupEffects` has been called.
    void deliverToApp(KSlot msg);

    /// Applies the functions in the list `taggers` to `value` in turn, first element first, each to the result of the
    /// one before, and returns the last result. With no taggers it returns `value`.
    ///
    /// Values pass between the functions in the kinds `callClosureK` gives them, and the result has the kind it gives
    /// the last. May collect, so a result of kind 0 must be rooted before the next call that may.
    KSlot applyTaggers(HPointer taggers, KSlot value);

    /// Returns the kind of the program's message type, read by `initWorker` from the parameter of `update`: 1, 2 or 3
    /// if a message is an Int, a Float or a Char, and 0 otherwise or before `initWorker` has read it. A message type
    /// that wraps one Int, Float or Char, such as `type Msg = Got Int`, can be compiled to the bare value, and then has
    /// its kind.
    uint8_t msgKind() const { return msgKind_; }

    /// Runs the `Platform.worker` program `impl`, and returns the Empty constant when the event loop returns.
    ///
    /// `impl` must be the program's record, with the fields `init`, `subscriptions` and `update` in that order. In
    /// order, this makes the flags, calls `init` with them, stores the model, builds the sendToApp closure, starts the
    /// effect managers (`setupEffects`), calls `subscriptions`, dispatches its result with `init`'s command, calls the
    /// ready hook, and runs the scheduler's event loop. If `impl`, or the pair `init` returns, is not a heap object, it
    /// returns the Empty constant at that point, without calling the ready hook or running the event loop.
    ///
    /// The flags come from the first of these that applies:
    /// - the closure given to `setFlagsInit`, applied to `()`;
    /// - `()`, if the program has registered no flags type;
    /// - the value given to `setPendingFlags`, or else the one the flags producer makes; for a flags type of `()` the
    ///   value is ignored;
    /// - with no value given, `()` for the type `()`, `Nothing` for a Maybe and JSON null for a `Json.Value`.
    ///
    /// A given value of another type than the registered one, or no value for any other type, aborts the process with a
    /// message on standard error.
    HPointer initWorker(HPointer impl);

    /// A function the embedding host gives to be told that the program has started.
    ///
    /// Each `initWorker` that gets that far calls it once, on the eco thread, after the effects of `init` have been
    /// dispatched and before the event loop starts. It is given the `user` pointer it was set with.
    using ReadyHook = void (*)(void* user);

    /// Makes `hook` the ready hook, replacing any previous one; a null `hook` sets none. `user` may be null. It is
    /// kept, and what it points to must last as long as `initWorker` may call the hook.
    void setReadyHook(ReadyHook hook, void* user) {
        readyHook_ = hook;
        readyHookUser_ = user;
    }

    /// Records `typeId`, an entry in the program's type graph, as the type of the flags the program takes from its
    /// host.
    void setFlagsType(uint32_t typeId) { flagsType_.store(typeId, std::memory_order_release); }
    /// Returns the type id given to `setFlagsType`, or 0xFFFFFFFF if none has been, or none since the state was last
    /// dropped after a heap reset. Any thread may call it, and it does not create the runtime.
    static uint32_t flagsType() { return flagsType_.load(std::memory_order_acquire); }

    /// Makes `thunk`, a closure from `()` to the flags, the source of the program's flags, in place of anything the
    /// host gives. The runtime keeps `thunk` as a GC root.
    void setFlagsInit(HPointer thunk);

    /// Makes `flags` the flags the host gives the program, replacing any given before. Null means none.
    ///
    /// The runtime takes a reference of its own, and the caller keeps its own. The runtime's is held until the flags
    /// are replaced or cleared; starting the program does not drop it.
    void setPendingFlags(snapshot::Snapshot* flags);
    /// Forgets the flags given to `setPendingFlags`, dropping the reference held on them.
    void clearPendingFlags() { setPendingFlags(nullptr); }

    /// A function that makes the host's flags once their type is known, for a host that cannot see the program's types
    /// before it starts.
    ///
    /// `initWorker` calls it on the eco thread, with the registered flags type id and the `user` pointer it was set
    /// with, but only if the program has registered a flags type and has no flags closure, and no flags are pending. It
    /// must return a value holding one reference, which `initWorker` takes over and drops, or null for no flags.
    using FlagsProducer = snapshot::Snapshot* (*)(uint32_t flagsType, void* user);
    /// Makes `producer` the flags producer, replacing any previous one; null sets none. `user` may be null. It is kept,
    /// and what it points to must last as long as `initWorker` may call the producer.
    void setFlagsProducer(FlagsProducer producer, void* user) {
        flagsProducer_ = producer;
        flagsProducerUser_ = user;
    }

    /// Returns the current model, or a slot of 0 with kind 0 before `initWorker` has stored one. A model of kind 0 is a
    /// copy of the runtime's word, stale after a call that may collect.
    KSlot model() const { return KSlot{modelStorage_, modelKind_}; }

    /// Replaces the current model with `bits` of slot kind `kind`. For kind 0 `bits` must be a current encoded
    /// `HPointer`, which the runtime then keeps as a GC root.
    void setModel(uint64_t bits, uint8_t kind) {
        modelStorage_ = bits;
        modelKind_ = kind;
    }

private:
    /// Creates the runtime and registers its root scanner with the calling thread's root set.
    PlatformRuntime();

    /// Registers the root scanner with the calling thread's root set, giving the thread a heap if it has none, and
    /// records the heap generation the scanner belongs to.
    void registerRootScanner();
    /// If the heap has been reset since the scanner was registered, drops the state that belonged to the old heap, as
    /// the file comment lists, and registers the scanner again. Does nothing on a thread without a heap.
    void syncHeapGeneration();
    // The heap generation the state and the scanner belong to.
    uint64_t heapGeneration_ = 0;

    /// One gathered command or subscription value. Of kind 0 it is a heap word, and otherwise a raw Int, Float or Char.
    using EffSlot = KSlot;
    /// The effect values gathered for one manager from the batch being dispatched, each list in the order of the
    /// leaves.
    struct PerManagerEffects {
        std::vector<EffSlot> cmdHPs;
        std::vector<EffSlot> subHPs;
    };

    /// Walks `bag` and appends each leaf's value to the entry in `effects` for the leaf's home: to `cmdHPs` if `isCmd`,
    /// and to `subHPs` otherwise. May collect.
    ///
    /// `taggers` is the list of functions from the `Fx_Map` nodes above `bag`, innermost first. A leaf with no taggers
    /// is appended as it is, and so is a raw command of a manager whose `cmdMapIsIdentity` is set. For any other leaf
    /// the value appended is what the manager's map function returns for it, or what `applyTaggers` returns if it has
    /// none. A leaf whose home has no entry in `effects` ends the process with status 1 and a message.
    ///
    /// The walk can collect after a value is appended, so `effects` must be `effectsScratch_`, with `dispatchActive_`
    /// set for the scanner to update it.
    void gatherEffects(bool isCmd, HPointer bag,
                       std::unordered_map<std::string, PerManagerEffects>& effects,
                       HPointer taggers);

    /// Dispatches the batch in `activeBatch_`, as `enqueueEffects` describes, gathering its values in
    /// `effectsScratch_`. `dispatchActive_` must be set. May collect.
    void dispatchEffects();

    /// Handles `msg` sent to the self-process of manager `home`: calls `onSelfMsg` with the manager's router, `msg` and
    /// its state, and runs the returned Task by draining the scheduler. May collect.
    ///
    /// The value the Task succeeds with becomes the manager's state only if its word differs from that of the state
    /// `onSelfMsg` was given. An `onEffects` that ran inside the handler may have stored a newer state, and a handler
    /// that returns its state unchanged leaves that one in place. Does nothing if `home` was not started, is not
    /// registered or has no `onSelfMsg`.
    void handleSelfMsg(const std::string& home, HPointer msg);

    // The heap words below are encoded HPointers, which the root scanner updates; those of the batch being dispatched
    // only while `dispatchActive_` is set.

    std::unordered_map<std::string, ManagerInfo> managers_;

    /// What `setupEffects` made for one manager, and the manager's current state. The three words are encoded
    /// HPointers.
    struct ManagerState {
        uint64_t selfProcess;  ///< The self-process as it was spawned, not its latest version, which `router` leads to.
        uint64_t router;
        uint64_t state;
    };
    std::unordered_map<std::string, ManagerState> managerStates_;

    /// The command bag and the subscription bag of one `enqueueEffects` call.
    struct FxBatch { uint64_t cmdBag; uint64_t subBag; };
    std::vector<FxBatch> effectsQueue_;   // Batches waiting for the running dispatch to finish.
    bool effectsActive_ = false;          // Set while `enqueueEffects` is draining the queue.

    // The batch being dispatched and the values gathered from it. They are meaningful, and scanned, only while
    // `dispatchActive_` is set.
    FxBatch activeBatch_{0, 0};
    bool dispatchActive_ = false;
    std::unordered_map<std::string, PerManagerEffects> effectsScratch_;

    /// A bag `gatherEffects` has still to walk, with the taggers above it, innermost first.
    struct GatherItem { uint64_t bag; uint64_t taggers; };
    std::vector<GatherItem> gatherStack_;  // The worklist of `gatherEffects`; empty outside a gather.

    // The model: an encoded HPointer, which the scanner updates, when `modelKind_` is 0, and otherwise a raw Int, Float
    // or Char.
    uint64_t modelStorage_ = 0;
    uint8_t modelKind_ = 0;
    uint8_t msgKind_ = 0;  // The kind `msgKind` returns.

    uint64_t sendToAppClosure_ = 0;  // 0 until `setupEffects` is called.

    /// Returns the flags to give `init`, from the sources `initWorker` lists, in their own kind. Aborts the process if
    /// there are none the program can take. May collect, and a result of kind 0 is not rooted.
    KSlot makeFlags();

    static inline std::atomic<uint32_t> flagsType_{0xFFFFFFFFu};  // 0xFFFFFFFF for none; any thread may read it.
    uint64_t flagsInit_ = 0;                        // The encoded closure that makes the flags; 0 for none.
    snapshot::Snapshot* pendingFlags_ = nullptr;    // Holds one reference; null for none.
    FlagsProducer flagsProducer_ = nullptr;         // Null when no producer is set.
    void* flagsProducerUser_ = nullptr;             // Not owned, may be null; passed to `flagsProducer_`.

    ReadyHook readyHook_ = nullptr;  // Null when no hook is set.
    void* readyHookUser_ = nullptr;  // Not owned, may be null; passed to `readyHook_`.
};

} // namespace Elm::Platform

#endif // ECO_PLATFORM_RUNTIME_HPP
