// The scheduler runs Elm's Tasks and processes, in the model elm/core defines, on the one thread that runs Elm
// code (the eco thread), and keeps the program alive while something it waits for is still to come.
//
// A Task is an immutable heap value describing work: `Succeed` or `Fail` with a value, `AndThen` or `OnError`
// with a callback and an inner Task, `Binding` (a callback given a resume closure, through which external work
// reports back), and `Receive` (a callback for the next mailbox message). A process runs one root Task. It is a
// heap `Process` value holding a 64-bit id, the root Task, a stack of pending `AndThen`/`OnError` frames and a
// mailbox. Stepping a process rewrites its root until it reaches a `Binding` (the process parks), a `Receive`
// with an empty mailbox (it blocks), or a `Succeed`/`Fail` that no frame handles (it finishes).
//
// Two facts shape the rest.
//
// The first is that a `Process` value is never changed. A change to its root, stack or mailbox is made in a new
// one (`procWith*`), so an HPointer to a process may be stale once the process has been stepped or sent a message.
// The id does not go stale: ids are never reused, and a registry maps each live process's id to its latest value.
// `latestProcessById` is how a holder finds the current version, and a process leaves the registry when it finishes
// or is killed. A run-queue entry may hold an older version; the scheduler never starts a step from it, but steps the
// latest one or drops the entry, so a message is not taken twice because two versions were queued. A resume is
// different: it continues the version its resume closure was made for, not the latest, so a message sent after that
// closure was made is missing from the resumed version.
//
// The second is that, the collector's own threads aside, only the eco thread may touch the heap. The run queue, the
// process registry, the finished-process hand-over and the table of parked resume closures hold encoded HPointers, and
// one external root scanner (`RootSet::addExternalRootScanner`) keeps them alive and moving with the collector. The
// scanner reads the first three without `mutex_`, so they may change only on the eco thread. Other threads deal in
// plain data: a resume token, a hold, a wake-up.
//
// The event loop (`runEventLoop`) drains the run queue, then runs the ready async work, then either sleeps on a
// condition variable or exits, on a stop or at a quiescent point, as `runEventLoop` defines it, where no listener
// delivers anything. One thing that keeps it running is the hold, one unit of the pending-async count, whose rules
// `Liveness.hpp` states. Code outside observes the loop through three hooks: quiescence listeners, called when nothing
// is left to do; stop hooks, called after a requested stop; and an activity hook, which tells an embedding host
// whether the program is busy.
//
// A heap reset (`Allocator::reset`, which only tests make) destroys every heap object and the root set the
// scanner was registered with, but not the scheduler. Most eco-thread calls that use this state therefore check for a
// new heap generation first, and the first to find one starts the scheduler afresh (`resetForNewHeap`): the processes,
// run queue and parked resume closures of the old heap are dropped, every live hold is voided, and the root scanner is
// registered again on the new root set. A hold token from before the reset stays void: releasing it does nothing.

#ifndef ECO_PLATFORM_SCHEDULER_HPP
#define ECO_PLATFORM_SCHEDULER_HPP

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "platform/Liveness.hpp"
#include <deque>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Elm::Platform {

/// The singleton that steps Elm processes and runs the event loop.
///
/// It is obtained only from `instance`, and is never destroyed. Unless a function says otherwise, it must be
/// called on the eco thread, and every function that builds a Task or a Process allocates and may collect.
class Scheduler {
public:
    /// Returns the scheduler, creating it on first use.
    ///
    /// Creating it registers its root scanner with the `RootSet` of the calling thread's heap, initialising that
    /// heap if the thread has none, so the first call must be made on the eco thread.
    static Scheduler& instance();

    // Task constructors. Each allocates a new Task.

    /// Returns a Task that succeeds with `value`.
    HPointer taskSucceed(HPointer value);
    /// Returns a Task that succeeds with an unboxed `value` of slot kind `kind` (1 Int, 2 Float, 3 Char; only the
    /// low two bits are read). With kind 0, `value.p` is stored as a boxed HPointer, as `taskSucceed` does.
    HPointer taskSucceedKind(Unboxable value, u8 kind);
    /// Returns a Task that fails with an unboxed `value` of slot kind `kind`, read as `taskSucceedKind` reads it. With
    /// kind 0, `value.p` is stored as a boxed HPointer, as `taskFail` does.
    HPointer taskFailKind(Unboxable value, u8 kind);
    /// Returns a Task that fails with `error`.
    HPointer taskFail(HPointer error);
    /// Returns a Binding Task. When stepped, `callback` is called with a resume closure. Calling the resume closure
    /// with a Task makes that Task the process's root and enqueues it; a process that has finished or been killed is
    /// not run again.
    ///
    /// What `callback` returns is kept as the kill handle `killTask` calls, unless `callback` resumed the process
    /// before returning. The resumed process has the stack and mailbox it had when `callback` was called with that
    /// resume closure, so a message sent to it since is missing from it.
    HPointer taskBinding(HPointer callback);
    /// Returns a Task that runs `task` and, if it succeeds, the Task that `callback` returns for its value.
    HPointer taskAndThen(HPointer callback, HPointer task);
    /// Returns a Task that runs `task` and, if it fails, the Task that `callback` returns for its error.
    HPointer taskOnError(HPointer callback, HPointer task);
    /// Returns a Task that waits for the process's next mailbox message and continues with the Task `callback`
    /// returns for it. In a process with a self-message handler (`registerSelfProcess`), the handler takes the
    /// message and `callback` is not called.
    HPointer taskReceive(HPointer callback);

    // Processes

    /// Creates a process with a fresh id that runs `rootTask`, enqueues it, and returns its first value. The
    /// returned HPointer may be stale once the process has been stepped or sent a message; look it up again by id.
    HPointer rawSpawn(HPointer rootTask);
    /// Returns a Task that, each time it is stepped, spawns a process running `rootTask` (as `rawSpawn`) and
    /// succeeds with that process's first value. Creating the Task spawns nothing.
    HPointer spawnTask(HPointer rootTask);
    /// Puts `msg` in the mailbox of `proc` and enqueues the result. Does nothing if `proc` is not a heap object.
    ///
    /// The new value is built from `proc` as given, and replaces the latest version of its process if the process is
    /// still live. So `proc` must be the latest version: whatever that one has and `proc` lacks, such as a message, is
    /// lost. A message to a process that has finished or been killed is dropped. If the process is parked on a Binding
    /// and the enqueued version is still the latest when it is stepped, that Binding's callback is called again.
    void rawSend(HPointer proc, HPointer msg);
    /// Returns a Task that, each time it is stepped, kills the process `proc` is a version of and succeeds with unit.
    ///
    /// The target is found by id through the process registry, so `proc` may be a stale version. If the latest
    /// version's root is a Binding whose kill handle is a heap object, the handle is called with unit. The target then
    /// leaves the registry and loses its self-message handler, so it is not stepped again, whether it was parked or
    /// queued, and gets no more messages. The kill itself releases no hold the target was waiting under, though the
    /// kill handle may.
    ///
    /// Leaving the registry has one exception: the process being stepped, that is, one killing itself, carries on. If
    /// `proc` is not a heap object or its process has finished, nothing is killed.
    HPointer killTask(HPointer proc);

    // The run queue

    /// Appends `proc`, a version of the process to step, to the run queue and wakes the event loop.
    void enqueue(HPointer proc);
    /// Steps queued processes until the run queue is empty, including any enqueued meanwhile. A stop request does not
    /// end it early. It may be called from inside a step, in which case the inner call empties the queue.
    void drain();

    /// Runs the program until it stops or can make no further progress, and returns.
    ///
    /// Each pass drains the run queue, returns if a stop was requested, runs the async work that is ready (fired
    /// timers, then every async source's `drain`), and then sleeps until there is work, a stop, a ready async source, a
    /// ready timer token, or no holds left. When the run queue is empty, no hold is live and no async source is ready,
    /// the loop is quiescent. Outside embed mode it then calls the quiescence listeners, and continues if one
    /// delivered; otherwise it returns. On a stop it runs the stop hooks before returning.
    void runEventLoop();

    // Holds. A hold is defined, and the rules for owning one are stated, in `Liveness.hpp`.

    /// Parks `resume` as `registerPendingResume` does, acquires a hold of kind `kind` keyed by the returned resume
    /// token, and returns the token. `kind` must not be `HoldKind::Host`, as `HoldKind` explains. `site` names the
    /// caller in census reports; census builds may read the pointer after the hold is released, so it must stay
    /// valid for the rest of the run. It may be null.
    u64 parkResume(HPointer resume, HoldKind kind, const char* site);
    /// Acquires a free-standing hold of kind `kind` and returns its token. `site` is kept as for `parkResume`.
    /// May be called from any thread.
    HoldToken acquireHold(HoldKind kind, const char* site);
    /// Releases hold `t`, a token from `parkResume` or `acquireHold`, and wakes the event loop. May be called
    /// from any thread, but not while holding the scheduler's lock: not from an async source's `ready`
    /// predicate or from the activity hook. It does not remove a resume parked under `t`.
    ///
    /// Census builds abort, naming the acquiring site where it is known, when `t` is `kNoHold`, a token never
    /// acquired, or one already released. Other builds do not detect these, and the count of live holds can go wrong.
    /// A token acquired before a heap reset was voided by it, and releasing it does nothing.
    void releaseHold(HoldToken t);
    /// Writes the live holds, counted by kind and site, and any holdless parks to stderr, headed by `why`.
    /// In builds without a census it writes only the pending-async count.
    ///
    /// When the `ECO_LIVENESS_REPORT` environment variable is set to anything but empty or `0`, the event loop
    /// calls it after every 10 s of idle waiting and when it returns.
    void reportHolds(const char* why);
    /// Returns whether this build keeps the hold census, a record of each live hold's kind and site. Builds without
    /// `NDEBUG`, or with `ECO_HEAP_VALIDATE`, as Scheduler.cpp was compiled, keep it.
    bool holdCensusEnabled() const;
    /// Returns the number of live holds in the census, or 0 when there is no census.
    size_t liveHoldCount();
    /// Returns whether `t` names a live hold in the census, or false when there is no census.
    bool holdIsLive(HoldToken t);
    /// Returns how many holds have been acquired, in either way, so far. May be called from any thread.
    u64 acquireSerial() const { return acquireSerial_.load(std::memory_order_relaxed); }
    /// Returns how many times `enqueue` has been called so far. May be called from any thread.
    u64 enqueueSerial() const { return enqueueSerial_.load(std::memory_order_relaxed); }
    /// Records that the async binding `binding` returned having neither enqueued anything nor acquired a hold.
    ///
    /// With `ECO_LIVENESS_STRICT` set to anything but empty or `0`, it aborts, in every build. Otherwise census
    /// builds count the park against `binding`, compared by pointer, for `reportHolds`, so `binding` must stay
    /// valid for the rest of the run; other builds do nothing.
    void noteHoldlessPark(const char* binding);
    /// Returns the number of live holds.
    int pendingAsync() {
        syncHeapGeneration();
        return pendingAsync_.load();
    }
    /// Returns whether a hold that counts as busy is live. May be called from any thread.
    ///
    /// This is the part of the busy state the activity hook reports that is kept in atomics. It reads two counters
    /// one after the other, so the answer can be wrong while another thread is acquiring or releasing a Host hold. Host
    /// holds do not count, as `ActivityHook` describes.
    bool hasBusyHolds() const { return pendingAsync_.load() - hostHolds_.load() > 0; }
    /// Returns how many calls to `drain` are in progress.
    int drainDepth() const { return drainDepth_; }

    /// Asks the event loop to return, and wakes it. The loop looks for the request between drains and before it
    /// sleeps, so the drain in progress, if any, finishes first. The request is never withdrawn. May be called from any
    /// thread.
    void requestStop();
    /// Returns whether `requestStop` has been called. May be called from any thread.
    bool stopRequested() const { return stopRequested_.load(); }

    /// Turns embed mode on or off. In embed mode the event loop does not call quiescence listeners, and so returns
    /// at the first quiescent point.
    void setEmbedMode(bool on) { embedMode_.store(on); }
    /// Returns whether embed mode is on.
    bool embedMode() const { return embedMode_.load(); }

    /// A function the event loop calls at a quiescent point, with the `ctx` it was registered with. It returns
    /// whether it delivered anything; if any listener did, the loop runs on, and otherwise it returns.
    ///
    /// It is called on the eco thread without the scheduler's lock held, so it may enqueue, drain, allocate and
    /// start async work. The scheduler keeps no record of whether a listener is due, so a listener with nothing
    /// to deliver must return false: returning true sends the loop round again.
    using QuiescenceListener = bool (*)(void* ctx);
    /// Registers `fn` to be called with `ctx` at every quiescent point outside embed mode. All listeners are called, in
    /// registration order; one registered during a round is first called in the next. `ctx` is kept, and must stay
    /// valid until the registration is removed and any round then in progress has ended.
    void addQuiescenceListener(QuiescenceListener fn, void* ctx);
    /// Removes every registration of `fn` with `ctx`. A round already in progress still calls it.
    void removeQuiescenceListener(QuiescenceListener fn, void* ctx);

    /// A function the event loop calls, on the eco thread, when it returns after `requestStop`, to release what a
    /// library holds for the program outside the heap. It is not called when the loop returns at a quiescent point
    /// with no stop requested. It must not call Elm code or touch the heap.
    using StopHook = void (*)();
    /// Registers `fn` as a stop hook, for the rest of the run. Hooks run in registration order, and registering
    /// the same function again does nothing. One registered by a running hook is not called in that round.
    void addStopHook(StopHook fn);

    /// Wakes the event loop so that it rechecks its ready async sources and timer tokens. May be called from any
    /// thread, but not while holding the scheduler's lock, as for `releaseHold`. It neither allocates nor touches the
    /// heap.
    void notifyWorkAvailableFromAsync();

    /// A function an embedding host registers to learn whether the program is busy, called with `busy` and
    /// the `user` pointer it was registered with.
    ///
    /// Before it sleeps, the event loop reports busy when the live holds outnumber the Host holds, where a Host
    /// hold from `acquireHold` is counted until it is released and one from `parkResume` is counted for the rest
    /// of the run, even after release; after every wake it reports true. The hook is called on the eco thread,
    /// only when the answer changes, and with false when the loop returns. The program counts as busy at the start, so
    /// the first call has `busy` false. It may be called with the scheduler's lock held, so it must not call back into
    /// the scheduler.
    using ActivityHook = void (*)(bool busy, void* user);
    /// Registers `hook`, replacing any previous one, to be called with `user`; a null `hook` registers none.
    /// `user` is kept and must stay valid while the hook may be called; it may be null. Set the hook before the event
    /// loop starts.
    void setActivityHook(ActivityHook hook, void* user) {
        activityHook_ = hook;
        activityUser_ = user;
    }

    // Closure calls. Each runs the closure, which may allocate and collect, so HPointers the caller holds across
    // the call must be rooted.

    /// Applies the closure `closurePtr` to `arg`, a boxed value, and returns the boxed result.
    static HPointer callClosure1(HPointer closurePtr, HPointer arg);
    /// Applies the closure `closurePtr` to `arg1` and `arg2` and returns the result.
    static HPointer callClosure2(HPointer closurePtr, HPointer arg1, HPointer arg2);
    /// Applies the closure `closurePtr` to `arg1`, `arg2` and `arg3` and returns the result.
    static HPointer callClosure3(HPointer closurePtr, HPointer arg1, HPointer arg2,
                                 HPointer arg3);
    /// Applies the closure `closurePtr` to `arg1` through `arg4` and returns the result.
    static HPointer callClosure4(HPointer closurePtr, HPointer arg1, HPointer arg2,
                                 HPointer arg3, HPointer arg4);

    /// Returns a new process id. Ids count up from 0 and are never handed out twice, so an id names at most one
    /// process for the life of the program. May be called from any thread.
    u64 nextProcessId() { return nextProcId_.fetch_add(1); }

    /// Keeps the closure `resume` alive, and moving with the collector, until `takePendingResume` is called with
    /// the returned token. Tokens count up from 1 and have bit 63 clear. Acquires no hold; `parkResume` does
    /// both. The token is plain data and may be passed to another thread and back, but both calls must be made
    /// on the eco thread.
    u64 registerPendingResume(HPointer resume);
    /// Removes the closure parked under `token` and returns its current HPointer, or `listNil()` if the token
    /// is unknown or was already taken. Releases no hold.
    HPointer takePendingResume(u64 token);

    /// Registers an async source: work that other threads complete and the eco thread finishes, for the rest of
    /// the run.
    ///
    /// `drain` is called on the eco thread on every pass of the event loop that a stop does not end, ready or not,
    /// and is where all heap work for the source is done; it must release the holds of the work it finishes.
    /// `ready` must not block or call the scheduler. It is called on the eco thread with the scheduler's lock held,
    /// while the loop decides whether to sleep, and its returning true keeps the loop running. When work becomes
    /// ready, the loop must also be woken, as `notifyWorkAvailableFromAsync` does, because a sleeping loop does not
    /// look. A source registered during a drain is drained in the same pass.
    void registerAsyncSource(std::function<void()> drain, std::function<bool()> ready);

    // Process values. Each `procWith*` returns a new Process with the id and fields of `srcHP` except the one
    // it names, and records it as the latest version of its process if that process is live, as `updateLatestProcess`
    // does. The caller must use the returned value in place of `srcHP`. Each returns `listNil()` if `srcHP` is not a
    // heap object.

    /// Returns a copy of process `srcHP` whose root Task is `newRoot`.
    static HPointer procWithRoot(HPointer srcHP, HPointer newRoot);
    /// Returns a copy of process `srcHP` whose stack is `newStack`.
    static HPointer procWithStack(HPointer srcHP, HPointer newStack);
    /// Returns a copy of process `srcHP` whose mailbox is `newMailbox`.
    static HPointer procWithMailbox(HPointer srcHP, HPointer newMailbox);

    /// Returns the latest version of the process `originalHP` is a version of, or `listNil()` if the process has
    /// finished or been killed, or if `originalHP` is not a heap object. `originalHP` may be a stale version, but
    /// it must be a current HPointer, so the caller must have kept it rooted.
    HPointer latestProcessByHPtr(HPointer originalHP);
    /// Returns the latest version of the process with id `id`, or `listNil()` if there is no live process
    /// with that id.
    HPointer latestProcessById(u64 id);

    /// Asks that process `id`'s last version be kept when it finishes, for `takeFinishedProcess` to collect. The
    /// process must not have finished yet, and what is kept stays rooted until it is collected.
    void keepResultOnFinish(u64 id);
    /// Returns the last version of process `id`, kept by `keepResultOnFinish`, or `listNil()` if none is kept, as when
    /// the process has not finished. Unless the process ended for want of a Task it could run, that version's root is
    /// the Succeed or Fail it ended with. Either way the request ends: a later finish is not kept, and nothing stays
    /// rooted.
    HPointer takeFinishedProcess(u64 id);

    /// Records `proc` as the latest version of the process with its id. Does nothing if `proc` is not a heap
    /// object. Used for a new process; `procWith*` use `updateLatestProcess`.
    void registerLatestProcess(HPointer proc);
    /// Records `proc` as the latest version of its process if that process is live (registered), and does
    /// nothing otherwise, so that a version made after a kill or finish (a late resume) does not revive it.
    void updateLatestProcess(HPointer proc);
    /// Ends process `id` at a kill: removes its registry entry and self-message handler, so it is not stepped again
    /// and gets no more messages. A step already in progress is not cut short.
    void processKilled(u64 id);
    /// Returns whether process `id` is the one being stepped right now, as it is while it runs `Process.kill` on
    /// itself. When steps are nested, only the innermost counts.
    bool isStepping(u64 id) const { return steppingDepth_ > 0 && steppingId_ == id; }
    /// Counts one call of a resume closure. The scheduler uses the count to recognise a Binding callback that
    /// resumed its process before returning.
    void noteResumed() { ++resumeSerial_; }

    /// Makes `handler` the self-message handler of process `procId`, replacing any previous one.
    ///
    /// When that process, blocked on a Receive, takes a message from its mailbox, `handler` is called with the
    /// message in place of the Receive's callback, and the process stays on the same Receive for the next
    /// message. It is called on the eco thread. If the mailbox still holds another message, a `drain` by the
    /// handler can deliver that message twice, and a message the handler sends to the same process can be lost. The
    /// registration ends when the process finishes or is killed by another process. `handler` must hold no
    /// HPointers: it is not scanned by the collector.
    void registerSelfProcess(u64 procId, std::function<void(HPointer msg)> handler);

private:
    /// Creates the scheduler and registers its root scanner.
    Scheduler();

    /// Registers the root scanner with the calling thread's root set, initialising that thread's heap if it has
    /// none, and records the heap generation it belongs to.
    void registerRootScanner();
    /// Starts the scheduler afresh if the heap was reset since its state was made (see the file comment). Does
    /// nothing on a thread without a heap: only the eco thread may drop heap state, and a release from another
    /// thread is handled by the void-token floors alone.
    void syncHeapGeneration() {
        Allocator& a = Allocator::instance();
        if (a.getCurrentThreadHeap() != nullptr && a.heapGeneration() != heapGeneration_) resetForNewHeap();
    }
    /// Drops everything that refers to the old heap: the run queue, the process registry and finished hand-over,
    /// the self-message handlers and the parked resume closures. Voids every live hold (the census is emptied,
    /// the counts go to zero, and tokens issued so far fall below the void floors), then registers the root
    /// scanner on the new root set. Async sources, listeners, hooks and the id counters are kept. A reset must
    /// not race a release on another thread, nor an acquire: a hold that a thread without a heap acquires between
    /// `Allocator::reset` and the eco thread's next sync is voided by that sync with the old ones, and the
    /// pending-async count it added is zeroed. So async work must be finished, and none started, across a reset.
    void resetForNewHeap();
    /// Returns whether hold token `t` was issued before the last heap reset. May be called from any thread.
    bool holdVoidedByReset(HoldToken t) const;

    /// Steps the latest version of the process whose encoded HPointer is `procEncoded` until it parks, blocks or
    /// finishes.
    ///
    /// Does nothing if the process has finished or been killed, or if `procEncoded` is an older version and the latest
    /// one's root is a Binding. If `procEncoded` is itself the latest version and parked, its Binding runs again. A
    /// Fail that no frame handles finishes the process and prints a line, without the failure value, to stderr.
    void stepProcess(uint64_t procEncoded);

    /// Ends the registration of finished process `proc`: removes its registry entry and self-message handler, and,
    /// if `keepResultOnFinish` asked for it, puts it in the finished hand-over. Does nothing if `proc` is not a
    /// heap object.
    void processFinished(HPointer proc);

    /// Runs the async work that is ready: for each fired timer token, calls its parked resume closure with
    /// `Task.succeed ()` and releases the token's hold (also when the resume was already withdrawn); then calls
    /// every async source's `drain`.
    void processReadyAsync();

    /// Returns a copy of process `procHP` with `msg` added to its mailbox, recorded as `procWithMailbox` records it, or
    /// `procHP` itself if it is not a heap object.
    ///
    /// A mailbox is an Elm list with the newest message first. A boxed Int, Float or Char is stored raw with its kind.
    static HPointer mailboxPushBack(HPointer procHP, HPointer msg);

    /// The result of taking the oldest message from a mailbox.
    struct MailboxPopResult {
        bool hasMessage;
        HPointer newProcHP;  ///< The process with the message removed; `procHP` unchanged when there was none.
        HPointer msg;        ///< `listNil()` when there was no message.
    };
    /// Takes the oldest message from the mailbox of process `procHP`. The whole mailbox is copied, so the cost is
    /// linear in its length.
    ///
    /// A message stored raw is boxed again, which aborts in a program that may not make primitive boxes; `allocInt`
    /// says when that is.
    static MailboxPopResult mailboxPopFront(HPointer procHP);

    /// Returns a copy of process `procHP` with a frame on top of its stack that handles a Task whose
    /// constructor is `expectedTag` (`Task_Succeed` or `Task_Fail`) by calling `callback`. Returns `procHP`
    /// itself if it is not a heap object.
    static HPointer pushStack(HPointer procHP, u64 expectedTag, HPointer callback);

    /// The result of popping stack frames up to the first that handles a given constructor.
    struct PopStackResult {
        bool matched;
        HPointer newProcHP;  ///< The process with the frames popped.
        HPointer callback;   ///< The matching frame's callback; `listNil()` when none matched.
    };
    /// Pops frames from the stack of process `procHP` until one with tag `tag` has been popped, and returns that
    /// frame's callback. With no match, the stack is emptied. `newProcHP` is `procHP` itself only when `procHP` is
    /// not a heap object.
    static PopStackResult popStackMatching(HPointer procHP, u64 tag);

    /// A run-queue entry: a Process HPointer, encoded as a word the root scanner can update in place.
    struct RootedProc {
        uint64_t encoded;
    };

    // The heap roots. `runQueue_`, `latestProc_`, `finishedProc_` and `pendingResumes_` hold encoded HPointers
    // and are walked by the root scanner; the other members here are not. The scanner takes `resumeMutex_` for
    // `pendingResumes_` and no lock for the other three. All four change on the eco thread only.
    std::deque<RootedProc> runQueue_;  ///< Changed under `mutex_` as well, for the event loop's wait.
    /// Live process id to its latest Process value.
    std::unordered_map<u64, uint64_t> latestProc_;
    /// Ids whose final value is to be kept, and the kept values awaiting `takeFinishedProcess`.
    std::unordered_set<u64> keepResult_;
    std::unordered_map<u64, uint64_t> finishedProc_;
    /// Resume token to parked resume closure.
    std::unordered_map<u64, uint64_t> pendingResumes_;
    std::atomic<u64> nextResumeToken_{1};
    std::mutex resumeMutex_;
    /// Process id to self-message handler. Not scanned; handlers hold no HPointers.
    std::unordered_map<u64, std::function<void(HPointer)>> selfMsgHandlers_;
    /// Registered async sources as (drain, ready). Loops over it go by index and re-read the size on every step,
    /// because a drain may register another source; a deque, because `push_back` does not move the elements, so
    /// the `std::function` that is running survives a registration.
    std::deque<std::pair<std::function<void()>, std::function<bool()>>> asyncSources_;
    bool working_ = false;  ///< Set by `drain` and cleared when any drain, nested or not, ends. Nothing reads it.
    /// How many times `noteResumed` has been called. Eco thread only.
    u64 resumeSerial_ = 0;
    /// The process `stepProcess` is stepping, while `steppingDepth_`, the number of steps in progress, is above 0.
    /// A step can nest, because what it calls may drain. Eco thread only.
    u64 steppingId_ = 0;
    int steppingDepth_ = 0;
    /// A record, for the scope of one `stepProcess`, of the process being stepped. The scheduler it refers to must
    /// outlive it, and scopes must end in the reverse of the order they began, since each restores the one before.
    struct SteppingScope {
        Scheduler& s;
        u64 prevId;
        /// Makes `id` the process being stepped by `sch`.
        SteppingScope(Scheduler& sch, u64 id) : s(sch), prevId(sch.steppingId_) {
            s.steppingId_ = id;
            ++s.steppingDepth_;
        }
        ~SteppingScope() {
            s.steppingId_ = prevId;
            --s.steppingDepth_;
        }
    };
    /// Guards the run queue, for the event loop's wait, and the quiescence listeners. Taken before
    /// every notification of `eventCV_`, so that a wake-up cannot fall between the loop's check and its wait.
    std::mutex mutex_;
    std::condition_variable eventCV_;
    /// The number of live holds. Changed from any thread.
    std::atomic<int> pendingAsync_{0};
    /// Adds one live hold. Called only by `noteAcquire`, so that every hold has a token.
    void incrementPendingAsync();
    /// Removes one live hold and wakes the event loop. Called only by `releaseHold`.
    void decrementPendingAsync();
    /// The hold census, declared in every build so that the class layout does not depend on `NDEBUG`, and filled
    /// only when `holdCensusEnabled()`. `holdsMutex_` guards `holds_` and `holdlessParks_`. It is a leaf lock:
    /// no other lock is taken while it is held, and it is never taken under `mutex_`.
    std::mutex holdsMutex_;
    std::unordered_map<HoldToken, std::pair<HoldKind, const char*>> holds_;  ///< Token to (kind, site).
    std::vector<std::pair<const char*, u64>> holdlessParks_;                ///< Binding name to count.
    std::atomic<u64> nextHoldId_{1};
    /// The void floors: a resume token below `resumeFloor_`, or a free-standing token whose serial is below
    /// `holdFloor_`, was issued before the last heap reset. Both are 0 until the first reset.
    std::atomic<u64> resumeFloor_{0};
    std::atomic<u64> holdFloor_{0};
    /// The heap generation the scheduler's state and root scanner belong to. Eco thread only.
    uint64_t heapGeneration_ = 0;
    /// Free-standing Host holds, which do not count as busy. Also counts resume-keyed Host holds, which are
    /// never subtracted.
    std::atomic<int> hostHolds_{0};
    std::atomic<u64> acquireSerial_{0};
    std::atomic<u64> enqueueSerial_{0};
    /// The number of `drain` calls in progress. Eco thread only.
    int drainDepth_ = 0;
    /// Counts the acquisition of hold `t` of kind `kind` from `site`: in the census, in the Host count, and in
    /// the number of live holds. Census builds abort if `t` is already live.
    void noteAcquire(HoldToken t, HoldKind kind, const char* site);
    /// The activity hook. Plain members, so they must be set before the loop runs. `activityUser_` is the
    /// embedder's, may be null, and is passed through unread. `lastActivityBusy_` is the last state reported,
    /// touched only by the eco thread; it starts true, so the first report is an idle one.
    ActivityHook activityHook_ = nullptr;
    void* activityUser_ = nullptr;
    bool lastActivityBusy_ = true;
    /// Calls the activity hook with `busy` if it differs from the last state reported.
    void fireActivity(bool busy);
    std::atomic<u64> nextProcId_{0};
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> embedMode_{false};
    /// The registered listeners, each with its `ctx`. Guarded by `mutex_`.
    std::vector<std::pair<QuiescenceListener, void*>> quiescenceListeners_;
    /// The registered stop hooks, in order. Eco thread only.
    std::vector<StopHook> stopHooks_;
};

} // namespace Elm::Platform

#endif // ECO_PLATFORM_SCHEDULER_HPP
